#include "traffic.h"

#include <cstdio>
#include <cstring>
#include <ctime>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <sys/time.h>
#  include <time.h>
#endif

namespace mb {

// ---------------------------------------------------------------- время -----
// Точка отсчёта заводится один раз при первом обращении. Ленивая инициализация
// через «если ещё не задано — задать» здесь не годится: nowMicros() зовут из
// всех рабочих потоков сразу, и это настоящая гонка (её видит ThreadSanitizer).
// Локальная статика инициализируется ровно один раз и потокобезопасно —
// это гарантирует сам язык.
namespace {

struct ClockBase {
#ifdef _WIN32
    LARGE_INTEGER freq{};
    LARGE_INTEGER start{};
#else
    uint64_t mono0 = 0;
#endif
    uint64_t wallUs0 = 0;   //системное время в момент старта, мкс с эпохи Unix

    ClockBase() {
#ifdef _WIN32
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&start);
        if (!freq.QuadPart) freq.QuadPart = 1;   // деление на ноль дороже неточности
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        const uint64_t t = (uint64_t(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;  // 100 нс с 1601
        wallUs0 = (t - 116444736000000000ull) / 10;
#else
        timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        mono0 = uint64_t(ts.tv_sec) * 1000000ull + uint64_t(ts.tv_nsec) / 1000ull;
        timeval tv{};
        gettimeofday(&tv, nullptr);
        wallUs0 = uint64_t(tv.tv_sec) * 1000000ull + uint64_t(tv.tv_usec);
#endif
    }
};

const ClockBase& clockBase() {
    static const ClockBase base;
    return base;
}

}  // namespace

uint64_t nowMicros() {
    const ClockBase& b = clockBase();
#ifdef _WIN32
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return uint64_t((c.QuadPart - b.start.QuadPart) * 1000000ll / b.freq.QuadPart);
#else
    timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    const uint64_t v = uint64_t(ts.tv_sec) * 1000000ull + uint64_t(ts.tv_nsec) / 1000ull;
    return v - b.mono0;
#endif
}

uint64_t nowWallMicros() { return clockBase().wallUs0 + nowMicros(); }

std::string clockString(uint64_t tsUs) {
    return wallClockString(clockBase().wallUs0 + tsUs);
}

std::string wallClockString(uint64_t wall) {
    // Только целые секунды: доли в мониторе, событиях, журнале и таблице
    // мешали читать время; порядок кадров внутри секунды виден по номеру «№».
    const time_t secs = time_t(wall / 1000000ull);
    std::tm tmv{};
#ifdef _WIN32
    localtime_s(&tmv, &secs);
#else
    localtime_r(&secs, &tmv);
#endif
    char b[32];
    std::snprintf(b, sizeof(b), "%02d:%02d:%02d", tmv.tm_hour, tmv.tm_min, tmv.tm_sec);
    return b;
}

// Перевести кадр ASCII в байты: ':' в начале, две шестнадцатеричные цифры на
// байт, CR/LF в конце. Возвращает число полученных байт (адрес + PDU + LRC).
static size_t asciiFrameToBinary(const uint8_t* src, size_t len, uint8_t* out, size_t cap) {
    auto digit = [](uint8_t c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        return -1;
    };
    size_t i = 0;
    if (i < len && src[i] == ':') ++i;
    size_t n = 0;
    while (i + 1 < len && n < cap) {
        const int hi = digit(src[i]);
        const int lo = digit(src[i + 1]);
        if (hi < 0 || lo < 0) break;      // дошли до CRLF или до мусора
        out[n++] = uint8_t((hi << 4) | lo);
        i += 2;
    }
    return n;
}

// Где в кадре лежит PDU:
//   RTU   — адрес(1) + PDU + CRC(2);
//   TCP   — MBAP(7) + PDU;
//   ASCII — ':' + шестнадцатеричные пары + CRLF, байтов вдвое больше, поэтому
//           пары сначала переводятся в байты. Без этого расшифровщик видел бы
//           коды символов и честно отвечал «неизвестная функция».
//   TF_RAW_PDU — обрамления нет вовсе, запись начинается с кода функции.
std::string TrafficLog::decodeEntry(const TrafficEntry& e) {
    uint8_t bin[kMaxAduRtu];
    const uint8_t* pdu = nullptr;
    size_t plen = 0;

    // МЭК 60870-5: расшифровка сделана при записи и лежит в пояснении — здесь
    // расшифровывать нечего, а модбасовский разбор дал бы только мусор.
    if (e.flags & TF_IEC) return std::string();

    // Без обрамления кадр короче: ответ с исключением — всего два байта.
    if (e.flags & TF_RAW_PDU) {
        if (e.len < 1) return std::string();
        pdu = e.data; plen = size_t(e.len);
        const bool isRespRaw = (e.role == ROLE_SLAVE) ? (e.dir == DIR_TX) : (e.dir == DIR_RX);
        return decodePdu(pdu, plen, isRespRaw);
    }
    if (e.len <= 2) return std::string();

    if (e.mode == MODE_ASCII) {
        const size_t n = asciiFrameToBinary(e.data, e.len, bin, sizeof(bin));
        if (n > 2) { pdu = bin + 1; plen = n - 2; }
    } else if (e.mode == MODE_TCP) {
        if (e.len > 7) { pdu = e.data + 7; plen = size_t(e.len - 7); }
    } else {
        if (e.len > 3) { pdu = e.data + 1; plen = size_t(e.len - 3); }
    }
    if (!pdu || !plen) return std::string();

    // Ответ это или запрос, зависит от роли стороны и направления кадра.
    const bool isResp = (e.role == ROLE_SLAVE) ? (e.dir == DIR_TX) : (e.dir == DIR_RX);
    return decodePdu(pdu, plen, isResp);
}

// ---------------------------------------------------------- TrafficLog ------
void TrafficLog::setCapacity(size_t n) {
    if (n < 64) n = 64;
    std::lock_guard g(mtx_);
    ring_.assign(n, TrafficEntry{});
    head_ = 0;
    count_ = 0;
}

// Скопировать пояснение, обрезая по границе символа UTF-8. Обычный strncpy
// режет по байтам, и если предел приходится на середину многобайтовой буквы,
// в интерфейсе вместо неё появляется мусорный знак.
static void copyNote(char* dst, size_t cap, const char* src) {
    if (!cap) return;
    size_t n = 0;
    while (src[n] && n + 1 < cap) ++n;
    if (src[n]) {
        // Строка не поместилась: отступаем назад до начала последнего символа.
        while (n > 0 && (uint8_t(src[n]) & 0xC0) == 0x80) --n;
    }
    std::memcpy(dst, src, n);
    dst[n] = 0;
}

void TrafficLog::add(int linkId, uint8_t dir, Mode mode, Role role, const uint8_t* data, size_t len,
                     uint16_t flags, uint8_t unit, uint8_t fc, uint8_t exc, const char* note) {
    if (!enabled()) return;
    const uint64_t ts = nowMicros();
    const uint64_t s = seq_.fetch_add(1, std::memory_order_relaxed) + 1;

    std::lock_guard g(mtx_);
    if (ring_.empty()) ring_.assign(8192, TrafficEntry{});
    TrafficEntry& e = ring_[head_];
    e.seq = s;
    e.tsUs = ts;
    e.linkId = linkId;
    e.dir = dir;
    e.mode = uint8_t(mode);
    e.role = uint8_t(role);
    e.flags = flags;
    e.unit = unit;
    e.fc = fc;
    e.exc = exc;
    e.len = uint16_t(len > sizeof(e.data) ? sizeof(e.data) : len);
    if (data && e.len) std::memcpy(e.data, data, e.len);
    e.note[0] = 0;
    if (note) copyNote(e.note, sizeof(e.note), note);
    head_ = (head_ + 1) % ring_.size();
    if (count_ < ring_.size()) ++count_;
}

void TrafficLog::addNote(int linkId, uint8_t dir, const char* note, uint16_t flags) {
    add(linkId, dir, MODE_RTU, ROLE_SLAVE, nullptr, 0, flags, 0, 0, 0, note);
}

void TrafficLog::clear() {
    std::lock_guard g(mtx_);
    head_ = 0;
    count_ = 0;
}

size_t TrafficLog::size() const {
    std::lock_guard g(mtx_);
    return count_;
}

void TrafficLog::snapshot(std::vector<TrafficEntry>& out, size_t maxEntries) const {
    std::lock_guard g(mtx_);
    const size_t n = (maxEntries < count_) ? maxEntries : count_;
    out.resize(n);
    if (!n) return;
    const size_t cap = ring_.size();
    size_t first = (head_ + cap - n) % cap;
    for (size_t i = 0; i < n; ++i) out[i] = ring_[(first + i) % cap];
}

void TrafficLog::snapshotSince(uint64_t afterSeq, std::vector<TrafficEntry>& out,
                               size_t maxEntries) const {
    out.clear();
    std::lock_guard g(mtx_);
    if (!count_) return;
    const size_t cap = ring_.size();
    const size_t first = (head_ + cap - count_) % cap;
    // Сколько новых с конца: идём назад, пока seq больше заданного.
    size_t n = 0;
    while (n < count_ && n < maxEntries) {
        const TrafficEntry& e = ring_[(first + count_ - 1 - n) % cap];
        if (e.seq <= afterSeq) break;
        ++n;
    }
    out.resize(n);
    for (size_t i = 0; i < n; ++i) out[i] = ring_[(first + count_ - n + i) % cap];
}

bool TrafficLog::at(size_t index, TrafficEntry& out) const {
    std::lock_guard g(mtx_);
    if (index >= count_) return false;
    const size_t cap = ring_.size();
    const size_t first = (head_ + cap - count_) % cap;
    out = ring_[(first + index) % cap];
    return true;
}

// ------------------------------------------------------------- Разбор ------
std::string TrafficLog::decodePdu(const uint8_t* p, size_t n, bool isResponse) {
    if (!p || n < 1) return "—";
    char b[256];
    const uint8_t fc = p[0];

    if (fc & 0x80) {
        std::snprintf(b, sizeof(b), "Исключение на FC%02u: %s", unsigned(fc & 0x7F),
                      n >= 2 ? excName(p[1]) : "?");
        return b;
    }

    switch (fc) {
    case FC_READ_COILS: case FC_READ_DISCRETE_INPUTS:
    case FC_READ_HOLDING: case FC_READ_INPUT:
        if (!isResponse) {
            if (n < 5) break;
            std::snprintf(b, sizeof(b), "%s: адрес %u, количество %u",
                          fcName(fc), rd16(p + 1), rd16(p + 3));
            return b;
        } else {
            if (n < 2) break;
            const bool bits = (fc <= FC_READ_DISCRETE_INPUTS);
            std::snprintf(b, sizeof(b), "%s: ответ, %u байт (%u %s)",
                          fcName(fc), p[1], bits ? unsigned(p[1] * 8) : unsigned(p[1] / 2),
                          bits ? "бит" : "рег.");
            return b;
        }
    case FC_WRITE_SINGLE_COIL:
        if (n < 5) break;
        std::snprintf(b, sizeof(b), "%s: адрес %u = %s", fcName(fc), rd16(p + 1),
                      rd16(p + 3) == 0xFF00 ? "ON" : "OFF");
        return b;
    case FC_WRITE_SINGLE_REG:
        if (n < 5) break;
        std::snprintf(b, sizeof(b), "%s: адрес %u = %u (0x%04X)", fcName(fc),
                      rd16(p + 1), rd16(p + 3), rd16(p + 3));
        return b;
    case FC_WRITE_MULTI_COILS: case FC_WRITE_MULTI_REGS:
        if (n < 5) break;
        std::snprintf(b, sizeof(b), "%s: адрес %u, количество %u%s", fcName(fc),
                      rd16(p + 1), rd16(p + 3), isResponse ? " (подтверждение)" : "");
        return b;
    case FC_READ_EXCEPTION_STATUS:
        if (isResponse && n >= 2) { std::snprintf(b, sizeof(b), "%s: 0x%02X", fcName(fc), p[1]); return b; }
        return fcName(fc);
    case FC_DIAGNOSTICS:
        if (n < 5) break;
        std::snprintf(b, sizeof(b), "%s: подфункция %u, данные 0x%04X",
                      fcName(fc), rd16(p + 1), rd16(p + 3));
        return b;
    case FC_MASK_WRITE_REG:
        if (n < 7) break;
        std::snprintf(b, sizeof(b), "%s: адрес %u, AND 0x%04X, OR 0x%04X",
                      fcName(fc), rd16(p + 1), rd16(p + 3), rd16(p + 5));
        return b;
    case FC_RW_MULTI_REGS:
        if (!isResponse) {
            if (n < 10) break;
            std::snprintf(b, sizeof(b), "%s: чтение %u x%u, запись %u x%u", fcName(fc),
                          rd16(p + 1), rd16(p + 3), rd16(p + 5), rd16(p + 7));
        } else {
            if (n < 2) break;
            std::snprintf(b, sizeof(b), "%s: ответ, %u регистров", fcName(fc), unsigned(p[1] / 2));
        }
        return b;
    case FC_READ_FIFO_QUEUE:
        if (!isResponse) {
            if (n < 3) break;
            std::snprintf(b, sizeof(b), "%s: указатель %u", fcName(fc), rd16(p + 1));
        } else {
            if (n < 5) break;
            std::snprintf(b, sizeof(b), "%s: %u значений", fcName(fc), rd16(p + 3));
        }
        return b;
    case FC_ENCAPSULATED:
        if (n < 4) break;
        if (!isResponse)
            std::snprintf(b, sizeof(b), "Read Device Identification: код %u, объект 0x%02X", p[2], p[3]);
        else
            std::snprintf(b, sizeof(b), "Read Device Identification: объектов %u", n >= 7 ? p[6] : 0);
        return b;
    default:
        break;
    }
    std::snprintf(b, sizeof(b), "%s", fcName(fc));
    return b;
}

std::string TrafficLog::formatEntry(const TrafficEntry& e, bool withDecode) {
    std::string s = clockString(e.tsUs);
    s += (e.dir == DIR_TX) ? "  Tx  " : (e.dir == DIR_RX ? "  Rx  " : "  --  ");
    char b[16];
    for (uint16_t i = 0; i < e.len; ++i) {
        std::snprintf(b, sizeof(b), "%02X ", e.data[i]);
        s += b;
    }
    if (e.note[0]) { s += " | "; s += e.note; }
    if (e.flags & TF_CRC_ERROR) s += " | ОШИБКА CRC";
    if (e.flags & TF_LEN_ERROR) s += " | ОШИБКА ДЛИНЫ";
    if (e.flags & TF_TIMEOUT)    s += " | ТАЙМАУТ";
    if (e.flags & TF_LINK_ERROR) s += " | ЛИНИЯ";
    if (e.flags & TF_IGNORED)   s += " | не наш адрес";
    if (e.flags & TF_INJECTED)  s += " | инжектор";
    if (withDecode && e.len > 2) {
        const bool tcp = (e.mode == MODE_TCP);
        const uint8_t* pdu = tcp ? (e.data + 7) : (e.data + 1);
        size_t plen = tcp ? (e.len > 7 ? e.len - 7u : 0u) : (e.len > 3 ? e.len - 3u : 0u);
        // Для slave ответ — это то, что мы передаём; для master — то, что принимаем.
        const bool isResponse = (e.role == ROLE_SLAVE) ? (e.dir == DIR_TX) : (e.dir == DIR_RX);
        if (plen) { s += " | "; s += decodePdu(pdu, plen, isResponse); }
    }
    return s;
}

}  // namespace mb
