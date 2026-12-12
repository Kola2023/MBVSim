#include "datamodel.h"

#include "traffic.h"

#include <cmath>
#include <cstring>

namespace mb {

// Быстрый генератор псевдослучайных чисел (xorshift32) — не нужен crypto-уровень,
// нужна скорость и отсутствие блокировок.
static inline uint32_t xorshift(uint32_t& s) {
    s ^= s << 13; s ^= s >> 17; s ^= s << 5;
    return s;
}

const uint8_t kFaultFcList[] = {
    FC_READ_COILS, FC_READ_DISCRETE_INPUTS, FC_READ_HOLDING, FC_READ_INPUT,
    FC_WRITE_SINGLE_COIL, FC_WRITE_SINGLE_REG, FC_READ_EXCEPTION_STATUS,
    FC_DIAGNOSTICS, FC_GET_COMM_EVENT_CNT, FC_GET_COMM_EVENT_LOG,
    FC_WRITE_MULTI_COILS, FC_WRITE_MULTI_REGS, FC_REPORT_SERVER_ID,
    FC_READ_FILE_RECORD, FC_WRITE_FILE_RECORD, FC_MASK_WRITE_REG,
    FC_RW_MULTI_REGS, FC_READ_FIFO_QUEUE, FC_ENCAPSULATED,
};
const int kFaultFcCount = int(sizeof(kFaultFcList) / sizeof(kFaultFcList[0]));

const char* simKindName(SimKind k) {
    switch (k) {
        case SIM_NONE:      return "—";
        case SIM_INCREMENT: return "Инкремент";
        case SIM_DECREMENT: return "Декремент";
        case SIM_RANDOM:    return "Случайное";
        case SIM_SINE:      return "Синус";
        case SIM_SAWTOOTH:  return "Пила";
        case SIM_TRIANGLE:  return "Треугольник";
        case SIM_SQUARE:    return "Меандр";
        case SIM_TOGGLE:    return "Переключение";
        case SIM_COPY:      return "Копия";
        default:            return "?";
    }
}

void BitTable::fillRandom(uint32_t start, uint32_t count, uint32_t& seed) {
    ensure();
    for (uint32_t a = start; a < start + count && a < 65536; ++a)
        set(uint16_t(a), (xorshift(seed) & 1) != 0);
}

// ---------------------------------------------------------- SlaveDevice -----
SlaveDevice::SlaveDevice() { setDefaults(); }

void SlaveDevice::setDefaults() {
    deviceIdent[0x00] = "MBVSim";          // VendorName
    deviceIdent[0x01] = "MBVSim-Slave";    // ProductCode
    deviceIdent[0x02] = "1.0";             // MajorMinorRevision
    eventLog.reserve(64);
}

// Байт события связи в журнал FC12: самое свежее — первым, не больше 64.
// Счётчик событий (FC11) ведётся отдельно, см. slaveProcess: он считает
// выполненные запросы, а не записи журнала.
void SlaveDevice::pushEvent(uint8_t ev) {
    if (eventLog.size() >= 64) eventLog.pop_back();
    eventLog.insert(eventLog.begin(), ev);
}

void SlaveDevice::clearAll() {
    coil.reset(); discrete.reset(); input.reset(); holding.reset();
    cells.clear();
    counters.clear();
    eventLog.clear();
    eventCounter = messageCounter = 0;
    rxFrames = txFrames = errFrames = excFrames = 0;
    writeMarks.clear();
    tags.clear();
    ++defineSeq;
}

void SlaveDevice::defineBlock(Table t, uint32_t start, uint32_t count, bool on) {
    if (isBitTable(t)) bits(t).define(start, count, on);
    else               regs(t).define(start, count, on);
    // Объявленный адрес — это уже лист: запись мастера в таблицу, которой у
    // устройства не было, заводит её сама, иначе значение было бы негде
    // показать.
    if (on && count) sheets[int(t)] = true;
    // Снятый блок уносит с собой и точки: качество и время адреса, которого
    // больше нет в таблице, не значат ничего.
    if (!on) {
        tags.eraseRange(t, start, count);
        cells.eraseRange(t, start, count);
    }
    ++defineSeq;
}

// ------------------------------------------------------------------ Листы ---
void SlaveDevice::sheetCreate(Table t) {
    if (sheets[int(t)]) return;
    sheets[int(t)] = true;
    ++defineSeq;
}

void SlaveDevice::sheetRemove(Table t) {
    sheets[int(t)] = false;
    if (isBitTable(t)) bits(t).reset();
    else               regs(t).reset();
    cells.eraseTable(t);
    tags.eraseRange(t, 0, 65536);
    writeMarks.clear();
    // Законы симуляции этой таблицы вместе с ней: гонять значение по адресам,
    // которых больше нет, незачем.
    for (size_t i = sims.size(); i-- > 0;)
        if (sims[i].table == t) sims.erase(sims.begin() + long(i));
    ++defineSeq;
}

bool SlaveDevice::anySheet() const {
    for (int i = 0; i < TBL_COUNT; ++i)
        if (sheets[i]) return true;
    return false;
}

// -------------------------------------------------------- Значения листа ---
CellMeta SlaveDevice::cellMeta(Table t, uint16_t a) const {
    if (const CellMeta* m = cells.find(t, a)) return *m;
    return CellMeta();
}

Format SlaveDevice::cellFormat(Table t, uint16_t a) const {
    if (isBitTable(t)) return FMT_UNSIGNED;
    if (const CellMeta* m = cells.find(t, a)) return m->format;
    return FMT_UNSIGNED;
}

int SlaveDevice::cellSpan(Table t, uint16_t a) const {
    return isBitTable(t) ? 1 : formatRegCount(cellFormat(t, a));
}

int SlaveDevice::valueStart(Table t, uint16_t a) const {
    const bool bit = isBitTable(t);
    const bool here = bit ? bits(t).defined(a) : regs(t).defined(a);
    if (!here) return -1;
    if (bit) return int(a);
    // Многорегистровое значение объявлено по своему первому адресу; адрес
    // внутри него своих свойств не имеет. Поэтому сначала смотрим назад — не
    // накрывает ли этот адрес соседнее длинное значение, — и только потом
    // считаем адрес началом собственного значения в одно слово. Дальше трёх
    // шагов назад заглядывать незачем: длиннее четырёх регистров не бывает.
    for (int back = 1; back <= 3 && a >= back; ++back) {
        const uint16_t s = uint16_t(a - back);
        const CellMeta* m = cells.find(t, s);
        if (!m) continue;
        if (!regs(t).defined(s)) continue;
        if (back < formatRegCount(m->format)) return int(s);
    }
    return int(a);
}

void SlaveDevice::defineValue(Table t, uint32_t addr, const CellMeta& c) {
    if (addr >= 65536) return;
    const bool bit = isBitTable(t);
    const int span = bit ? 1 : formatRegCount(c.format);
    if (addr + uint32_t(span) > 65536) return;
    // Чужие значения, попавшие под новое, снимаются целиком: половина float —
    // это не значение, а мусор в таблице.
    for (uint32_t k = 0; k < uint32_t(span); ++k) {
        const int s = valueStart(t, uint16_t(addr + k));
        if (s >= 0 && uint32_t(s) != addr) removeValue(t, uint32_t(s));
    }
    defineBlock(t, addr, uint32_t(span), true);
    cells.set(t, uint16_t(addr), c);
    ++defineSeq;
}

void SlaveDevice::removeValue(Table t, uint32_t addr) {
    if (addr >= 65536) return;
    const int s = valueStart(t, uint16_t(addr));
    if (s < 0) return;
    const uint32_t start = uint32_t(s);
    const uint32_t span = uint32_t(cellSpan(t, uint16_t(start)));
    if (isBitTable(t)) {
        bits(t).set(uint16_t(start), false);
    } else {
        for (uint32_t k = 0; k < span; ++k) regs(t).set(uint16_t(start + k), 0);
    }
    defineBlock(t, start, span, false);
}

bool SlaveDevice::moveValue(Table t, uint16_t from, uint16_t to, std::string& why) {
    why.clear();
    if (from == to) return true;
    const int s = valueStart(t, from);
    if (s < 0 || uint16_t(s) != from) { why = "по этому адресу значения нет"; return false; }
    const CellMeta meta = cellMeta(t, from);
    const uint32_t span = uint32_t(cellSpan(t, from));
    if (uint32_t(to) + span > 65536) { why = "значение не помещается: конец таблицы"; return false; }
    // Проверяем не только новое начало, но и все адреса под значением: сдвинуть
    // float на адрес, где уже лежит счётчик, значит молча его потерять.
    for (uint32_t k = 0; k < span; ++k) {
        const uint32_t a = uint32_t(to) + k;
        if (a >= from && a < from + span) continue;   // само себя не считаем
        const int busy = valueStart(t, uint16_t(a));
        if (busy >= 0) { why = "адрес уже занят другим значением"; return false; }
    }
    // Значения запоминаем до снятия: снятие их обнуляет.
    std::vector<uint16_t> data(span, 0);
    bool bitValue = false;
    if (isBitTable(t)) bitValue = bits(t).get(from);
    else for (uint32_t k = 0; k < span; ++k) data[k] = regs(t).get(uint16_t(from + k));

    removeValue(t, from);
    defineValue(t, to, meta);
    if (isBitTable(t)) bits(t).set(to, bitValue);
    else for (uint32_t k = 0; k < span; ++k) regs(t).set(uint16_t(to + k), data[k]);
    // Качество и время переезжают вместе со значением: это то же значение, а
    // не новое.
    tags.stampRange(t, to, span, TagQuality::ok(), nowWallMicros(), TS_LOCAL);
    return true;
}

void SlaveDevice::noteMasterWrite(Table t, uint32_t addr, uint32_t count, uint8_t fc,
                                  uint64_t atMs) {
    if (!count) return;
    // defineSeq двигаем только если состав объявленных адресов реально
    // изменился: интерфейс по нему перестраивает список строк, а делать это на
    // каждый кадр записи — заметная лишняя работа.
    const bool known = isBitTable(t) ? bits(t).rangeDefined(addr, count)
                                     : regs(t).rangeDefined(addr, count);
    if (!known) defineBlock(t, addr, count, true);
    writeMarks.add(t, addr, count, fc, atMs);
    tags.stampRange(t, addr, count, TagQuality::ok(), nowWallMicros(), TS_LOCAL);
}

void SlaveDevice::noteLocalWrite(Table t, uint32_t addr, uint32_t count) {
    if (!count) return;
    const bool known = isBitTable(t) ? bits(t).rangeDefined(addr, count)
                                     : regs(t).rangeDefined(addr, count);
    if (!known) defineBlock(t, addr, count, true);
    tags.stampRange(t, addr, count, TagQuality::ok(), nowWallMicros(), TS_LOCAL);
}

uint32_t SlaveDevice::definedCount(Table t) const {
    return isBitTable(t) ? bits(t).definedCount() : regs(t).definedCount();
}

// ------------------------------------------- Преобразование значений --------
// Разложить N регистров в «проводной» порядок байт с учётом ByteOrder так,
// чтобы результат читался как обычное big-endian число.
static void normalize(const uint16_t* r, int n, ByteOrder o, uint8_t* out) {
    uint8_t raw[8];
    for (int i = 0; i < n; ++i) { raw[2 * i] = uint8_t(r[i] >> 8); raw[2 * i + 1] = uint8_t(r[i]); }
    const int nb = 2 * n;
    switch (o) {
        case BO_BIG:
            std::memcpy(out, raw, nb);
            break;
        case BO_LITTLE:
            for (int i = 0; i < nb; ++i) out[i] = raw[nb - 1 - i];
            break;
        case BO_BIG_SWAP:
            for (int i = 0; i < n; ++i) { out[2 * i] = raw[2 * i + 1]; out[2 * i + 1] = raw[2 * i]; }
            break;
        case BO_LITTLE_SWAP:
            for (int i = 0; i < n; ++i) {
                out[2 * i]     = raw[2 * (n - 1 - i)];
                out[2 * i + 1] = raw[2 * (n - 1 - i) + 1];
            }
            break;
        default:
            std::memcpy(out, raw, nb);
            break;
    }
}

// Обратное преобразование: big-endian байты -> регистры в нужном порядке.
static void denormalize(const uint8_t* in, int n, ByteOrder o, uint16_t* r) {
    uint8_t raw[8];
    const int nb = 2 * n;
    switch (o) {
        case BO_BIG:
            std::memcpy(raw, in, nb);
            break;
        case BO_LITTLE:
            for (int i = 0; i < nb; ++i) raw[i] = in[nb - 1 - i];
            break;
        case BO_BIG_SWAP:
            for (int i = 0; i < n; ++i) { raw[2 * i] = in[2 * i + 1]; raw[2 * i + 1] = in[2 * i]; }
            break;
        case BO_LITTLE_SWAP:
            for (int i = 0; i < n; ++i) {
                raw[2 * (n - 1 - i)]     = in[2 * i];
                raw[2 * (n - 1 - i) + 1] = in[2 * i + 1];
            }
            break;
        default:
            std::memcpy(raw, in, nb);
            break;
    }
    for (int i = 0; i < n; ++i) r[i] = uint16_t((uint16_t(raw[2 * i]) << 8) | raw[2 * i + 1]);
}

double regsToValue(const uint16_t* r, Format f, ByteOrder o) {
    const int n = formatRegCount(f);
    uint8_t b[8] = {0};
    normalize(r, n, o, b);
    switch (f) {
        case FMT_SIGNED:   return double(int16_t((uint16_t(b[0]) << 8) | b[1]));
        case FMT_UNSIGNED:
        case FMT_HEX:
        case FMT_BINARY:
        case FMT_ASCII:    return double(uint16_t((uint16_t(b[0]) << 8) | b[1]));
        case FMT_LONG:     { uint32_t u = rd32(b); return double(int32_t(u)); }
        case FMT_ULONG:    return double(rd32(b));
        case FMT_FLOAT:    { uint32_t u = rd32(b); float v; std::memcpy(&v, &u, 4); return double(v); }
        case FMT_DOUBLE:   { uint64_t u = 0; for (int i = 0; i < 8; ++i) u = (u << 8) | b[i];
                             double v; std::memcpy(&v, &u, 8); return v; }
        case FMT_LONGLONG: { uint64_t u = 0; for (int i = 0; i < 8; ++i) u = (u << 8) | b[i];
                             return double(int64_t(u)); }
        case FMT_ULONGLONG:{ uint64_t u = 0; for (int i = 0; i < 8; ++i) u = (u << 8) | b[i];
                             return double(u); }
        default:           return 0.0;
    }
}

void valueToRegs(double v, Format f, ByteOrder o, uint16_t* r) {
    const int n = formatRegCount(f);
    uint8_t b[8] = {0};
    switch (f) {
        case FMT_SIGNED:   { int16_t x = int16_t(llround(v)); wr16(b, uint16_t(x)); break; }
        case FMT_UNSIGNED:
        case FMT_HEX:
        case FMT_BINARY:
        case FMT_ASCII:    { uint16_t x = uint16_t(int64_t(llround(v)) & 0xFFFF); wr16(b, x); break; }
        case FMT_LONG:     { int32_t x = int32_t(llround(v)); uint32_t u = uint32_t(x);
                             b[0]=uint8_t(u>>24); b[1]=uint8_t(u>>16); b[2]=uint8_t(u>>8); b[3]=uint8_t(u); break; }
        case FMT_ULONG:    { uint32_t u = uint32_t(int64_t(llround(v)));
                             b[0]=uint8_t(u>>24); b[1]=uint8_t(u>>16); b[2]=uint8_t(u>>8); b[3]=uint8_t(u); break; }
        case FMT_FLOAT:    { float x = float(v); uint32_t u; std::memcpy(&u, &x, 4);
                             b[0]=uint8_t(u>>24); b[1]=uint8_t(u>>16); b[2]=uint8_t(u>>8); b[3]=uint8_t(u); break; }
        case FMT_DOUBLE:   { uint64_t u; std::memcpy(&u, &v, 8);
                             for (int i = 0; i < 8; ++i) b[i] = uint8_t(u >> (56 - 8 * i));
                             break; }
        case FMT_LONGLONG: { int64_t x = int64_t(llround(v)); uint64_t u = uint64_t(x);
                             for (int i = 0; i < 8; ++i) b[i] = uint8_t(u >> (56 - 8 * i));
                             break; }
        case FMT_ULONGLONG:{ uint64_t u = uint64_t(llround(v));
                             for (int i = 0; i < 8; ++i) b[i] = uint8_t(u >> (56 - 8 * i));
                             break; }
        default: break;
    }
    denormalize(b, n, o, r);
}

int formatDigits(Format f) {
    return (f == FMT_FLOAT) ? 4 : (f == FMT_DOUBLE ? 6 : 0);
}

// ------------------------------------------------------------ Симуляция ----
void simFillDefaults(SimEntry& s) {
    const bool bits  = SlaveDevice::isBitTable(s.table);
    const bool real  = (s.format == FMT_FLOAT || s.format == FMT_DOUBLE);
    const double hi  = real ? 100.0 : 1000.0;
    const double stp = real ? 0.5   : 1.0;

    s.minValue = 0.0;
    s.maxValue = hi;
    s.step     = stp;
    s.periodMs = 1000;
    s.cycleMs  = 10000;

    switch (s.kind) {
        case SIM_INCREMENT:
        case SIM_DECREMENT:
            // Раз в секунду на шаг: видно глазами и считается в уме.
            break;
        case SIM_RANDOM:
            s.step = 0.0;            // шаг здесь ни при чём
            break;
        case SIM_SINE:
        case SIM_SAWTOOTH:
        case SIM_TRIANGLE:
            // Такт мелкий, цикл крупный — иначе волна выходит ступеньками.
            s.periodMs = 200;
            s.cycleMs  = 10000;
            s.step     = 0.0;
            break;
        case SIM_SQUARE:
            s.periodMs = 200;
            s.cycleMs  = 4000;       // 2 с внизу, 2 с вверху
            s.step     = 0.0;
            break;
        case SIM_TOGGLE:
            s.periodMs = 1000;
            s.step     = 0.0;
            break;
        case SIM_COPY:
            s.periodMs = 500;
            s.step     = 0.0;
            // Источник по умолчанию — та же таблица, ниже по адресам: так
            // копия хотя бы осмысленна, а не указывает сама на себя.
            s.srcTable   = s.table;
            s.srcAddress = uint16_t(s.address + (bits ? 100 : 100));
            break;
        default:
            break;
    }
    if (bits) { s.minValue = 0.0; s.maxValue = 1.0; s.step = 0.0; }
}

void SlaveDevice::tickSimulation(uint64_t nowMs) {
    static thread_local uint32_t seed = 0x12345678u;
    if (seed == 0) seed = 0x12345678u;

    for (SimEntry& s : sims) {
        if (!s.enabled || s.kind == SIM_NONE) continue;
        if (s.periodMs == 0) s.periodMs = 1;
        if (s.cycleMs  == 0) s.cycleMs  = 1000;
        if (nowMs < s.nextTick) continue;
        // Не «догоняем» пропущенные такты — просто выравниваемся на будущее.
        s.nextTick = nowMs + s.periodMs;

        // Фаза — доля пройденного цикла, общая на весь блок; соседние элементы
        // сдвинуты на четверть, чтобы блок шёл волной, а не одним значением.
        s.phase += double(s.periodMs);
        const double cycle = double(s.cycleMs);
        const double base  = s.phase / cycle;

        if (isBitTable(s.table)) {
            BitTable& t = bits(s.table);
            const BitTable* src = (s.kind == SIM_COPY && isBitTable(s.srcTable))
                                      ? &bits(s.srcTable) : nullptr;
            for (uint16_t k = 0; k < s.count; ++k) {
                uint32_t a = uint32_t(s.address) + k;
                if (a > 0xFFFF) break;
                const bool cur = t.get(uint16_t(a));
                const double ph = base + double(k) * 0.25;
                const double f  = ph - std::floor(ph);
                switch (s.kind) {
                    case SIM_RANDOM:
                        t.set(uint16_t(a), (xorshift(seed) & 1) != 0);
                        break;
                    case SIM_SQUARE:
                    case SIM_SINE:
                    case SIM_SAWTOOTH:
                    case SIM_TRIANGLE:
                        // У бита из волны остаётся только «верх или низ».
                        t.set(uint16_t(a), f >= 0.5);
                        break;
                    case SIM_COPY: {
                        uint32_t sa = uint32_t(s.srcAddress) + k;
                        if (src && sa <= 0xFFFF) t.set(uint16_t(a), src->get(uint16_t(sa)));
                        break;
                    }
                    case SIM_INCREMENT:
                    case SIM_DECREMENT:
                    case SIM_TOGGLE:
                    default:
                        t.set(uint16_t(a), !cur);
                        break;
                }
            }
            continue;
        }

        RegTable& t = regs(s.table);
        const int rn = formatRegCount(s.format);
        const double lo = s.minValue, hi = s.maxValue;
        const double span = (hi > lo) ? (hi - lo) : 1.0;

        // Копия регистров: источник может быть той же таблицей — читаем сначала,
        // пишем потом поэлементно, как и все остальные законы.
        const RegTable* src = (s.kind == SIM_COPY && !isBitTable(s.srcTable))
                                  ? &regs(s.srcTable) : nullptr;

        for (uint16_t k = 0; k < s.count; ++k) {
            uint32_t a = uint32_t(s.address) + uint32_t(k) * rn;
            if (a + rn > 0x10000) break;

            uint16_t cur[4] = {0, 0, 0, 0};
            for (int i = 0; i < rn; ++i) cur[i] = t.get(uint16_t(a + i));
            double v = regsToValue(cur, s.format, s.order);

            const double ph = base + double(k) * 0.25;
            const double f  = ph - std::floor(ph);      // 0…1 внутри цикла
            switch (s.kind) {
                case SIM_INCREMENT:
                    v += s.step;
                    if (v > hi || v < lo) v = lo;
                    break;
                case SIM_DECREMENT:
                    v -= s.step;
                    if (v < lo || v > hi) v = hi;
                    break;
                case SIM_RANDOM:
                    v = lo + span * (double(xorshift(seed)) / 4294967296.0);
                    break;
                case SIM_SINE:
                    v = lo + span * 0.5 * (1.0 + std::sin(2.0 * 3.14159265358979 * f));
                    break;
                case SIM_SAWTOOTH:
                    v = lo + span * f;
                    break;
                case SIM_TRIANGLE:
                    v = lo + span * (f < 0.5 ? 2.0 * f : 2.0 * (1.0 - f));
                    break;
                case SIM_SQUARE:
                    v = (f < 0.5) ? lo : hi;
                    break;
                case SIM_TOGGLE:
                    // У регистра «переключение» — это край и край.
                    v = (v > (lo + hi) * 0.5) ? lo : hi;
                    break;
                case SIM_COPY: {
                    if (!src) break;
                    uint32_t sa = uint32_t(s.srcAddress) + uint32_t(k) * rn;
                    if (sa + rn > 0x10000) break;
                    uint16_t sv[4] = {0, 0, 0, 0};
                    for (int i = 0; i < rn; ++i) sv[i] = src->get(uint16_t(sa + i));
                    v = regsToValue(sv, s.format, s.order);
                    break;
                }
                default:
                    break;
            }
            uint16_t out[4] = {0, 0, 0, 0};
            valueToRegs(v, s.format, s.order, out);
            for (int i = 0; i < rn; ++i) t.set(uint16_t(a + i), out[i]);
        }
    }
}

}  // namespace mb
