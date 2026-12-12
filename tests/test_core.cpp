// Автономные тесты ядра: CRC/LRC, кодек PDU по всем функциям, обрамление
// кадров RTU/ASCII/TCP, преобразование форматов, симуляция.
// Собирается и под Linux, и под Windows — не зависит от транспорта.
#include "../src/core/crc.h"
#include "../src/core/datamodel.h"
#include "../src/core/framer.h"
#include "../src/core/pdu.h"
#include "../src/core/event.h"
#include "../src/core/tag.h"
#include "../src/core/traffic.h"
#include "../src/io/mbplus.h"
#include "../src/config/project_io.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

using namespace mb;

static int g_fail = 0, g_total = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        ++g_total;                                                            \
        if (!(cond)) {                                                        \
            ++g_fail;                                                         \
            std::printf("  FAIL %s:%d  ", __FILE__, __LINE__);                \
            std::printf(__VA_ARGS__);                                         \
            std::printf("\n");                                                \
        }                                                                     \
    } while (0)

// Индекс комбобокса -> код функции (для построения образцов .mbs).
static uint32_t funcFromIdxForTest(uint32_t idx) {
    switch (idx) {
        case 0: return 1; case 1: return 2; case 2: return 3; case 3: return 4; default: return 23;
    }
}
// Имена файлов в тестах — кириллические. Под Windows узкие fopen/remove
// работают в текущей кодовой странице и такое имя портят, поэтому здесь —
// те же Win32-вызовы, что и в самом импорте.
#ifdef _WIN32
static std::wstring widenForTest(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
    return w;
}
static bool writeRawForTest(const std::string& path, const std::string& data) {
    HANDLE h = CreateFileW(widenForTest(path).c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    const BOOL ok = WriteFile(h, data.data(), DWORD(data.size()), &wr, nullptr);
    CloseHandle(h);
    return ok && wr == data.size();
}
static void removeForTest(const std::string& path) {
    DeleteFileW(widenForTest(path).c_str());
}
static bool readWholeFileForTest(const std::string& path, std::string& out) {
    HANDLE h = CreateFileW(widenForTest(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    out.clear();
    char buf[4096];
    DWORD rd = 0;
    while (ReadFile(h, buf, DWORD(sizeof(buf)), &rd, nullptr) && rd) out.append(buf, rd);
    CloseHandle(h);
    return true;
}
#else
static bool writeRawForTest(const std::string& path, const std::string& data) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    const size_t n = std::fwrite(data.data(), 1, data.size(), f);
    std::fclose(f);
    return n == data.size();
}
static void removeForTest(const std::string& path) { std::remove(path.c_str()); }
static bool readWholeFileForTest(const std::string& path, std::string& out) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out.clear();
    char buf[4096];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    std::fclose(f);
    return true;
}
#endif

static std::string hex(const uint8_t* p, size_t n) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < n; ++i) { std::snprintf(b, 4, "%02X", p[i]); s += b; if (i + 1 < n) s += ' '; }
    return s;
}

// --------------------------------------------------------------------- CRC --
static void testCrc() {
    std::printf("CRC / LRC\n");
    // Эталон: 01 03 00 00 00 0A -> CRC C5 CD (младший байт первым)
    const uint8_t f1[] = {0x01, 0x03, 0x00, 0x00, 0x00, 0x0A};
    uint16_t c = crc16(f1, sizeof(f1));
    CHECK((c & 0xFF) == 0xC5 && (c >> 8) == 0xCD, "CRC=%04X", c);

    // Эталон: 11 03 00 6B 00 03 -> 76 87
    const uint8_t f2[] = {0x11, 0x03, 0x00, 0x6B, 0x00, 0x03};
    c = crc16(f2, sizeof(f2));
    CHECK((c & 0xFF) == 0x76 && (c >> 8) == 0x87, "CRC=%04X", c);

    // Из рабочего стенда пользователя: 11 03 02 2C 00 01 -> 46 EB
    const uint8_t f3[] = {0x11, 0x03, 0x02, 0x2C, 0x00, 0x01};
    c = crc16(f3, sizeof(f3));
    CHECK((c & 0xFF) == 0x46 && (c >> 8) == 0xEB, "CRC=%04X", c);

    uint8_t buf[8];
    std::memcpy(buf, f1, 6);
    uint16_t n = 6;
    crcAppend(buf, n);
    CHECK(n == 8 && crcCheck(buf, n), "crcAppend/crcCheck");

    // LRC: ':' 11 03 006B 0003 -> LRC 7E
    const uint8_t a[] = {0x11, 0x03, 0x00, 0x6B, 0x00, 0x03};
    CHECK(lrc(a, sizeof(a)) == 0x7E, "LRC=%02X", lrc(a, sizeof(a)));
}

// ------------------------------------------------------------- Форматы -----
static void testFormats() {
    std::printf("Форматы и порядок байт\n");
    // 123.456f = 0x42F6E979
    uint16_t r[4] = {0x42F6, 0xE979, 0, 0};
    double v = regsToValue(r, FMT_FLOAT, BO_BIG);
    CHECK(std::fabs(v - 123.456) < 0.001, "float ABCD = %f", v);

    uint16_t rw[4] = {0xE979, 0x42F6, 0, 0};
    v = regsToValue(rw, FMT_FLOAT, BO_LITTLE_SWAP);
    CHECK(std::fabs(v - 123.456) < 0.001, "float CDAB = %f", v);

    uint16_t rb[4] = {0xF642, 0x79E9, 0, 0};
    v = regsToValue(rb, FMT_FLOAT, BO_BIG_SWAP);
    CHECK(std::fabs(v - 123.456) < 0.001, "float BADC = %f", v);

    uint16_t rl[4] = {0x79E9, 0xF642, 0, 0};
    v = regsToValue(rl, FMT_FLOAT, BO_LITTLE);
    CHECK(std::fabs(v - 123.456) < 0.001, "float DCBA = %f", v);

    // Круговой прогон по всем форматам и порядкам.
    const double samples[] = {0, 1, -1, 12345, -12345, 70000, -70000, 3.5, -2.25};
    for (int f = 0; f < FMT_COUNT; ++f) {
        for (int o = 0; o < BO_COUNT; ++o) {
            for (double s : samples) {
                Format ff = Format(f);
                if (ff == FMT_ASCII || ff == FMT_BINARY || ff == FMT_HEX) continue;
                // подгоняем образец под диапазон формата
                double x = s;
                const bool isUnsigned = (ff == FMT_UNSIGNED || ff == FMT_ULONG || ff == FMT_ULONGLONG);
                if (isUnsigned && x < 0) continue;
                if (formatRegCount(ff) == 1) {
                    if (ff == FMT_SIGNED) { if (x < -32768 || x > 32767) continue; }
                    else { if (x < 0 || x > 65535) continue; }
                }
                if (ff != FMT_FLOAT && ff != FMT_DOUBLE) x = std::trunc(x);
                uint16_t reg[4] = {0, 0, 0, 0};
                valueToRegs(x, ff, ByteOrder(o), reg);
                double back = regsToValue(reg, ff, ByteOrder(o));
                CHECK(std::fabs(back - x) < 1e-6 * (std::fabs(x) + 1),
                      "roundtrip %s/%s %f -> %f", formatName(ff), byteOrderName(ByteOrder(o)), x, back);
            }
        }
    }
    // int16 отрицательное
    uint16_t neg[1] = {0xFFFF};
    CHECK(regsToValue(neg, FMT_SIGNED, BO_BIG) == -1.0, "int16 -1");
    CHECK(regsToValue(neg, FMT_UNSIGNED, BO_BIG) == 65535.0, "uint16 65535");
}

// ------------------------------------------------------- Обработка PDU -----
static void testSlaveReadWrite() {
    std::printf("Slave: чтение и запись\n");
    SlaveDevice d;
    d.unitId = 17;
    for (int i = 0; i < 10; ++i) d.holding.set(uint16_t(100 + i), uint16_t(0x1000 + i));
    d.holding.define(100, 10);
    for (int i = 0; i < 16; ++i) d.coil.set(uint16_t(i), (i % 3) == 0);
    d.coil.define(0, 16);

    // FC03
    PduBuf q;
    req::read(q, FC_READ_HOLDING, 100, 10);
    SlaveResult r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.respond && r.exception == 0, "FC03 respond");
    CHECK(r.pdu.len == 2 + 20, "FC03 len=%u", r.pdu.len);
    CHECK(r.pdu[0] == 0x03 && r.pdu[1] == 20, "FC03 header");
    CHECK(rd16(r.pdu.data + 2) == 0x1000, "FC03 first reg");
    CHECK(rd16(r.pdu.data + 2 + 18) == 0x1009, "FC03 last reg");

    RespInfo ri = parseResponse(r.pdu.data, r.pdu.len, q.data, q.len);
    CHECK(ri.ok && ri.count == 10, "parse FC03");

    // FC01
    req::read(q, FC_READ_COILS, 0, 16);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 4 && r.pdu[1] == 2, "FC01 len");
    bool bits[16];
    ri = parseResponse(r.pdu.data, r.pdu.len, q.data, q.len);
    CHECK(ri.ok, "parse FC01");
    unpackBits(ri.data, 16, bits);
    for (int i = 0; i < 16; ++i) CHECK(bits[i] == ((i % 3) == 0), "coil %d", i);

    // FC06 + проверка записи
    req::writeSingleReg(q, 100, 0xBEEF);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 5 && d.holding.get(100) == 0xBEEF, "FC06");

    // FC05
    req::writeSingleCoil(q, 5, true);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 5 && d.coil.get(5), "FC05");

    // FC16
    uint16_t vals[5] = {1, 2, 3, 4, 5};
    req::writeMultiRegs(q, 200, 5, vals);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 5 && d.holding.get(204) == 5, "FC16");
    ri = parseResponse(r.pdu.data, r.pdu.len, q.data, q.len);
    CHECK(ri.ok, "parse FC16");

    // FC15
    bool wb[12] = {1,0,1,1, 0,0,1,0, 1,1,0,1};
    uint8_t packed[2];
    packBits(wb, 12, packed);
    req::writeMultiCoils(q, 300, 12, packed);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 5, "FC15 resp");
    for (int i = 0; i < 12; ++i) CHECK(d.coil.get(uint16_t(300 + i)) == wb[i], "FC15 bit %d", i);

    // FC22 Mask Write: 0x12 & 0xF2 | (0x25 & ~0xF2) = 0x12 | 0x05 = 0x17
    d.holding.set(400, 0x0012);
    req::maskWriteReg(q, 400, 0x00F2, 0x0025);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(d.holding.get(400) == 0x0017, "FC22 = %04X", d.holding.get(400));

    // FC23
    uint16_t wd[3] = {0xAA, 0xBB, 0xCC};
    req::readWriteMultiRegs(q, 100, 4, 500, 3, wd);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu[0] == 0x17 && r.pdu[1] == 8, "FC23 header");
    CHECK(d.holding.get(500) == 0xAA && d.holding.get(502) == 0xCC, "FC23 write");

    // FC24 FIFO
    d.holding.set(600, 3);
    d.holding.set(601, 0x1111); d.holding.set(602, 0x2222); d.holding.set(603, 0x3333);
    req::readFifoQueue(q, 600);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 3 + 8 && rd16(r.pdu.data + 3) == 3, "FC24");
    CHECK(rd16(r.pdu.data + 5) == 0x1111, "FC24 v0");

    // Широковещательная запись — ответа быть не должно
    req::writeSingleReg(q, 100, 0x1234);
    r = slaveProcess(d, q.data, q.len, true);
    CHECK(!r.respond && d.holding.get(100) == 0x1234, "broadcast");
}

static void testSlaveDiagnostics() {
    std::printf("Slave: диагностика и служебные функции\n");
    SlaveDevice d;
    PduBuf q;
    SlaveResult r;

    // FC07
    d.exceptionStatus = 0x5A;
    req::readExceptionStatus(q);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 2 && r.pdu[1] == 0x5A, "FC07");

    // FC08 sub 0 — эхо
    req::diagnostics(q, DIAG_RETURN_QUERY, 0xA537);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 5 && rd16(r.pdu.data + 3) == 0xA537, "FC08/00");

    // FC08 sub 0x0B — счётчик сообщений шины
    req::diagnostics(q, DIAG_BUS_MSG_COUNT, 0);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu.len == 5 && rd16(r.pdu.data + 3) == d.counters.busMessage, "FC08/0B");

    // FC08 sub 0x04 — Listen Only: ответа нет, далее молчим
    req::diagnostics(q, DIAG_FORCE_LISTEN_ONLY, 0);
    r = slaveProcess(d, q.data, q.len, false);
    // Режим включает команда мастера, и только его: настройки инжектора
    // отказов (потери, задержки) она трогать не должна.
    CHECK(!r.respond && d.listenOnlyForced && !d.fault.enabled, "FC08/04 listen only");
    req::read(q, FC_READ_HOLDING, 0, 1);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(!r.respond, "listen only: молчим");
    // Перезапуск обмена выводит из режима, но сам остаётся без ответа.
    req::diagnostics(q, DIAG_RESTART_COMM, 0x0000);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(!r.respond && !d.listenOnlyForced, "FC08/01 в listen only: вышли молча");
    req::read(q, FC_READ_HOLDING, 0, 1);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.respond && !r.exception, "после перезапуска отвечаем");
    // Вне listen only перезапуск отвечает эхом; поле данных — только 0000/FF00.
    req::diagnostics(q, DIAG_RESTART_COMM, 0xFF00);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.respond && r.pdu.len == 5 && rd16(r.pdu.data + 3) == 0xFF00, "FC08/01 restart");
    req::diagnostics(q, DIAG_RESTART_COMM, 0x1234);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_DATA_VALUE, "FC08/01: данные не 0000/FF00");
    // FC08/00 — эхо данных любой длины.
    {
        const uint8_t echo[] = {0x08, 0x00, 0x00, 0xA5, 0x37, 0x01, 0x02};
        r = slaveProcess(d, echo, sizeof(echo), false);
        CHECK(r.respond && r.pdu.len == sizeof(echo) &&
              std::memcmp(r.pdu.data, echo, sizeof(echo)) == 0, "FC08/00: эхо любой длины");
    }

    // FC11: счётчик событий растёт на выполненном запросе и стоит на
    // исключении и на самих запросах 11/12.
    {
        req::getCommEventCounter(q);
        r = slaveProcess(d, q.data, q.len, false);
        const uint16_t c0 = rd16(r.pdu.data + 3);
        CHECK(r.pdu.len == 5 && c0 == d.eventCounter, "FC11");
        req::read(q, FC_READ_HOLDING, 0, 1);
        slaveProcess(d, q.data, q.len, false);
        CHECK(d.eventCounter == uint16_t(c0 + 1), "FC11: выполненный запрос считается");
        const uint8_t bad[] = {0x03, 0x00, 0x00, 0x00, 0x00};       // количество 0
        r = slaveProcess(d, bad, sizeof(bad), false);
        CHECK(r.exception == EX_ILLEGAL_DATA_VALUE && d.eventCounter == uint16_t(c0 + 1),
              "FC11: исключение не считается");
        req::getCommEventLog(q);
        slaveProcess(d, q.data, q.len, false);
        req::getCommEventCounter(q);
        slaveProcess(d, q.data, q.len, false);
        CHECK(d.eventCounter == uint16_t(c0 + 1), "FC11: запросы 11 и 12 не считаются");
    }

    // FC12: журнал событий — свежие первыми; исключение помечено в событии
    // передачи (бит 6 — признак, бит 0 — исключение чтения).
    {
        const uint8_t bad[] = {0x03, 0x00, 0x00, 0x00, 0x00};
        slaveProcess(d, bad, sizeof(bad), false);
        const size_t before = d.eventLog.size();
        req::getCommEventLog(q);
        r = slaveProcess(d, q.data, q.len, false);
        CHECK(r.pdu[0] == 0x0C && r.pdu[1] == uint8_t(6 + before), "FC12");
        CHECK(before >= 2 && r.pdu[8] == 0x41 && r.pdu[9] == 0x80,
              "FC12: событие передачи с исключением, затем событие приёма");
        d.pushEvent(0x20);
        CHECK(d.eventLog.front() == 0x20, "FC12: свежее событие первым");
    }

    // FC17
    d.serverIdString = "MBVSim-TEST";
    req::reportServerId(q);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu[1] == 12 && r.pdu[r.pdu.len - 1] == 0xFF, "FC17 len=%u", r.pdu[1]);

    // FC20/21 файловые записи
    uint16_t rec[4] = {0x0DEA, 0x0DEB, 0x0DEC, 0x0DED};
    req::writeFileRecord(q, 4, 7, 4, rec);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.respond && r.exception == 0, "FC21 write");
    req::readFileRecord(q, 4, 7, 4);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == 0 && r.pdu[1] == 10 && rd16(r.pdu.data + 4) == 0x0DEA, "FC20 read");

    // FC43/14 идентификация
    req::readDeviceIdent(q, 1, 0);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.pdu[0] == 0x2B && r.pdu[1] == 0x0E && r.pdu[6] == 3, "FC43 basic objects=%u", r.pdu[6]);
    req::readDeviceIdent(q, 4, 0x01);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == 0 && r.pdu[6] == 1, "FC43 specific");
    req::readDeviceIdent(q, 4, 0x77);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_DATA_ADDRESS, "FC43 нет объекта");
}

static void testSlaveErrors() {
    std::printf("Slave: исключения\n");
    SlaveDevice d;
    PduBuf q;
    SlaveResult r;

    // Неизвестная функция
    q.clear(); q.push(0x65); q.push(0); q.push(0);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_FUNCTION && r.pdu[0] == 0xE5, "EX 01");

    // Некорректное количество
    q.clear(); q.push(FC_READ_HOLDING); q.push16(0); q.push16(0);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_DATA_VALUE, "EX 03 qty=0");

    q.clear(); q.push(FC_READ_HOLDING); q.push16(0); q.push16(126);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_DATA_VALUE, "EX 03 qty=126");

    // Выход за границу адресного пространства
    q.clear(); q.push(FC_READ_HOLDING); q.push16(65530); q.push16(10);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_DATA_ADDRESS, "EX 02 wrap");

    // Строгая адресация
    d.strictAddress = true;
    d.holding.define(10, 5);
    req::read(q, FC_READ_HOLDING, 10, 5);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == 0, "strict: определённый блок");
    req::read(q, FC_READ_HOLDING, 10, 6);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_DATA_ADDRESS, "strict: выход за блок");
    d.strictAddress = false;

    // Принудительное исключение (инжектор отказов)
    d.fault.enabled = true;
    d.fault.forcedException = EX_SERVER_BUSY;
    req::read(q, FC_READ_HOLDING, 0, 1);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_SERVER_BUSY, "forced exception");

    // Ограничение по конкретной функции: включаем только для FC06 (индекс 5)
    d.fault.forcedFcMask = 1u << 5;
    req::read(q, FC_READ_HOLDING, 0, 1);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == 0, "маска: FC03 не затронут");
    req::writeSingleReg(q, 0, 1);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_SERVER_BUSY, "маска: FC06 затронут");

    // FC05 с недопустимым значением
    d.fault = FaultConfig{};
    q.clear(); q.push(FC_WRITE_SINGLE_COIL); q.push16(0); q.push16(0x1234);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.exception == EX_ILLEGAL_DATA_VALUE, "FC05 значение");
}

// ------------------------------------------------------------- Кадры -------
static void testFramerRtu() {
    std::printf("Кадры RTU\n");
    uint8_t adu[kMaxAduAscii];
    PduBuf q;
    req::read(q, FC_READ_HOLDING, 0x006B, 3);
    uint16_t n = buildAdu(MODE_RTU, 0x11, 0, q.data, q.len, adu);
    CHECK(n == 8, "RTU len=%u", n);
    CHECK(hex(adu, n) == "11 03 00 6B 00 03 76 87", "RTU adu = %s", hex(adu, n).c_str());

    FrameAssembler fa;
    fa.configure(MODE_RTU, ROLE_SLAVE);
    Frame f;
    // Побайтовая подача — кадр должен собраться по предсказанной длине
    for (uint16_t i = 0; i < n; ++i) {
        fa.push(adu + i, 1);
        bool got = fa.next(f);
        CHECK(got == (i == n - 1), "RTU сборка на байте %u", i);
    }
    CHECK(f.crcOk && f.unit == 0x11 && f.pduLen == 5, "RTU разбор");
    CHECK(f.pdu[0] == 0x03 && rd16(f.pdu + 1) == 0x006B, "RTU PDU");

    // Два кадра подряд в одном буфере
    fa.reset();
    fa.push(adu, n); fa.push(adu, n);
    CHECK(fa.next(f) && f.crcOk, "RTU кадр 1 из пары");
    CHECK(fa.next(f) && f.crcOk, "RTU кадр 2 из пары");
    CHECK(!fa.next(f), "RTU больше кадров нет");

    // Битая CRC + пауза
    fa.reset();
    uint8_t bad[8]; std::memcpy(bad, adu, 8); bad[7] ^= 0xFF;
    fa.push(bad, 8); fa.onGap();
    CHECK(fa.next(f) && !f.crcOk, "RTU битая CRC");

    // Кадр неизвестной функции закрывается по паузе
    fa.reset();
    uint8_t unk[6] = {0x11, 0x65, 0x01, 0x02, 0x00, 0x00};
    fa.push(unk, 6); fa.onGap();
    CHECK(fa.next(f) && f.rawLen == 6, "RTU неизвестная функция по паузе");

    // Переменная длина: FC16
    uint16_t vals[3] = {1, 2, 3};
    req::writeMultiRegs(q, 10, 3, vals);
    n = buildAdu(MODE_RTU, 5, 0, q.data, q.len, adu);
    fa.reset();
    fa.push(adu, n);
    CHECK(fa.next(f) && f.crcOk && f.unit == 5 && f.pduLen == q.len, "RTU FC16");

    // Ответ (роль master): FC03 с byte count
    SlaveDevice d;
    d.holding.set(0x6B, 0x022B);
    req::read(q, FC_READ_HOLDING, 0x006B, 3);
    SlaveResult r = slaveProcess(d, q.data, q.len, false);
    n = buildAdu(MODE_RTU, 0x11, 0, r.pdu.data, r.pdu.len, adu);
    FrameAssembler fm; fm.configure(MODE_RTU, ROLE_MASTER);
    fm.push(adu, n);
    CHECK(fm.next(f) && f.crcOk && f.pduLen == 8, "RTU ответ FC03 pduLen=%u", f.pduLen);

    // Ответ-исключение
    uint8_t e[2] = {0x83, 0x02};
    n = buildAdu(MODE_RTU, 0x11, 0, e, 2, adu);
    fm.reset(); fm.push(adu, n);
    CHECK(fm.next(f) && f.crcOk && f.pduLen == 2, "RTU исключение");
}

static void testFramerAscii() {
    std::printf("Кадры ASCII\n");
    uint8_t adu[kMaxAduAscii];
    PduBuf q;
    req::read(q, FC_READ_HOLDING, 0x006B, 3);
    uint16_t n = buildAdu(MODE_ASCII, 0x11, 0, q.data, q.len, adu);
    std::string s(reinterpret_cast<char*>(adu), n);
    CHECK(s == ":1103006B00037E\r\n", "ASCII adu = [%s]", s.c_str());

    FrameAssembler fa;
    fa.configure(MODE_ASCII, ROLE_SLAVE);
    Frame f;
    // подаём по одному символу
    for (uint16_t i = 0; i < n; ++i) { fa.push(adu + i, 1); if (i + 1 < n) CHECK(!fa.next(f), "ASCII рано на %u", i); }
    CHECK(fa.next(f), "ASCII кадр собран");
    CHECK(f.crcOk && f.unit == 0x11 && f.pduLen == 5, "ASCII разбор");
    CHECK(f.pdu[0] == 0x03 && rd16(f.pdu + 1) == 0x006B, "ASCII PDU");

    // Мусор перед двоеточием отбрасывается
    fa.reset();
    const char* junk = "\r\nxx";
    fa.push(reinterpret_cast<const uint8_t*>(junk), 4);
    fa.push(adu, n);
    CHECK(fa.next(f) && f.crcOk, "ASCII с мусором");

    // Испорченный LRC
    fa.reset();
    std::string bad = s; bad[13] = (bad[13] == '7') ? '8' : '7';
    fa.push(reinterpret_cast<const uint8_t*>(bad.data()), bad.size());
    CHECK(fa.next(f) && !f.crcOk, "ASCII битый LRC");
}

static void testFramerTcp() {
    std::printf("Кадры TCP\n");
    uint8_t adu[kMaxAduAscii];
    PduBuf q;
    req::read(q, FC_READ_HOLDING, 0x006B, 3);
    uint16_t n = buildAdu(MODE_TCP, 0x11, 0x1234, q.data, q.len, adu);
    CHECK(n == 12, "TCP len=%u", n);
    CHECK(hex(adu, n) == "12 34 00 00 00 06 11 03 00 6B 00 03", "TCP adu = %s", hex(adu, n).c_str());

    FrameAssembler fa;
    fa.configure(MODE_TCP, ROLE_SLAVE);
    Frame f;
    for (uint16_t i = 0; i < n; ++i) { fa.push(adu + i, 1); if (i + 1 < n) CHECK(!fa.next(f), "TCP рано %u", i); }
    CHECK(fa.next(f), "TCP кадр собран");
    CHECK(f.tid == 0x1234 && f.pid == 0 && f.unit == 0x11 && f.pduLen == 5 && f.lenOk, "TCP разбор");

    // Склейка нескольких кадров (характерно для TCP)
    fa.reset();
    fa.push(adu, n); fa.push(adu, n); fa.push(adu, n);
    int cnt = 0; while (fa.next(f)) ++cnt;
    CHECK(cnt == 3, "TCP склейка = %d", cnt);
}

// ---------------------------------------------------- Сквозной прогон ------
static void testEndToEnd() {
    std::printf("Сквозной прогон master -> slave -> master\n");
    SlaveDevice d;
    d.unitId = 30;
    for (int i = 0; i < 125; ++i) d.holding.set(uint16_t(0xA602 + i), uint16_t(i * 7));
    d.holding.define(0xA602, 125);

    for (int m = 0; m < 3; ++m) {
        Mode mode = Mode(m);
        uint8_t reqAdu[kMaxAduAscii], respAdu[kMaxAduAscii];
        PduBuf q;
        req::read(q, FC_READ_HOLDING, 0xA602, 125);
        uint16_t rn = buildAdu(mode, 30, 0x0007, q.data, q.len, reqAdu);

        FrameAssembler fs; fs.configure(mode, ROLE_SLAVE);
        fs.push(reqAdu, rn);
        if (mode == MODE_RTU) fs.onGap();
        Frame f;
        CHECK(fs.next(f) && f.crcOk && f.unit == 30, "%s: slave принял", modeName(mode));

        SlaveResult r = slaveProcess(d, f.pdu, f.pduLen, f.unit == 0);
        CHECK(r.respond && r.exception == 0, "%s: slave ответил", modeName(mode));

        uint16_t sn = buildAdu(mode, 30, f.tid, r.pdu.data, r.pdu.len, respAdu);
        FrameAssembler fm; fm.configure(mode, ROLE_MASTER);
        fm.push(respAdu, sn);
        if (mode == MODE_RTU) fm.onGap();
        Frame g;
        CHECK(fm.next(g) && g.crcOk, "%s: master принял", modeName(mode));
        if (mode == MODE_TCP) CHECK(g.tid == 0x0007, "%s: TID сохранён", modeName(mode));

        RespInfo ri = parseResponse(g.pdu, g.pduLen, q.data, q.len);
        CHECK(ri.ok && ri.count == 125, "%s: разбор ответа (%s)", modeName(mode),
              ri.error ? ri.error : "");
        if (ri.ok) {
            CHECK(rd16(ri.data) == 0, "%s: значение 0", modeName(mode));
            CHECK(rd16(ri.data + 248) == 124 * 7, "%s: значение 124", modeName(mode));
        }
    }
}

// ------------------------------------------------------------ Симуляция ----
static void testSimulation() {
    std::printf("Симуляция значений\n");
    SlaveDevice d;
    SimEntry s;
    s.table = TBL_HOLDING; s.address = 0; s.count = 4;
    s.kind = SIM_INCREMENT; s.format = FMT_UNSIGNED;
    s.minValue = 0; s.maxValue = 10; s.step = 1; s.periodMs = 100;
    d.sims.push_back(s);

    uint64_t t = 0;
    for (int i = 0; i < 5; ++i) { d.tickSimulation(t); t += 100; }
    CHECK(d.holding.get(0) == 5, "инкремент = %u", d.holding.get(0));
    for (int i = 0; i < 8; ++i) { d.tickSimulation(t); t += 100; }
    CHECK(d.holding.get(0) <= 10, "инкремент в пределах, = %u", d.holding.get(0));

    // Синус во float
    d.sims.clear();
    SimEntry s2;
    s2.table = TBL_INPUT; s2.address = 10; s2.count = 1;
    s2.kind = SIM_SINE; s2.format = FMT_FLOAT; s2.order = BO_BIG;
    s2.minValue = -50; s2.maxValue = 50; s2.periodMs = 50; s2.cycleMs = 1000;
    d.sims.push_back(s2);
    double mn = 1e9, mx = -1e9;
    t = 0;
    for (int i = 0; i < 400; ++i) {
        d.tickSimulation(t); t += 50;
        uint16_t rr[2] = {d.input.get(10), d.input.get(11)};
        double v = regsToValue(rr, FMT_FLOAT, BO_BIG);
        if (v < mn) mn = v;
        if (v > mx) mx = v;
    }
    CHECK(mn < -45 && mx > 45, "синус диапазон [%f..%f]", mn, mx);

    // Переключение бита
    d.sims.clear();
    SimEntry s3;
    s3.table = TBL_DISCRETE; s3.address = 3; s3.count = 1;
    s3.kind = SIM_TOGGLE; s3.periodMs = 10;
    d.sims.push_back(s3);
    t = 0;
    d.tickSimulation(t); t += 10;
    bool a = d.discrete.get(3);
    d.tickSimulation(t);
    CHECK(d.discrete.get(3) != a, "переключение бита");
}

// Каждый закон должен менять значение — и менять его по-своему.
//
// До 1.9.0 работали только инкремент, декремент и случайное: у волн период
// цикла был жёстко равен одной секунде, а такт по умолчанию — тоже секунде,
// и фаза за такт проходила ровно целый период. Синус всё время отдавал
// середину, пила и меандр — минимум, треугольник — минимум. Со стороны это
// выглядело так, будто закон не работает вовсе; так оно и было. Этот тест
// гоняет каждый закон на значениях по умолчанию — тех самых, которые диалог
// подставляет сам, — и проверяет, что значение действительно живёт.
static void testSimulationLaws() {
    std::printf("Симуляция: все законы на значениях по умолчанию\n");

    struct Probe { SimKind kind; const char* name; };
    const Probe waves[] = {
        {SIM_INCREMENT, "Инкремент"}, {SIM_DECREMENT, "Декремент"},
        {SIM_RANDOM, "Случайное"},    {SIM_SINE, "Синус"},
        {SIM_SAWTOOTH, "Пила"},       {SIM_TRIANGLE, "Треугольник"},
        {SIM_SQUARE, "Меандр"},       {SIM_TOGGLE, "Переключение"},
    };

    for (const Probe& p : waves) {
        SlaveDevice d;
        SimEntry s;
        s.table = TBL_HOLDING; s.address = 0; s.count = 1;
        s.format = FMT_UNSIGNED; s.kind = p.kind;
        simFillDefaults(s);
        CHECK(s.periodMs >= 10 && s.cycleMs >= s.periodMs,
              "%s: такт %u мс, цикл %u мс — осмысленно", p.name,
              unsigned(s.periodMs), unsigned(s.cycleMs));
        d.sims.push_back(s);

        // Два полных цикла с шагом в такт.
        std::vector<uint16_t> seen;
        uint64_t t = 0;
        const int steps = int(2 * s.cycleMs / s.periodMs) + 4;
        for (int i = 0; i < steps; ++i) {
            d.tickSimulation(t);
            t += s.periodMs;
            seen.push_back(d.holding.get(0));
        }
        uint16_t lo = 0xFFFF, hi = 0;
        for (uint16_t v : seen) { if (v < lo) lo = v; if (v > hi) hi = v; }
        CHECK(hi > lo, "%s: значение меняется (%u…%u)", p.name, unsigned(lo), unsigned(hi));
        CHECK(hi <= uint16_t(s.maxValue) && lo >= uint16_t(s.minValue),
              "%s: не выходит за диапазон %g…%g", p.name, s.minValue, s.maxValue);

        // Волна обязана пройти и низ, и верх диапазона, а не топтаться рядом.
        if (p.kind == SIM_SINE || p.kind == SIM_SAWTOOTH ||
            p.kind == SIM_TRIANGLE || p.kind == SIM_SQUARE) {
            const double span = s.maxValue - s.minValue;
            CHECK(double(lo) < s.minValue + span * 0.15 &&
                  double(hi) > s.maxValue - span * 0.15,
                  "%s: доходит до обоих краёв (%u…%u)", p.name, unsigned(lo), unsigned(hi));
        }
    }

    // Меандр: ровно два значения, край и край.
    {
        SlaveDevice d;
        SimEntry s;
        s.table = TBL_HOLDING; s.address = 0; s.count = 1;
        s.format = FMT_UNSIGNED; s.kind = SIM_SQUARE;
        simFillDefaults(s);
        d.sims.push_back(s);
        bool onlyEdges = true;
        uint64_t t = 0;
        for (int i = 0; i < 40; ++i) {
            d.tickSimulation(t); t += s.periodMs;
            const uint16_t v = d.holding.get(0);
            if (v != uint16_t(s.minValue) && v != uint16_t(s.maxValue)) onlyEdges = false;
        }
        CHECK(onlyEdges, "меандр принимает только два значения");
    }

    // Копия: значение берётся из другой таблицы и повторяет её.
    {
        SlaveDevice d;
        for (int i = 0; i < 4; ++i) d.input.set(uint16_t(100 + i), uint16_t(777 + i));
        SimEntry s;
        s.table = TBL_HOLDING; s.address = 0; s.count = 4;
        s.format = FMT_UNSIGNED; s.kind = SIM_COPY;
        simFillDefaults(s);
        s.srcTable = TBL_INPUT; s.srcAddress = 100;
        d.sims.push_back(s);
        d.tickSimulation(0);
        CHECK(d.holding.get(0) == 777 && d.holding.get(3) == 780,
              "копия регистров: %u…%u", d.holding.get(0), d.holding.get(3));
        d.input.set(100, 12345);
        d.tickSimulation(s.periodMs);
        CHECK(d.holding.get(0) == 12345, "копия следует за источником: %u", d.holding.get(0));
    }

    // Копия битов — из битов.
    {
        SlaveDevice d;
        d.discrete.set(50, true);
        d.discrete.set(51, false);
        SimEntry s;
        s.table = TBL_COIL; s.address = 0; s.count = 2;
        s.kind = SIM_COPY;
        simFillDefaults(s);
        s.srcTable = TBL_DISCRETE; s.srcAddress = 50;
        d.sims.push_back(s);
        d.tickSimulation(0);
        CHECK(d.coil.get(0) && !d.coil.get(1), "копия битов");
    }

    // Биты: волна превращается в «верх или низ», а не стоит на месте.
    {
        SlaveDevice d;
        SimEntry s;
        s.table = TBL_COIL; s.address = 0; s.count = 1;
        s.kind = SIM_SQUARE;
        simFillDefaults(s);
        d.sims.push_back(s);
        bool sawOn = false, sawOff = false;
        uint64_t t = 0;
        for (int i = 0; i < 40; ++i) {
            d.tickSimulation(t); t += s.periodMs;
            if (d.coil.get(0)) sawOn = true; else sawOff = true;
        }
        CHECK(sawOn && sawOff, "меандр на бите даёт и 0, и 1");
    }

    // Период волны и такт — разные вещи: при одном и том же такте более
    // длинный цикл должен давать более пологую кривую.
    {
        auto swing = [](uint32_t cycleMs) {
            SlaveDevice d;
            SimEntry s;
            s.table = TBL_HOLDING; s.address = 0; s.count = 1;
            s.format = FMT_UNSIGNED; s.kind = SIM_SAWTOOTH;
            simFillDefaults(s);
            s.periodMs = 100; s.cycleMs = cycleMs;
            d.sims.push_back(s);
            d.tickSimulation(0);
            const int a = int(d.holding.get(0));
            d.tickSimulation(100);
            return std::abs(int(d.holding.get(0)) - a);
        };
        const int fast = swing(1000), slow = swing(10000);
        CHECK(fast > slow, "короткий цикл круче длинного: %d против %d", fast, slow);
    }
}

static void testDataModel() {
    std::printf("Модель данных\n");
    SlaveDevice d;
    CHECK(!d.holding.allocated(), "таблица не выделена до первого обращения");
    d.holding.set(0, 1);
    CHECK(d.holding.allocated(), "таблица выделена по требованию");
    d.defineBlock(TBL_HOLDING, 1000, 50);
    CHECK(d.holding.rangeDefined(1000, 50), "блок определён");
    CHECK(!d.holding.rangeDefined(1000, 51), "за границей блока");
    // set() меняет значение, но не объявляет адрес — объявление делает defineBlock().
    CHECK(d.definedCount(TBL_HOLDING) == 50, "счётчик = %u", d.definedCount(TBL_HOLDING));
    d.defineBlock(TBL_HOLDING, 1010, 10, false);
    CHECK(d.definedCount(TBL_HOLDING) == 40, "снятие определения");

    d.defineBlock(TBL_COIL, 0, 100);
    CHECK(d.coil.definedCount() == 100, "биты определены");
    d.coil.set(99, true);
    CHECK(d.coil.get(99) && !d.coil.get(98), "установка бита");
}

// ------------------------------------------------------- Файл проекта ------
static void testProjectFile() {
    std::printf("Сохранение и загрузка проекта\n");
    Project p;
    p.title = "Проверочный проект";
    p.addDefaultLink();
    p.links.back().name = "Канал РТУ";
    p.links.back().kind = LINK_SERIAL;
    p.links.back().serial.port = "COM7";
    p.links.back().serial.baud = 57600;
    p.addDefaultDevice(p.links.back().id);
    SlaveDevice* d = p.devices.back().get();
    d->name = "Устройство с русским именем";
    d->unitId = 33;
    for (int i = 0; i < 50; ++i) d->holding.set(uint16_t(1000 + i), uint16_t(i * 3));
    d->defineBlock(TBL_HOLDING, 1000, 50);
    for (int i = 0; i < 24; ++i) d->coil.set(uint16_t(i), (i % 4) == 0);
    d->defineBlock(TBL_COIL, 0, 24);
    d->fault.enabled = true;
    d->fault.dropPercent = 7;
    d->fault.responseDelayMs = 42;
    SimEntry s;
    s.table = TBL_INPUT; s.address = 10; s.count = 3; s.kind = SIM_SINE;
    s.format = FMT_FLOAT; s.minValue = -5; s.maxValue = 5; s.periodMs = 250;
    d->sims.push_back(s);
    p.addDefaultPoll(p.links.back().id);
    p.polls.back().name = "Опрос уровня";
    p.polls.back().fc = FC_READ_INPUT;
    p.polls.back().address = 77;
    p.polls.back().quantity = 12;

    // Имя файла с кириллицей — проверяем работу с широкими путями.
    const std::string path = "тест_проекта.mbv";
    std::string err;
    CHECK(saveProjectFile(p, path, err), "сохранение: %s", err.c_str());

    Project q;
    CHECK(loadProjectFile(q, path, err), "загрузка: %s", err.c_str());
    CHECK(q.title == "Проверочный проект", "заголовок = %s", q.title.c_str());
    CHECK(q.links.size() == 1 && q.devices.size() == 1 && q.polls.size() == 1,
          "состав: %u/%u/%u", unsigned(q.links.size()), unsigned(q.devices.size()),
          unsigned(q.polls.size()));
    if (!q.links.empty()) {
        CHECK(q.links[0].name == "Канал РТУ", "имя канала = %s", q.links[0].name.c_str());
        CHECK(q.links[0].serial.port == "COM7" && q.links[0].serial.baud == 57600, "параметры порта");
    }
    if (!q.devices.empty()) {
        SlaveDevice* e = q.devices[0].get();
        CHECK(e->name == "Устройство с русским именем", "имя устройства = %s", e->name.c_str());
        CHECK(e->unitId == 33, "unit id = %u", unsigned(e->unitId));
        // Новое устройство приходит без листов — объявлено ровно то, что выше.
        CHECK(e->holding.definedCount() == 50, "объявлено регистров = %u", e->holding.definedCount());
        CHECK(e->holding.get(1000) == 0 && e->holding.get(1049) == 49 * 3, "значения регистров");
        CHECK(e->coil.definedCount() == 24, "объявлено битов = %u", e->coil.definedCount());
        CHECK(e->coil.get(0) && !e->coil.get(1) && e->coil.get(4), "значения битов");
        CHECK(e->fault.enabled && e->fault.dropPercent == 7 && e->fault.responseDelayMs == 42,
              "инжектор отказов");
        CHECK(e->sims.size() == 1 && e->sims[0].kind == SIM_SINE && e->sims[0].format == FMT_FLOAT,
              "симуляция");
    }
    if (!q.polls.empty()) {
        CHECK(q.polls[0].name == "Опрос уровня" && q.polls[0].address == 77 &&
              q.polls[0].quantity == 12, "определение опроса");
    }

    // CSV
    int n = 0;
    CHECK(exportDeviceCsv(*p.devices[0], "тест_регистров.csv", err), "экспорт CSV: %s", err.c_str());
    Project r;
    r.addDefaultDevice(-1);
    CHECK(importDeviceCsv(*r.devices[0], "тест_регистров.csv", err, n), "импорт CSV: %s", err.c_str());
    CHECK(n == 74, "импортировано значений = %d", n);   // 50 регистров + 24 бита
    CHECK(r.devices[0]->holding.get(1049) == 49 * 3, "значение из CSV");

    removeForTest("тест_проекта.mbv");
    removeForTest("тест_регистров.csv");
}

// ------------------------------- Импорт файлов Modbus Poll / Modbus Slave ---
// Файлы собираются по восстановленной структуре: заголовок, область данных,
// WINDOWPLACEMENT, геометрия таблицы, хвост с Unit ID / функцией / адресом.
static void putU32(std::string& s, uint32_t v) {
    s += char(v & 0xFF); s += char((v >> 8) & 0xFF);
    s += char((v >> 16) & 0xFF); s += char((v >> 24) & 0xFF);
}
static void putPlacement(std::string& s, int l, int t, int r, int b) {
    putU32(s, 44); putU32(s, 0); putU32(s, 1);
    for (int i = 0; i < 4; ++i) putU32(s, 0xFFFFFFFFu);
    putU32(s, uint32_t(l)); putU32(s, uint32_t(t));
    putU32(s, uint32_t(r)); putU32(s, uint32_t(b));
}

static std::string makeMbp(uint32_t slave, uint32_t funcIdx, uint32_t qty,
                           uint32_t addr, uint32_t scan) {
    std::string s;
    putU32(s, 7002); putU32(s, 96); putU32(s, funcIdx); putU32(s, 11);
    putU32(s, qty); putU32(s, slave); putU32(s, 0); putU32(s, 0);
    while (s.size() < 512) s += char(0);
    putPlacement(s, 0, 0, 1067, 369);
    putU32(s, 4);                      // служебное поле перед определением
    putU32(s, slave); putU32(s, funcIdx); putU32(s, qty); putU32(s, addr); putU32(s, scan);
    for (uint32_t i = 0; i < qty; ++i) putU32(s, 200);   // высоты строк
    putU32(s, 0); putU32(s, 0); putU32(s, 0);
    putU32(s, slave); putU32(s, funcIdx); putU32(s, addr); putU32(s, 1);
    for (int i = 0; i < 6; ++i) putU32(s, 0);
    return s;
}

static std::string makeMbs(uint32_t slave, uint32_t funcIdx, uint32_t qty, uint32_t addr) {
    std::string s;
    putU32(s, 6102); putU32(s, 120); putU32(s, 512); putU32(s, funcFromIdxForTest(funcIdx));
    putU32(s, 50); putU32(s, 45); putU32(s, 0); putU32(s, 0);
    while (s.size() < 2048) s += char(0);               // область данных
    putU32(s, 0); putU32(s, 0); putU32(s, 0);
    putPlacement(s, 116, 62, 387, 552);
    putU32(s, 0); putU32(s, 0);
    putU32(s, 12); putU32(s, qty);
    for (int i = 0; i < 12; ++i) putU32(s, 928);
    for (uint32_t i = 0; i < qty; ++i) putU32(s, 240);
    for (int i = 0; i < 4; ++i) putU32(s, 0);
    putU32(s, slave); putU32(s, funcIdx); putU32(s, addr);
    for (int i = 0; i < 8; ++i) putU32(s, 0);
    return s;
}

static void testModbusToolImport() {
    std::printf("Импорт файлов Modbus Poll / Modbus Slave\n");
    std::string err;

    // --- Modbus Poll: Unit 1, FC03, адрес 0, 100 значений, период 900 мс
    {
        const std::string f = "проверка_poll.mbp";
        std::string data = makeMbp(1, 2, 100, 0, 900);
        CHECK(writeRawForTest(f, data), "создан образец .mbp");
        Project p;
        ImportReport rep;
        CHECK(importModbusToolFile(p, f, rep, err), "импорт .mbp: %s", err.c_str());
        CHECK(rep.links == 1 && rep.polls == 1, "создан канал и опрос: %d/%d", rep.links, rep.polls);
        if (!p.polls.empty()) {
            const PollDef& q = p.polls[0];
            CHECK(q.unitId == 1, "unit = %u", unsigned(q.unitId));
            CHECK(q.fc == FC_READ_HOLDING, "функция = %u", unsigned(q.fc));
            CHECK(q.address == 0, "адрес = %u", unsigned(q.address));
            CHECK(q.quantity == 100, "количество = %u", unsigned(q.quantity));
            CHECK(q.periodMs == 900, "период = %u", unsigned(q.periodMs));
        }
        if (!p.links.empty()) CHECK(p.links[0].role == ROLE_MASTER, "роль канала master");
        removeForTest(f);
    }

    // --- Modbus Poll: другие значения, функция 02 (дискретные входы)
    {
        const std::string f = "проверка_poll2.mbp";
        CHECK(writeRawForTest(f, makeMbp(37, 1, 64, 1234, 250)), "образец 2");
        Project p;
        ImportReport rep;
        CHECK(importModbusToolFile(p, f, rep, err), "импорт .mbp 2: %s", err.c_str());
        if (!p.polls.empty()) {
            const PollDef& q = p.polls[0];
            CHECK(q.unitId == 37 && q.fc == FC_READ_DISCRETE_INPUTS && q.address == 1234 &&
                  q.quantity == 64 && q.periodMs == 250,
                  "поля: unit %u fc %u адрес %u x%u %u мс", unsigned(q.unitId), unsigned(q.fc),
                  unsigned(q.address), unsigned(q.quantity), unsigned(q.periodMs));
        }
        removeForTest(f);
    }

    // --- Modbus Slave: Unit 1, FC03, адрес 0, 10 регистров
    {
        const std::string f = "проверка_slave.mbs";
        CHECK(writeRawForTest(f, makeMbs(1, 2, 10, 0)), "создан образец .mbs");
        Project p;
        ImportReport rep;
        CHECK(importModbusToolFile(p, f, rep, err), "импорт .mbs: %s", err.c_str());
        CHECK(rep.links == 1 && rep.devices == 1 && rep.blocks == 1,
              "канал/устройство/блок: %d/%d/%d", rep.links, rep.devices, rep.blocks);
        if (!p.devices.empty()) {
            SlaveDevice* d = p.devices[0].get();
            CHECK(d->unitId == 1, "unit = %u", unsigned(d->unitId));
            CHECK(d->holding.definedCount() == 10, "объявлено 4x = %u", d->holding.definedCount());
            CHECK(d->holding.rangeDefined(0, 10), "блок 0..9");
        }
        if (!p.links.empty()) CHECK(p.links[0].role == ROLE_SLAVE, "роль канала slave");
        removeForTest(f);
    }

    // --- Modbus Slave: катушки, Unit 30, адрес 100, 24 бита
    {
        const std::string f = "проверка_slave2.mbs";
        CHECK(writeRawForTest(f, makeMbs(30, 0, 24, 100)), "образец .mbs 2");
        Project p;
        ImportReport rep;
        CHECK(importModbusToolFile(p, f, rep, err), "импорт .mbs 2: %s", err.c_str());
        if (!p.devices.empty()) {
            SlaveDevice* d = p.devices[0].get();
            CHECK(d->unitId == 30, "unit = %u", unsigned(d->unitId));
            CHECK(d->coil.rangeDefined(100, 24), "катушки 100..123");
        }
        removeForTest(f);
    }

    // --- Мусор вместо файла: импорт обязан отказать, а не выдумать данные
    {
        const std::string f = "проверка_мусор.mbp";
        std::string junk;
        for (int i = 0; i < 300; ++i) junk += char((i * 37) & 0xFF);
        CHECK(writeRawForTest(f, junk), "образец мусора");
        Project p;
        ImportReport rep;
        const bool ok = importModbusToolFile(p, f, rep, err);
        CHECK(!ok, "мусор отклонён");
        CHECK(p.links.empty() && p.polls.empty(), "проект не изменён при отказе");
        removeForTest(f);
    }
}


// ------------------------------------- Отметки записей мастера у slave ------
// Именно на них держится онлайн-просмотр в таблице: что мастер записал, куда
// и когда, и появление новых адресов без перевыбора узла.
static void testMasterWriteMarks() {
    std::printf("Slave: отметки записей мастера\n");
    SlaveDevice d;
    d.unitId = 1;
    d.defineBlock(TBL_HOLDING, 0, 4);
    const uint64_t seq0 = d.defineSeq;

    CHECK(d.writeMarks.find(TBL_HOLDING, 0) == nullptr, "до обмена отметок нет");

    // FC06 в уже объявленный адрес: отметка появляется, состав адресов не меняется.
    PduBuf q;
    req::writeSingleReg(q, 2, 0x1234);
    SlaveResult r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.respond && r.exception == 0, "FC06 принят");
    const WriteMark* m = d.writeMarks.find(TBL_HOLDING, 2);
    CHECK(m != nullptr, "отметка по адресу 2 есть");
    if (m) {
        CHECK(m->fc == FC_WRITE_SINGLE_REG, "код функции в отметке = %u", unsigned(m->fc));
        CHECK(m->addr == 2 && m->count == 1, "адрес и количество: %u x%u",
              unsigned(m->addr), unsigned(m->count));
    }
    CHECK(d.defineSeq == seq0, "состав адресов не менялся — счётчик на месте");
    CHECK(d.writeMarks.find(TBL_HOLDING, 3) == nullptr, "соседний адрес не помечен");
    CHECK(d.writeMarks.find(TBL_COIL, 2) == nullptr, "чужая таблица не помечена");

    // FC16 в необъявленный диапазон: адреса появляются, счётчик состава растёт.
    const uint16_t vals[3] = {10, 20, 30};
    req::writeMultiRegs(q, 100, 3, vals);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.respond && r.exception == 0, "FC16 принят");
    CHECK(d.defineSeq != seq0, "новые адреса — счётчик состава изменился");
    CHECK(d.holding.rangeDefined(100, 3), "адреса 100..102 объявлены");
    CHECK(d.holding.get(101) == 20, "значение записано: %u", d.holding.get(101));
    const WriteMark* m2 = d.writeMarks.find(TBL_HOLDING, 101);
    CHECK(m2 != nullptr && m2->fc == FC_WRITE_MULTI_REGS, "отметка FC16");
    if (m && m2) CHECK(m2->seq > m->seq, "свежая отметка новее прежней");

    // Биты — своя таблица.
    req::writeSingleCoil(q, 7, true);
    r = slaveProcess(d, q.data, q.len, false);
    CHECK(r.respond && r.exception == 0, "FC05 принят");
    CHECK(d.writeMarks.find(TBL_COIL, 7) != nullptr, "отметка по катушке 7");

    // Кольцо не должно переполняться и терять свежие отметки.
    for (int i = 0; i < int(WriteMarkRing::kSize) + 20; ++i) {
        req::writeSingleReg(q, uint16_t(200 + i), uint16_t(i));
        slaveProcess(d, q.data, q.len, false);
    }
    CHECK(d.writeMarks.find(TBL_HOLDING, uint16_t(200 + int(WriteMarkRing::kSize) + 19)) != nullptr,
          "последняя отметка на месте после переполнения кольца");
    CHECK(d.writeMarks.find(TBL_HOLDING, 2) == nullptr, "самые старые отметки вытеснены");
    // Значения при этом никуда не делись — вытесняются только отметки.
    CHECK(d.holding.get(2) == 0x1234, "значение по адресу 2 сохранилось");

    // Чтение отметок не ставит: они только про запись.
    const uint64_t before = d.writeMarks.seq();
    req::read(q, FC_READ_HOLDING, 0, 4);
    slaveProcess(d, q.data, q.len, false);
    CHECK(d.writeMarks.seq() == before, "чтение отметок не добавляет");
}

// ------------------------------------------- Определения записи (master) ----
static void testWriteDefs() {
    std::printf("Определения записи\n");

    // Количество значений подгоняется под функцию: 05/06 — одно, 22 — маска.
    WriteDef w;
    w.fc = FC_WRITE_MULTI_REGS;
    w.address = 10;
    w.quantity = 4;
    w.normalize();
    CHECK(w.regs.size() == 4 && w.bits.empty(), "FC16: 4 регистра, битов нет");
    CHECK(w.table() == TBL_HOLDING, "FC16 пишет в 4x");

    w.fc = FC_WRITE_MULTI_COILS;
    w.quantity = 12;
    w.normalize();
    CHECK(w.bits.size() == 12 && w.regs.empty(), "FC15: 12 битов, регистров нет");
    CHECK(w.table() == TBL_COIL && w.isBitFc(), "FC15 пишет в 0x");

    w.fc = FC_WRITE_SINGLE_REG;
    w.quantity = 7;
    w.normalize();
    CHECK(w.effectiveQuantity() == 1 && w.regs.size() == 1, "FC06 — ровно одно значение");

    w.fc = FC_MASK_WRITE_REG;
    CHECK(w.effectiveQuantity() == 0, "FC22 значений не передаёт");

    // Сохранение и загрузка: значения обязаны пережить запись в файл.
    Project p;
    p.addDefaultLink();
    p.links[0].role = ROLE_MASTER;
    p.addDefaultWrite(p.links[0].id);
    CHECK(p.writes.size() == 1 && p.writeStates.size() == 1, "определение и его состояние созданы");
    {
        WriteDef& d = p.writes[0];
        d.name = "Уставки";
        d.fc = FC_WRITE_MULTI_REGS;
        d.unitId = 17;
        d.address = 1000;
        d.quantity = 5;
        d.periodic = true;
        d.periodMs = 250;
        d.format = FMT_LONG;
        d.order = BO_LITTLE_SWAP;
        d.normalize();
        for (size_t i = 0; i < d.regs.size(); ++i) d.regs[i] = uint16_t(0x1000 + i);
    }
    // И битовое определение — у него значения хранятся иначе.
    p.addDefaultWrite(p.links[0].id);
    {
        WriteDef& d = p.writes[1];
        d.fc = FC_WRITE_MULTI_COILS;
        d.address = 40;
        d.quantity = 6;
        d.normalize();
        d.bits = {1, 0, 1, 1, 0, 1};
    }

    const std::string path = "тест_записей.mbv";
    std::string err;
    CHECK(saveProjectFile(p, path, err), "сохранение: %s", err.c_str());

    Project q;
    CHECK(loadProjectFile(q, path, err), "загрузка: %s", err.c_str());
    CHECK(q.writes.size() == 2, "определений после загрузки: %u", unsigned(q.writes.size()));
    CHECK(q.writeStates.size() == q.writes.size(), "состояния созданы под каждое определение");
    if (q.writes.size() == 2) {
        const WriteDef& d = q.writes[0];
        CHECK(d.name == "Уставки", "имя: %s", d.name.c_str());
        CHECK(d.unitId == 17 && d.fc == FC_WRITE_MULTI_REGS, "unit и функция");
        CHECK(d.address == 1000 && d.quantity == 5, "адрес %u x%u",
              unsigned(d.address), unsigned(d.quantity));
        CHECK(d.periodic && d.periodMs == 250, "периодическая отправка, %u мс",
              unsigned(d.periodMs));
        CHECK(d.format == FMT_LONG && d.order == BO_LITTLE_SWAP, "формат и порядок байт");
        CHECK(d.regs.size() == 5, "значений: %u", unsigned(d.regs.size()));
        bool same = d.regs.size() == 5;
        for (size_t i = 0; same && i < d.regs.size(); ++i)
            same = (d.regs[i] == uint16_t(0x1000 + i));
        CHECK(same, "значения совпали");

        const WriteDef& b = q.writes[1];
        CHECK(b.isBitFc() && b.bits.size() == 6, "битовое определение: %u битов",
              unsigned(b.bits.size()));
        const uint8_t want[6] = {1, 0, 1, 1, 0, 1};
        bool bsame = b.bits.size() == 6;
        for (size_t i = 0; bsame && i < 6; ++i) bsame = (b.bits[i] == want[i]);
        CHECK(bsame, "биты совпали");
    }

    // Удаление определения не должно рассинхронизировать списки.
    const int id0 = q.writes[0].id;
    q.removeWrite(id0);
    CHECK(q.writes.size() == 1 && q.writeStates.size() == 1, "после удаления списки согласованы");
    CHECK(q.writeIndexById(id0) < 0, "удалённое определение не находится");
    CHECK(q.writeIndexById(q.writes[0].id) == 0, "оставшееся находится по индексу 0");

    // Удаление канала уносит и его определения записи.
    Project z;
    z.addDefaultLink();
    z.links[0].role = ROLE_MASTER;
    z.addDefaultWrite(z.links[0].id);
    z.addDefaultWrite(z.links[0].id);
    z.removeLink(z.links[0].id);
    CHECK(z.writes.empty() && z.writeStates.empty(), "определения удалены вместе с каналом");

    removeForTest(path);
}


// Монитор забирает из журнала только новое: по seq последней показанной записи.
static void testTrafficSince() {
    std::printf("Журнал обмена: выборка только новых записей\n");
    TrafficLog log;
    log.setCapacity(64);                  // меньше 64 журнал не бывает
    std::vector<TrafficEntry> out;
    log.snapshotSince(0, out, 100);
    CHECK(out.empty(), "пустой журнал — пусто");

    for (int i = 0; i < 5; ++i) log.addNote(1, DIR_INFO, "a");
    log.snapshotSince(0, out, 100);
    CHECK(out.size() == 5, "с нуля — все пять (%u)", unsigned(out.size()));
    const uint64_t last = out.back().seq;
    CHECK(out.front().seq < last, "по порядку возрастания seq");

    log.snapshotSince(last, out, 100);
    CHECK(out.empty(), "нового нет — пусто");

    for (int i = 0; i < 3; ++i) log.addNote(1, DIR_INFO, "b");
    log.snapshotSince(last, out, 100);
    CHECK(out.size() == 3 && out.front().seq == last + 1, "только три новых, первая — следующая за last");

    // Кольцо переполнилось: старые записи вытеснены, новые считаются верно —
    // их больше, чем помещается, и выборка отдаёт весь хвост кольца.
    for (int i = 0; i < 80; ++i) log.addNote(1, DIR_INFO, "c");
    log.snapshotSince(last, out, 100);
    CHECK(out.size() == 64, "после переполнения — весь хвост кольца (%u)", unsigned(out.size()));
    CHECK(out.back().seq == last + 83, "последняя запись — самая новая");
    log.snapshotSince(last, out, 3);
    CHECK(out.size() == 3, "предел выборки соблюдён (%u)", unsigned(out.size()));
}

// ------------------------------------------ Пояснения в журнале обмена ------
// Сообщения об ошибках линии длинные и на кириллице. Обрезка по байтам ломала
// последнюю букву, и в мониторе появлялся мусорный символ.
static void testTrafficNotes() {
    std::printf("Журнал обмена: пояснения\n");
    TrafficLog log;
    log.setCapacity(64);

    // Ровно то сообщение, на котором это и вылезло.
    const char* real = "192.168.1.141: соединение отклонено (порт закрыт)";
    log.addNote(1, DIR_ERR, real, TF_LINK_ERROR);
    TrafficEntry e;
    CHECK(log.at(0, e), "запись добавлена");
    CHECK(std::strcmp(e.note, real) == 0, "сообщение целиком: «%s»", e.note);
    CHECK((e.flags & TF_LINK_ERROR) != 0, "помечено как ошибка линии");
    CHECK((e.flags & TF_TIMEOUT) == 0, "и не как тайм-аут");

    // Заведомо длинное: обрезка обязана попасть на границу символа.
    std::string longNote;
    while (longNote.size() < 1000) longNote += "соединение отклонено ";
    log.addNote(1, DIR_ERR, longNote.c_str(), TF_LINK_ERROR);
    CHECK(log.at(1, e), "длинная запись добавлена");
    const size_t n = std::strlen(e.note);
    CHECK(n > 0 && n < sizeof(e.note), "обрезано до %u байт", unsigned(n));
    CHECK(std::memcmp(e.note, longNote.data(), n) == 0, "начало совпадает с оригиналом");

    // Проверка корректности UTF-8: ни одного оборванного символа.
    bool valid = true;
    for (size_t i = 0; i < n;) {
        const uint8_t c = uint8_t(e.note[i]);
        size_t need = 0;
        if (c < 0x80) need = 1;
        else if ((c & 0xE0) == 0xC0) need = 2;
        else if ((c & 0xF0) == 0xE0) need = 3;
        else if ((c & 0xF8) == 0xF0) need = 4;
        else { valid = false; break; }
        if (i + need > n) { valid = false; break; }
        for (size_t k = 1; k < need; ++k)
            if ((uint8_t(e.note[i + k]) & 0xC0) != 0x80) { valid = false; break; }
        if (!valid) break;
        i += need;
    }
    CHECK(valid, "обрезанная строка остаётся корректной UTF-8");

    // Пустое и предельное по длине — без выхода за границы буфера.
    log.addNote(1, DIR_INFO, "");
    CHECK(log.at(2, e) && e.note[0] == 0, "пустое пояснение");
    const std::string exact(sizeof(e.note) - 1, 'A');
    log.addNote(1, DIR_INFO, exact.c_str());
    CHECK(log.at(3, e) && std::strlen(e.note) == sizeof(e.note) - 1,
          "строка ровно по размеру буфера помещается целиком");
}

// ------------------------------------------------ Теги: значение и качество --
static void testTagValue() {
    std::printf("Теги: значение, качество, время\n");

    // --- Variant: число в объединении, строка и байты в буфере
    Variant v = Variant::ofI64(-1234, DT_INT32);
    CHECK(v.type() == DT_INT32, "тип Int32");
    CHECK(v.toI64() == -1234, "знаковое значение = %lld", (long long)v.toI64());
    CHECK(v.toDouble() == -1234.0, "перевод в double");
    CHECK(v.text() == "-1234", "текст = %s", v.text().c_str());

    Variant u = Variant::ofU64(65535, DT_UINT16);
    CHECK(u.toU64() == 65535, "беззнаковое значение");
    CHECK(u.text() == "65535", "текст беззнакового = %s", u.text().c_str());

    Variant f = Variant::ofDouble(1.5, DT_FLOAT);
    CHECK(std::fabs(f.toDouble() - 1.5) < 1e-9, "double значение");
    CHECK(f.toI64() == 1, "усечение в целое");

    Variant b = Variant::ofBool(true);
    CHECK(b.toBool() && b.text() == "1", "бит");

    Variant st = Variant::ofString("Насос 1");
    CHECK(st.type() == DT_STRING && st.text() == "Насос 1", "строка = %s", st.text().c_str());

    const uint8_t raw[3] = {0x01, 0xAB, 0xFF};
    Variant by = Variant::ofBytes(raw, 3);
    CHECK(by.type() == DT_BYTES && by.text() == "01 AB FF", "байты = %s", by.text().c_str());
    CHECK(by.raw().size() == 3, "длина байтов");

    Variant empty;
    CHECK(empty.empty() && empty.type() == DT_NONE, "пустое значение");
    CHECK(empty.text().empty(), "пустое значение печатается пустой строкой");

    // Значения разных типов не равны, даже если число то же самое: иначе
    // Int16(1) и Bool(true) считались бы одной и той же величиной.
    CHECK(Variant::ofI64(1, DT_INT16) != Variant::ofBool(true), "тип входит в сравнение");
    CHECK(Variant::ofI64(7, DT_INT16) == Variant::ofI64(7, DT_INT16), "равные значения");

    // --- Качество
    CHECK(TagQuality::ok().good(), "хорошее качество");
    CHECK(!TagQuality::bad(QR_TIMEOUT).good(), "плохое качество");
    CHECK(std::string(qualityName(TagQuality::bad(QR_TIMEOUT))) == "нет ответа",
          "подпись тайм-аута = %s", qualityName(TagQuality::bad(QR_TIMEOUT)));
    CHECK(std::string(qualityName(TagQuality::ok())) == "хорошее", "подпись хорошего");
    CHECK(std::string(timeSourceName(TS_DEVICE)) == "устройство", "источник времени");

    // Качество по умолчанию — «данных ещё не было», а не «хорошее»: точка,
    // по которой не было обмена, не должна выглядеть достоверной.
    TagValue tv;
    CHECK(!tv.good() && tv.quality.reason == QR_NEVER_READ, "качество по умолчанию");
}

// ------------------------------------------------ Разреженное хранилище -----
static void testTagStore() {
    std::printf("Теги: разреженное хранилище\n");
    TagStore ts;
    CHECK(ts.empty() && ts.size() == 0, "пустое хранилище");
    CHECK(ts.find(TBL_HOLDING, 5) == nullptr, "точки нет");

    ts.stamp(TBL_HOLDING, 10, TagQuality::ok(), 1000, TS_LOCAL);
    const TagValue* p = ts.find(TBL_HOLDING, 10);
    CHECK(p != nullptr, "точка заведена");
    CHECK(p && p->good() && p->timeUs == 1000, "качество и время проставлены");
    CHECK(ts.size() == 1, "заведена ровно одна точка: размер = %u", unsigned(ts.size()));

    // Одинаковые адреса в разных таблицах — разные точки.
    ts.stamp(TBL_COIL, 10, TagQuality::bad(QR_TIMEOUT), 2000, TS_LOCAL);
    CHECK(ts.size() == 2, "таблица входит в ключ");
    CHECK(ts.find(TBL_HOLDING, 10)->good(), "точка 4x не затронута");
    CHECK(!ts.find(TBL_COIL, 10)->good(), "точка 0x своя");

    // Диапазон: часть точек уже есть, часть появляется впервые.
    ts.stampRange(TBL_HOLDING, 8, 5, TagQuality::bad(QR_NOT_CONNECTED), 3000, TS_DEVICE);
    CHECK(ts.size() == 6, "8..12 плюс 0x:10 = 6 точек, получилось %u", unsigned(ts.size()));
    for (uint32_t a = 8; a < 13; ++a) {
        const TagValue* q = ts.find(TBL_HOLDING, a);
        CHECK(q && q->quality.reason == QR_NOT_CONNECTED && q->timeUs == 3000 &&
              q->timeSource == TS_DEVICE, "точка %u диапазона", unsigned(a));
    }
    CHECK(ts.find(TBL_HOLDING, 7) == nullptr && ts.find(TBL_HOLDING, 13) == nullptr,
          "за границами диапазона точек нет");

    // Точки хранятся упорядоченно — на это опирается двоичный поиск.
    bool sorted = true;
    for (size_t i = 1; i < ts.items().size(); ++i)
        if (ts.items()[i - 1].key >= ts.items()[i].key) sorted = false;
    CHECK(sorted, "точки упорядочены по ключу");

    // Значение переживает простановку качества: отметка времени не должна
    // стирать то, что протокол уже положил в точку.
    TagValue withValue;
    withValue.value = Variant::ofU64(42, DT_UINT16);
    ts.set(TBL_INPUT, 3, withValue);
    ts.stamp(TBL_INPUT, 3, TagQuality::ok(), 4000, TS_LOCAL);
    const TagValue* iv = ts.find(TBL_INPUT, 3);
    CHECK(iv && iv->value.toU64() == 42 && iv->good(), "значение сохранилось");

    ts.erase(TBL_INPUT, 3);
    CHECK(ts.find(TBL_INPUT, 3) == nullptr, "точка удалена");
    ts.eraseRange(TBL_HOLDING, 8, 5);
    CHECK(ts.find(TBL_HOLDING, 10) == nullptr, "диапазон удалён");
    CHECK(ts.find(TBL_COIL, 10) != nullptr, "соседняя таблица не задета");

    ts.clear();
    CHECK(ts.empty(), "очистка");
}

// --------------------------------------- Качество и время у slave-устройства --
static void testDeviceStamps() {
    std::printf("Теги: отметки качества и времени устройства\n");
    SlaveDevice d;
    d.defineBlock(TBL_HOLDING, 0, 4);
    CHECK(d.tags.empty(), "объявление блока само по себе точек не заводит");

    // Запись мастера: адреса получают качество и время.
    d.noteMasterWrite(TBL_HOLDING, 1, 2, FC_WRITE_MULTI_REGS, nowMillis());
    CHECK(d.tags.size() == 2, "две точки после записи мастера, получилось %u",
          unsigned(d.tags.size()));
    const TagValue* t1 = d.tags.find(TBL_HOLDING, 1);
    CHECK(t1 && t1->good(), "качество записанной точки хорошее");
    CHECK(t1 && t1->timeUs > 0 && t1->timeSource == TS_LOCAL,
          "время местное и ненулевое");
    CHECK(d.tags.find(TBL_HOLDING, 0) == nullptr, "соседний адрес не тронут");

    // Правка значения в таблице — такой же источник, как и запись мастера.
    d.noteLocalWrite(TBL_HOLDING, 3, 1);
    CHECK(d.tags.find(TBL_HOLDING, 3) != nullptr, "правка в таблице оставляет отметку");

    // Запись по неизвестному адресу заводит и адрес, и точку.
    d.noteMasterWrite(TBL_COIL, 100, 1, FC_WRITE_SINGLE_COIL, nowMillis());
    CHECK(d.coil.defined(100), "адрес объявлен");
    CHECK(d.tags.find(TBL_COIL, 100) != nullptr, "точка заведена");

    // Снятый блок уносит свои точки.
    d.defineBlock(TBL_HOLDING, 1, 2, false);
    CHECK(d.tags.find(TBL_HOLDING, 1) == nullptr, "точка снятого блока удалена");
    CHECK(d.tags.find(TBL_HOLDING, 3) != nullptr, "точка вне блока осталась");

    d.clearAll();
    CHECK(d.tags.empty(), "очистка устройства очищает и точки");
}

// -------------------------------------------- Журнал событий: кольцо --------
static void testEventLog() {
    std::printf("События: кольцо, порядок и переполнение\n");
    EventLog log;
    log.setCapacity(64);
    CHECK(log.size() == 0 && log.lastSeq() == 0, "пустой журнал");

    Event e;
    e.kind = EV_VALUE;
    e.linkId = 1;
    e.table = TBL_HOLDING;
    for (uint32_t i = 0; i < 10; ++i) {
        e.addr = i;
        e.value.value = Variant::ofU64(100 + i, DT_UINT16);
        log.push(e);
    }
    CHECK(log.size() == 10, "10 событий, получилось %u", unsigned(log.size()));
    CHECK(log.lastSeq() == 10 && log.firstSeq() == 1, "номера 1..10");
    CHECK(log.dropped() == 0, "ничего не потеряно");

    // Номер проставляет журнал, а не отправитель: именно он задаёт порядок
    // доставки, даже если метки времени совпали.
    Event got;
    CHECK(log.at(0, got) && got.seq == 1 && got.addr == 0, "первое событие");
    CHECK(log.at(9, got) && got.seq == 10 && got.addr == 9, "последнее событие");
    CHECK(!log.at(10, got), "за пределами — ничего");

    // Чтение с того места, где получатель остановился.
    std::vector<Event> tail;
    CHECK(log.readAfter(7, tail) && tail.size() == 3, "после 7-го осталось 3, получилось %u",
          unsigned(tail.size()));
    CHECK(!tail.empty() && tail[0].seq == 8 && tail.back().seq == 10, "порядок сохранён");
    CHECK(log.readAfter(10, tail) && tail.empty(), "получатель в курсе — читать нечего");

    // Переполнение: вытесняются самые старые, и об этом сообщается.
    for (uint32_t i = 10; i < 100; ++i) {
        e.addr = i;
        log.push(e);
    }
    CHECK(log.size() == 64, "кольцо держит ровно ёмкость: %u", unsigned(log.size()));
    CHECK(log.lastSeq() == 100, "номера не сбрасываются: %llu", (unsigned long long)log.lastSeq());
    CHECK(log.firstSeq() == 37, "самое старое сохранившееся = 37, получилось %llu",
          (unsigned long long)log.firstSeq());
    CHECK(log.dropped() == 36, "вытеснено 36, получилось %llu", (unsigned long long)log.dropped());

    // Главное свойство: получатель, отставший дальше ёмкости кольца, обязан
    // узнать о разрыве, а не тихо получить кусок. В 104 и DNP3 после такого
    // положено запрашивать полный срез состояния.
    CHECK(!log.readAfter(5, tail), "отставший получатель узнаёт о разрыве");
    CHECK(log.readAfter(36, tail) && tail.size() == 64, "с границы читается всё кольцо");
    CHECK(log.readAfter(90, tail) && tail.size() == 10, "хвост читается целиком");
    CHECK(!tail.empty() && tail[0].seq == 91, "хвост начинается с нужного номера");

    // Ограничение размера порции.
    CHECK(log.readAfter(36, tail, 5) && tail.size() == 5, "порция ограничена");
    CHECK(!tail.empty() && tail[0].seq == 37, "порция начинается с начала");

    // Выключенный журнал не стоит ничего и ничего не принимает.
    log.setEnabled(false);
    const uint64_t before = log.lastSeq();
    log.push(e);
    CHECK(log.lastSeq() == before, "выключенный журнал не пишет");
    log.setEnabled(true);

    // Обрезка пояснения по границе символа UTF-8: поле конечное, а резать
    // посередине кириллической буквы нельзя — получится мусорный знак.
    Event note;
    std::string longNote;
    while (longNote.size() < 200) longNote += "Запись мастера ";
    note.setNote(longNote.c_str());
    const size_t n = std::strlen(note.note);
    CHECK(n > 0 && n < sizeof(note.note), "пояснение обрезано: %u байт", unsigned(n));
    // Рез пришёлся на начало символа, а не на его середину: иначе в журнале
    // на месте последней буквы появился бы мусорный знак.
    CHECK((uint8_t(longNote[n]) & 0xC0) != 0x80, "обрезка по границе символа");
    CHECK(std::memcmp(note.note, longNote.data(), n) == 0, "обрезанное совпадает с началом");

    log.clear();
    CHECK(log.size() == 0, "очистка");
    CHECK(log.lastSeq() == 100, "номера после очистки не откатываются назад");
}

// ------------------------------------------- Версии формата проекта ---------
// Главное требование к формату: старый файл обязан открываться новой
// программой. Проверяем обе стороны — и что первая схема читается, и что
// файл от более новой программы честно отвергается, а не читается наполовину.
static void testProjectSchemaVersions() {
    std::printf("Формат проекта: версии схемы и миграция\n");

    // --- Схема 1: каналы назывались links, поля protocol не было вовсе.
    const std::string v1 =
        "{\n"
        "  \"format\": \"MBVSim project\",\n"
        "  \"version\": 1,\n"
        "  \"title\": \"Старый проект\",\n"
        "  \"links\": [\n"
        "    { \"id\": 5, \"name\": \"Старый канал\", \"kind\": 1, \"mode\": 2, \"role\": 0,\n"
        "      \"enabled\": true, \"net\": { \"host\": \"10.0.0.7\", \"port\": 1502 } }\n"
        "  ],\n"
        "  \"devices\": [\n"
        "    { \"id\": 3, \"name\": \"Старое устройство\", \"unitId\": 17, \"linkId\": 5,\n"
        "      \"blocks\": [ { \"table\": 3, \"start\": 10, \"count\": 4,\n"
        "                     \"data\": \"006F00DE014D01BC\" } ] }\n"
        "  ],\n"
        "  \"polls\": [\n"
        "    { \"id\": 2, \"name\": \"Старый опрос\", \"linkId\": 5, \"unitId\": 17,\n"
        "      \"fc\": 3, \"address\": 10, \"quantity\": 4, \"periodMs\": 250 }\n"
        "  ]\n"
        "}\n";
    const std::string oldPath = "схема1.mbv";
    CHECK(writeRawForTest(oldPath, v1), "образец первой схемы создан");

    Project p1;
    std::string err;
    CHECK(loadProjectFile(p1, oldPath, err), "первая схема открывается: %s", err.c_str());
    CHECK(p1.title == "Старый проект", "заголовок = %s", p1.title.c_str());
    CHECK(p1.links.size() == 1 && p1.links[0].id == 5, "канал прочитан из links");
    CHECK(!p1.links.empty() && p1.links[0].net.port == 1502, "параметры канала на месте");
    CHECK(p1.devices.size() == 1 && p1.devices[0]->unitId == 17, "устройство прочитано");
    CHECK(!p1.devices.empty() && p1.devices[0]->holding.get(11) == 222, "значения регистров на месте");
    CHECK(p1.polls.size() == 1 && p1.polls[0].periodMs == 250, "опрос прочитан");
    // Полей, которых в первой схеме не было, взяться неоткуда — должны быть
    // умолчания, дающие прежнее поведение.
    CHECK(!p1.polls.empty() && p1.polls[0].mode == XM_POLL, "режим по умолчанию — циклический");
    CHECK(!p1.polls.empty() && !p1.polls[0].traceChanges, "слежение за изменениями выключено");

    // --- Пересохранение переводит файл во вторую схему без потерь.
    const std::string newPath = "схема4.mbv";
    p1.polls[0].mode = XM_INTERROGATION;
    CHECK(saveProjectFile(p1, newPath, err), "сохранение во вторую схему: %s", err.c_str());

    Project p2;
    CHECK(loadProjectFile(p2, newPath, err), "вторая схема открывается: %s", err.c_str());
    CHECK(p2.title == p1.title, "заголовок пережил пересохранение");
    CHECK(p2.links.size() == 1 && p2.links[0].net.port == 1502, "канал пережил пересохранение");
    CHECK(p2.devices.size() == 1 && p2.devices[0]->holding.get(13) == 444, "значения пережили");
    CHECK(p2.polls.size() == 1 && p2.polls[0].mode == XM_INTERROGATION, "режим сохранился");

    // Во второй схеме канал лежит под channels и у него есть явный протокол.
    std::string saved;
    CHECK(readWholeFileForTest(newPath, saved), "сохранённый файл читается");
    CHECK(saved.find("\"version\": 7") != std::string::npos, "версия схемы записана");
    CHECK(saved.find("\"channels\"") != std::string::npos, "каналы лежат под channels");
    CHECK(saved.find("\"protocol\": \"modbus\"") != std::string::npos, "протокол записан явно");

    // --- Файл от более новой программы: отказ, а не половина настроек.
    std::string future = v1;
    const size_t vpos = future.find("\"version\": 1");
    if (vpos != std::string::npos) future.replace(vpos, 12, "\"version\": 99");
    const std::string futurePath = "схема99.mbv";
    CHECK(writeRawForTest(futurePath, future), "образец будущей схемы создан");
    Project p3;
    err.clear();
    CHECK(!loadProjectFile(p3, futurePath, err), "будущая схема отвергается");
    CHECK(err.find("новой версией") != std::string::npos, "причина отказа понятна: %s", err.c_str());
    CHECK(p3.links.empty(), "из отвергнутого файла ничего не прочитано");

    removeForTest(oldPath);
    removeForTest(newPath);
    removeForTest(futurePath);
}

// ------------------------------ Монитор: расшифровка кадров всех обрамлений --
// Где в кадре лежит PDU, зависит от обрамления. Для ASCII это особенно важно:
// там байтов вдвое больше, и если отдать расшифровщику пары как есть, он
// увидит коды символов и ответит «неизвестная функция» — так и было до этой
// проверки.
static void testTrafficDecode() {
    std::printf("Монитор: расшифровка RTU, ASCII и TCP\n");

    PduBuf req;
    CHECK(req::read(req, FC_READ_HOLDING, 0, 16), "запрос собран");

    struct Case { Mode mode; const char* name; };
    const Case cases[] = {
        {MODE_RTU,   "RTU"},
        {MODE_ASCII, "ASCII"},
        {MODE_TCP,   "TCP"},
    };

    for (const Case& c : cases) {
        uint8_t adu[kMaxAduAscii];
        const uint16_t n = buildAdu(c.mode, 1, 7, req.data, req.len, adu);
        CHECK(n > 0, "%s: кадр собран", c.name);

        TrafficEntry e;
        e.mode = c.mode;
        e.role = ROLE_MASTER;
        e.dir  = DIR_TX;
        e.len  = n > sizeof(e.data) ? uint16_t(sizeof(e.data)) : n;
        std::memcpy(e.data, adu, e.len);

        const std::string d = TrafficLog::decodeEntry(e);
        CHECK(d.find("Read Holding Registers") != std::string::npos,
              "%s: функция распознана, получилось «%s»", c.name, d.c_str());
        CHECK(d.find("16") != std::string::npos, "%s: количество в расшифровке", c.name);
    }

    // Ответ распознаётся как ответ, а не как запрос: направление и роль вместе
    // говорят, чей это кадр.
    SlaveDevice dev;
    dev.defineBlock(TBL_HOLDING, 0, 16);
    for (int i = 0; i < 16; ++i) dev.holding.set(uint16_t(i), uint16_t(500 + i));
    SlaveResult res = slaveProcess(dev, req.data, req.len, false);
    CHECK(res.respond && !res.exception, "устройство ответило");

    uint8_t adu[kMaxAduAscii];
    const uint16_t n = buildAdu(MODE_ASCII, 1, 0, res.pdu.data, res.pdu.len, adu);
    TrafficEntry e;
    e.mode = MODE_ASCII;
    e.role = ROLE_SLAVE;
    e.dir  = DIR_TX;                 // слейв передаёт — значит это ответ
    e.len  = uint16_t(n);
    std::memcpy(e.data, adu, e.len);
    const std::string d = TrafficLog::decodeEntry(e);
    CHECK(d.find("ответ") != std::string::npos, "ASCII-ответ распознан как ответ: «%s»", d.c_str());

    // Мусор не должен ни падать, ни выдумывать расшифровку.
    TrafficEntry junk;
    junk.mode = MODE_ASCII;
    junk.len  = 4;
    std::memcpy(junk.data, ":ZZ", 3);
    TrafficLog::decodeEntry(junk);
    TrafficEntry tiny;
    tiny.mode = MODE_RTU;
    tiny.len  = 1;
    CHECK(TrafficLog::decodeEntry(tiny).empty(), "слишком короткий кадр не расшифровывается");

    // Канал сообщений (Modbus Plus): обрамления нет, запись начинается сразу с
    // кода функции. Без признака TF_RAW_PDU расшифровщик отсчитал бы адресный
    // байт и разобрал бы кадр со сдвигом.
    PduBuf rq;
    CHECK(req::read(rq, FC_READ_HOLDING, 100, 2), "запрос для канала сообщений");
    TrafficEntry rawReq;
    rawReq.mode  = MODE_RTU;
    rawReq.role  = ROLE_MASTER;
    rawReq.dir   = DIR_TX;
    rawReq.flags = TF_RAW_PDU;
    rawReq.len   = rq.len;
    std::memcpy(rawReq.data, rq.data, rq.len);
    const std::string dRaw = TrafficLog::decodeEntry(rawReq);
    CHECK(dRaw.find("адрес 100") != std::string::npos && dRaw.find("количество 2") != std::string::npos,
          "голый PDU расшифрован как чтение с адреса 100: «%s»", dRaw.c_str());

    // Тот же PDU без признака разбирается со сдвигом — это и есть та ошибка, от
    // которой признак защищает.
    TrafficEntry shifted = rawReq;
    shifted.flags = 0;
    CHECK(TrafficLog::decodeEntry(shifted) != dRaw, "без признака расшифровка другая");

    // Ответ с исключением — всего два байта, и он тоже должен читаться.
    TrafficEntry rawExc;
    rawExc.mode    = MODE_RTU;
    rawExc.role    = ROLE_MASTER;
    rawExc.dir     = DIR_RX;
    rawExc.flags   = TF_RAW_PDU;
    rawExc.len     = 2;
    rawExc.data[0] = uint8_t(FC_READ_HOLDING | 0x80);
    rawExc.data[1] = 2;
    const std::string dExc = TrafficLog::decodeEntry(rawExc);
    CHECK(!dExc.empty(), "короткий ответ с исключением расшифрован: «%s»", dExc.c_str());
}

// ------------------------------------------------------------ Modbus Plus ---
// Живой адаптер здесь не нужен и не предполагается: проверяется то, что
// считается без сети, — разбор маршрута, имя пути и поведение программы на
// машине, где драйвера нет. Обмен по настоящей сети проверяется только на
// железе.
static void testMbPlusRoute() {
    std::printf("[Modbus Plus: маршрут и путь]\n");

    uint8_t r[5];
    std::string err;

    // Полная запись и сокращённая дают одно и то же: недостающие переходы — нули.
    CHECK(mbPlusRouteParse("8.3.0.0.0", r, err), "полный маршрут разобран: %s", err.c_str());
    CHECK(r[0] == 8 && r[1] == 3 && r[2] == 0 && r[3] == 0 && r[4] == 0, "переходы полного маршрута");
    CHECK(mbPlusRouteText(r) == "8.3.0.0.0", "маршрут обратно в строку: «%s»", mbPlusRouteText(r).c_str());

    CHECK(mbPlusRouteParse("8.3", r, err), "короткая запись разобрана: %s", err.c_str());
    CHECK(mbPlusRouteText(r) == "8.3.0.0.0", "короткая запись дополняется нулями: «%s»",
          mbPlusRouteText(r).c_str());

    CHECK(mbPlusRouteParse("12", r, err), "один переход разобран: %s", err.c_str());
    CHECK(mbPlusRouteText(r) == "12.0.0.0.0", "один переход: «%s»", mbPlusRouteText(r).c_str());

    CHECK(mbPlusRouteParse(" 5 . 6 ", r, err), "пробелы вокруг чисел допустимы: %s", err.c_str());
    CHECK(mbPlusRouteText(r) == "5.6.0.0.0", "маршрут с пробелами: «%s»", mbPlusRouteText(r).c_str());

    CHECK(mbPlusRouteParse("64.64.64.64.64", r, err), "пять переходов по 64 разобраны: %s", err.c_str());
    CHECK(mbPlusRouteText(r) == "64.64.64.64.64", "предельный маршрут: «%s»", mbPlusRouteText(r).c_str());

    // Всё, что сеть не примет, должно отвергаться здесь, а не превращаться в
    // мусор в кадре.
    struct Bad { const char* text; const char* why; };
    const Bad bad[] = {
        {"",              "пустая строка"},
        {"0",             "нулевой адрес узла"},
        {"0.3",           "ноль первым переходом"},
        {"8.0.3",         "переход после нулевого"},
        {"65",            "адрес больше 64"},
        {"256",           "адрес больше байта"},
        {"1.2.3.4.5.6",   "шесть переходов"},
        {"8,3",           "запятая вместо точки"},
        {"abc",           "не число"},
        {"8.x",           "не число во втором переходе"},
    };
    for (const Bad& b : bad) {
        uint8_t tmp[5] = {9, 9, 9, 9, 9};
        err.clear();
        const bool ok = mbPlusRouteParse(b.text, tmp, err);
        CHECK(!ok, "маршрут «%s» отвергнут (%s)", b.text, b.why);
        CHECK(!err.empty(), "для «%s» есть пояснение", b.text);
        CHECK(tmp[0] == 9, "при отказе маршрут не испорчен: «%s»", b.text);
    }

    // Имя пути. У мастера в нём маршрут до чужого узла, у слейва — номер
    // СВОЕГО пути 1…8. Это не симметрично, и в первой редакции канала было
    // сделано неверно: слейву подставлялся маршрут. Эталоны — примеры самой
    // Cyberlogic: TEST4 открывает «DM.<узел>.0.0.0.0», TESTSLAV — «DS.1.0.0.0.0»
    // с подписью «DATA SLAVE path #1».
    MbPlusConfig cfg;
    CHECK(mbPlusRouteParse("8.3", cfg.route, err), "маршрут для имени пути: %s", err.c_str());
    cfg.slavePath   = 1;
    cfg.programPath = false;
    CHECK(mbPlusPathName(cfg, ROLE_MASTER) == "DM.8.3.0.0.0", "путь данных, мастер: «%s»",
          mbPlusPathName(cfg, ROLE_MASTER).c_str());
    CHECK(mbPlusPathName(cfg, ROLE_SLAVE) == "DS.1.0.0.0.0",
          "путь данных, слейв — номер своего пути, а не маршрут: «%s»",
          mbPlusPathName(cfg, ROLE_SLAVE).c_str());
    cfg.programPath = true;
    CHECK(mbPlusPathName(cfg, ROLE_MASTER) == "PM.8.3.0.0.0", "путь программы, мастер: «%s»",
          mbPlusPathName(cfg, ROLE_MASTER).c_str());
    CHECK(mbPlusPathName(cfg, ROLE_SLAVE) == "PS.1.0.0.0.0", "путь программы, слейв: «%s»",
          mbPlusPathName(cfg, ROLE_SLAVE).c_str());

    // Маршрут на имя пути слейва не влияет вовсе: перепутать их нельзя.
    cfg.programPath = false;
    cfg.slavePath   = 8;
    CHECK(mbPlusPathName(cfg, ROLE_SLAVE) == "DS.8.0.0.0.0", "восьмой путь слейва: «%s»",
          mbPlusPathName(cfg, ROLE_SLAVE).c_str());
    CHECK(mbPlusRouteParse("23", cfg.route, err), "другой маршрут: %s", err.c_str());
    CHECK(mbPlusPathName(cfg, ROLE_SLAVE) == "DS.8.0.0.0.0",
          "смена маршрута не трогает путь слейва: «%s»", mbPlusPathName(cfg, ROLE_SLAVE).c_str());
    CHECK(mbPlusPathName(cfg, ROLE_MASTER) == "DM.23.0.0.0.0", "новый маршрут у мастера: «%s»",
          mbPlusPathName(cfg, ROLE_MASTER).c_str());

    // Путей у адаптера восемь — ни больше, ни меньше.
    CHECK(!mbPlusSlavePathValid(0), "нулевого пути слейва нет");
    CHECK(mbPlusSlavePathValid(1), "первый путь слейва есть");
    CHECK(mbPlusSlavePathValid(8), "восьмой путь слейва есть");
    CHECK(!mbPlusSlavePathValid(9), "девятого пути слейва нет");
    CHECK(!mbPlusSlavePathValid(-1), "отрицательного пути слейва нет");

    // Испорченный номер не должен превращаться в невнятное имя пути.
    cfg.slavePath = 0;
    CHECK(mbPlusPathName(cfg, ROLE_SLAVE) == "DS.1.0.0.0.0",
          "негодный номер заменяется первым путём: «%s»", mbPlusPathName(cfg, ROLE_SLAVE).c_str());

    // Примеры маршрутов из руководства драйвера MBX — проверяем, что все
    // разбираются и собираются обратно один в один.
    struct Ref { const char* in; const char* out; const char* why; };
    const Ref refs[] = {
        {"23",            "23.0.0.0.0",    "ПЛК на своём узле 23"},
        {"15.37",         "15.37.0.0.0",   "через мост 15 к узлу 37"},
        {"5.42.17.3.29",  "5.42.17.3.29",  "через четыре моста"},
        {"5.8",           "5.8.0.0.0",     "к адаптеру на узле 5, его путь слейва 8"},
        {"9.24.19",       "9.24.19.0.0",   "нули в конце можно не писать"},
    };
    for (const Ref& r : refs) {
        uint8_t t[5];
        CHECK(mbPlusRouteParse(r.in, t, err), "маршрут «%s» (%s): %s", r.in, r.why, err.c_str());
        CHECK(mbPlusRouteText(t) == r.out, "«%s» → «%s», ожидалось «%s»", r.in,
              mbPlusRouteText(t).c_str(), r.out);
    }
}

// Канал Modbus Plus сообщениями, а не потоком: сессия Modbus смотрит на caps и
// по ним решает, собирать кадры или нет. Если этот признак когда-нибудь
// перевернётся, слейв начнёт ждать обрамления RTU там, где его нет.
static void testMbPlusChannel() {
    std::printf("[Modbus Plus: канал]\n");

    MbPlusChannel ch;
    CHECK(!ch.caps().stream, "канал отдаёт сообщения, а не поток байт");
    CHECK(ch.caps().multidrop, "сеть многоабонентская");
    CHECK(ch.caps().halfDuplex, "сеть полудуплексная");
    CHECK(!ch.caps().idleDetect, "паузы на линии каналу не видно");
    CHECK(!ch.errorIsFatal(), "тайм-аут и отказ узла путь не рвут");
    CHECK(!ch.alive(), "до открытия канал не жив");

    MbPlusConfig cfg;
    std::string err;
    CHECK(mbPlusRouteParse("8", cfg.route, err), "маршрут для канала: %s", err.c_str());

    if (mbPlusAvailable()) {
        // На машине с драйвером занимать чужой путь в тестах нельзя: адаптер
        // может быть в работе. Проверяем только то, что подсказки об
        // отсутствии драйвера здесь нет.
        std::printf("  (драйвер Modbus Plus найден — открытие пути не проверяется)\n");
    } else {
        // Программа обязана запускаться там, где Modbus Plus нет, и внятно
        // говорить почему. Это основной случай: у большинства машин драйвера нет.
        const char* why = mbPlusUnavailableReason();
        CHECK(why && *why, "без драйвера есть причина отказа");
        err.clear();
        CHECK(!ch.openPath(cfg, ROLE_MASTER, err), "без драйвера путь не открывается");
        CHECK(err == why, "причина отказа та же, что и в подсказке: «%s»", err.c_str());
        CHECK(!ch.alive(), "после неудачи канал не жив");
    }

    // Закрытый канал не должен ни падать, ни делать вид, что работает.
    uint8_t buf[8] = {0};
    CHECK(ch.read(buf, int(sizeof(buf)), 10) == CH_ERROR, "чтение закрытого канала — ошибка");
    CHECK(ch.write(buf, 4) < 0, "запись в закрытый канал — ошибка");
    ch.close();
    CHECK(!ch.alive(), "повторное закрытие безопасно");
}

// Настройки Modbus Plus должны переживать сохранение проекта: маршрут хранится
// текстом, поэтому у него отдельный путь туда и обратно.
static void testMbPlusProjectFile() {
    std::printf("[Modbus Plus: проект]\n");

    Project p;
    p.links.clear();
    LinkConfig l;
    l.name = "Сеть MB+";
    l.kind = LINK_MBPLUS;
    l.role = ROLE_MASTER;
    std::string err;
    CHECK(mbPlusRouteParse("8.3", l.mbplus.route, err), "маршрут проекта: %s", err.c_str());
    l.mbplus.adapter     = 1;
    l.mbplus.programPath = true;
    l.mbplus.unitId      = 7;
    l.mbplus.slavePath   = 6;
    p.links.push_back(l);

    const std::string path = "тест_mbplus.mbv";
    CHECK(saveProjectFile(p, path, err), "проект с MB+ сохранён: %s", err.c_str());

    Project q;
    CHECK(loadProjectFile(q, path, err), "проект с MB+ загружен: %s", err.c_str());
    CHECK(q.links.size() == 1, "канал прочитан");
    if (q.links.size() == 1) {
        const LinkConfig& g = q.links[0];
        CHECK(g.kind == LINK_MBPLUS, "вид канала сохранился");
        CHECK(g.mbplus.adapter == 1, "номер адаптера сохранился");
        CHECK(g.mbplus.programPath, "тип пути сохранился");
        CHECK(g.mbplus.unitId == 7, "адрес устройства сохранился");
        CHECK(g.mbplus.slavePath == 6, "номер пути слейва сохранился: %u",
              unsigned(g.mbplus.slavePath));
        CHECK(mbPlusRouteText(g.mbplus.route) == "8.3.0.0.0", "маршрут сохранился: «%s»",
              mbPlusRouteText(g.mbplus.route).c_str());
    }
    removeForTest(path);

    // Файл от 1.5.0/1.5.1 поля «slavePath» не содержит — должен читаться, и
    // канал получать первый путь, а не мусор.
    const std::string oldPath = "тест_mbplus_старый.mbv";
    {
        const std::string js =
            "{\"format\":\"MBVSim project\",\"version\":2,"
            "\"title\":\"Старый MB+\",\"channels\":[{"
            "\"id\":1,\"name\":\"MB+\",\"kind\":4,\"role\":0,\"mode\":0,"
            "\"protocol\":\"modbus\","
            "\"mbplus\":{\"adapter\":0,\"route\":\"4.0.0.0.0\","
            "\"programPath\":false,\"unitId\":2}"
            "}],\"devices\":[],\"polls\":[]}";
        CHECK(writeRawForTest(oldPath, js), "образец файла без slavePath создан");
    }
    Project old;
    CHECK(loadProjectFile(old, oldPath, err), "файл без slavePath открывается: %s", err.c_str());
    if (old.links.size() == 1) {
        CHECK(old.links[0].mbplus.slavePath == 1, "путь слейва по умолчанию — первый: %u",
              unsigned(old.links[0].mbplus.slavePath));
        CHECK(mbPlusRouteText(old.links[0].mbplus.route) == "4.0.0.0.0",
              "маршрут из старого файла прочитан");
    }
    removeForTest(oldPath);

    // Файл от 1.7.x: виртуальных сетей было две, у общей был адаптер −2 и
    // поля segmentHost/segmentPort. Сеть теперь одна — такой файл должен
    // открыться как обычная виртуальная сеть, с тем же адресом.
    const std::string segPath = "тест_mbplus_сегмент.mbv";
    {
        const std::string js =
            "{\"format\":\"MBVSim project\",\"version\":2,"
            "\"title\":\"Сегмент 1.7\",\"channels\":[{"
            "\"id\":1,\"name\":\"MB+\",\"kind\":4,\"role\":1,\"mode\":0,"
            "\"protocol\":\"modbus\","
            "\"mbplus\":{\"adapter\":-2,\"route\":\"5.0.0.0.0\",\"slavePath\":2,"
            "\"virtualNode\":5,\"segmentHost\":\"192.168.0.7\",\"segmentPort\":5011,"
            "\"programPath\":false,\"unitId\":3}"
            "}],\"devices\":[],\"polls\":[]}";
        CHECK(writeRawForTest(segPath, js), "образец файла 1.7.x создан");
    }
    Project seg;
    CHECK(loadProjectFile(seg, segPath, err), "файл 1.7.x открывается: %s", err.c_str());
    if (seg.links.size() == 1) {
        const MbPlusConfig& m = seg.links[0].mbplus;
        CHECK(m.adapter == kMbPlusVirtualAdapter,
              "прежний «общий сегмент» стал обычной виртуальной сетью: %d", m.adapter);
        CHECK(m.netHost == "192.168.0.7" && m.netPort == 5011,
              "адрес сети прочитан из старых полей: %s:%u", m.netHost.c_str(),
              unsigned(m.netPort));
        CHECK(m.virtualNode == 5 && m.slavePath == 2, "узел и путь на месте");
    }
    removeForTest(segPath);
}


// ------------------------------------------- Листы и свойства регистров -----
static void testSheetsAndCells() {
    std::printf("Листы и свойства регистров\n");
    SlaveDevice d;
    CHECK(!d.anySheet(), "у нового устройства листов нет");
    for (int i = 0; i < TBL_COUNT; ++i)
        CHECK(!d.sheetExists(Table(i)), "лист %s не заведён", tableName(Table(i)));

    d.sheetCreate(TBL_HOLDING);
    CHECK(d.sheetExists(TBL_HOLDING) && d.anySheet(), "пустой лист заводится и виден");
    CHECK(d.definedCount(TBL_HOLDING) == 0, "в пустом листе нет регистров");

    // Разные типы в одном листе — то, ради чего всё и затевалось.
    CellMeta f;
    f.format = FMT_FLOAT;
    f.comment = "Температура";
    d.defineValue(TBL_HOLDING, 10, f);
    CellMeta u;
    u.comment = "Счётчик";
    d.defineValue(TBL_HOLDING, 12, u);
    CellMeta dbl;
    dbl.format = FMT_DOUBLE;
    dbl.order = BO_LITTLE;
    d.defineValue(TBL_HOLDING, 13, dbl);

    CHECK(d.cellFormat(TBL_HOLDING, 10) == FMT_FLOAT && d.cellSpan(TBL_HOLDING, 10) == 2,
          "float занимает два адреса");
    CHECK(d.cellFormat(TBL_HOLDING, 12) == FMT_UNSIGNED && d.cellSpan(TBL_HOLDING, 12) == 1,
          "соседний регистр остался целым без знака");
    CHECK(d.cellSpan(TBL_HOLDING, 13) == 4 && d.cellMeta(TBL_HOLDING, 13).order == BO_LITTLE,
          "double занимает четыре адреса со своим порядком байт");
    CHECK(d.definedCount(TBL_HOLDING) == 7, "объявлено адресов = %u", d.definedCount(TBL_HOLDING));
    CHECK(d.cellMeta(TBL_HOLDING, 10).comment == "Температура", "комментарий на месте");

    // Адрес внутри многорегистрового значения принадлежит ему, а не себе.
    CHECK(d.valueStart(TBL_HOLDING, 11) == 10, "адрес 11 — вторая половина float");
    CHECK(d.valueStart(TBL_HOLDING, 16) == 13, "адрес 16 — часть double");
    CHECK(d.valueStart(TBL_HOLDING, 20) < 0, "необъявленный адрес свободен");

    // Новое значение поверх чужого снимает его целиком, а не половину.
    CellMeta l;
    l.format = FMT_LONG;
    d.defineValue(TBL_HOLDING, 11, l);
    CHECK(d.valueStart(TBL_HOLDING, 10) < 0, "float снят целиком, обрубка не осталось");
    CHECK(d.valueStart(TBL_HOLDING, 12) == 11 && d.cellMeta(TBL_HOLDING, 12).comment.empty(),
          "накрытый счётчик снят: адрес 12 принадлежит long, своих свойств у него нет");
    CHECK(d.cellSpan(TBL_HOLDING, 11) == 2 && d.definedCount(TBL_HOLDING) == 6,
          "на месте float — long: адресов %u", d.definedCount(TBL_HOLDING));

    // Удаление значения освобождает все его адреса.
    d.removeValue(TBL_HOLDING, 13);
    CHECK(d.definedCount(TBL_HOLDING) == 2 && d.valueStart(TBL_HOLDING, 15) < 0,
          "double удалён вместе со всеми адресами");
    d.removeValue(TBL_HOLDING, 11);
    CHECK(d.definedCount(TBL_HOLDING) == 0 && d.sheetExists(TBL_HOLDING),
          "лист остался, регистров в нём нет");

    // Перенос значения: данные, тип и комментарий едут вместе с ним.
    CellMeta m;
    m.format = FMT_FLOAT;
    m.comment = "Давление";
    d.defineValue(TBL_HOLDING, 100, m);
    uint16_t raw[2] = {0, 0};
    valueToRegs(12.5, FMT_FLOAT, BO_BIG, raw);
    d.holding.set(100, raw[0]);
    d.holding.set(101, raw[1]);
    std::string why;
    CHECK(d.moveValue(TBL_HOLDING, 100, 200, why), "перенос: %s", why.c_str());
    CHECK(d.valueStart(TBL_HOLDING, 100) < 0 && d.cellSpan(TBL_HOLDING, 200) == 2,
          "на старом адресе пусто, на новом — значение");
    const uint16_t moved[2] = {d.holding.get(200), d.holding.get(201)};
    CHECK(std::fabs(regsToValue(moved, FMT_FLOAT, BO_BIG) - 12.5) < 1e-6, "значение переехало");
    CHECK(d.cellMeta(TBL_HOLDING, 200).comment == "Давление", "комментарий переехал");

    // Занятый адрес не отдаётся: чужое значение молча не теряется.
    CellMeta other;
    d.defineValue(TBL_HOLDING, 203, other);
    CHECK(!d.moveValue(TBL_HOLDING, 200, 202, why) && !why.empty(),
          "перенос на чужой адрес отклонён: %s", why.c_str());
    CHECK(d.cellSpan(TBL_HOLDING, 200) == 2 && d.valueStart(TBL_HOLDING, 203) == 203,
          "после отказа обе стороны целы");

    // Запись мастера в таблицу, которой не было, заводит лист сама.
    CHECK(!d.sheetExists(TBL_COIL), "листа катушек ещё нет");
    d.noteMasterWrite(TBL_COIL, 5, 1, FC_WRITE_SINGLE_COIL, 1000);
    CHECK(d.sheetExists(TBL_COIL) && d.coil.defined(5), "лист катушек заведён записью мастера");

    // Удаление листа уносит регистры, свойства и законы симуляции.
    SimEntry sim;
    sim.table = TBL_HOLDING;
    sim.address = 200;
    d.sims.push_back(sim);
    d.sheetRemove(TBL_HOLDING);
    CHECK(!d.sheetExists(TBL_HOLDING) && d.definedCount(TBL_HOLDING) == 0, "лист удалён");
    CHECK(d.cells.table(TBL_HOLDING).empty(), "свойства удалены вместе с листом");
    CHECK(d.sims.empty(), "законы симуляции этой таблицы удалены");
    CHECK(d.sheetExists(TBL_COIL), "соседний лист не пострадал");
}

// ------------------------------- Свойства регистров в файле проекта ---------
static void testCellsInProjectFile() {
    std::printf("Листы и свойства регистров в файле проекта\n");
    Project p;
    p.addDefaultLink();
    p.addDefaultDevice(p.links.back().id);
    SlaveDevice* d = p.devices.back().get();
    d->sheetCreate(TBL_INPUT);            // пустой лист: в файле он виден только списком
    CellMeta f;
    f.format = FMT_FLOAT;
    f.order = BO_LITTLE_SWAP;
    f.comment = "Температура подачи";
    d->defineValue(TBL_HOLDING, 10, f);
    CellMeta u;
    u.comment = "Счётчик часов";
    d->defineValue(TBL_HOLDING, 12, u);
    CellMeta bit;
    bit.comment = "Насос";
    d->defineValue(TBL_COIL, 3, bit);

    const std::string path = "тест_листов.mbv";
    std::string err;
    CHECK(saveProjectFile(p, path, err), "сохранение: %s", err.c_str());
    Project q;
    CHECK(loadProjectFile(q, path, err), "загрузка: %s", err.c_str());
    removeForTest(path);
    if (q.devices.empty()) return;
    SlaveDevice* e = q.devices[0].get();
    CHECK(e->sheetExists(TBL_INPUT) && e->definedCount(TBL_INPUT) == 0,
          "пустой лист пережил сохранение");
    CHECK(e->sheetExists(TBL_HOLDING) && e->sheetExists(TBL_COIL), "листы с регистрами на месте");
    CHECK(!e->sheetExists(TBL_DISCRETE), "лист, которого не было, не появился");
    CHECK(e->cellFormat(TBL_HOLDING, 10) == FMT_FLOAT &&
          e->cellMeta(TBL_HOLDING, 10).order == BO_LITTLE_SWAP &&
          e->cellMeta(TBL_HOLDING, 10).comment == "Температура подачи", "тип, порядок и комментарий");
    CHECK(e->cellFormat(TBL_HOLDING, 12) == FMT_UNSIGNED &&
          e->cellMeta(TBL_HOLDING, 12).comment == "Счётчик часов", "соседний регистр со своим типом");
    CHECK(e->cellMeta(TBL_COIL, 3).comment == "Насос", "комментарий у бита");

    // Файл прежней схемы: листами становятся таблицы, в которых есть регистры.
    const std::string old =
        "{\"format\":\"MBVSim project\",\"version\":4,"
        "\"channels\":[{\"id\":1,\"name\":\"К\",\"kind\":1,\"mode\":2,\"role\":0}],"
        "\"devices\":[{\"id\":1,\"name\":\"У\",\"unitId\":1,\"linkId\":1,"
        "\"blocks\":[{\"table\":3,\"start\":0,\"count\":2,\"data\":\"00010002\"}]}]}";
    const std::string oldPath = "тест_схема4.mbv";
    CHECK(writeRawForTest(oldPath, old), "образец прежней схемы создан");
    Project r;
    CHECK(loadProjectFile(r, oldPath, err), "прежняя схема читается: %s", err.c_str());
    removeForTest(oldPath);
    if (r.devices.empty()) return;
    SlaveDevice* o = r.devices[0].get();
    CHECK(o->sheetExists(TBL_HOLDING) && o->definedCount(TBL_HOLDING) == 2,
          "лист получился из объявленных адресов");
    CHECK(!o->sheetExists(TBL_COIL), "пустых листов прежняя схема не добавила");
    CHECK(o->cellFormat(TBL_HOLDING, 0) == FMT_UNSIGNED, "тип по умолчанию — слово без знака");
}


// ------------------------------------------------------- Разбор слова -------
static void testWordBits() {
    std::printf("Разложение слова на биты\n");
    CHECK(wordBit(0x0001, 0) && !wordBit(0x0001, 1), "младший бит");
    CHECK(wordBit(0x8000, 15) && !wordBit(0x7FFF, 15), "старший бит");
    CHECK(!wordBit(0xFFFF, 16) && !wordBit(0xFFFF, -1), "бит вне слова — ложь, а не мусор");

    CHECK(wordSetBit(0, 3, true) == 8, "установка бита 3");
    CHECK(wordSetBit(0xFFFF, 0, false) == 0xFFFE, "снятие бита 0");
    CHECK(wordSetBit(0x1234, 20, true) == 0x1234, "бит вне слова ничего не меняет");
    CHECK(wordToggleBit(wordToggleBit(0x0F0F, 5), 5) == 0x0F0F, "двойное переключение возвращает слово");

    bool bits[16];
    wordToBits(0xA5A5, bits);
    CHECK(bits[0] && !bits[1] && bits[2] && !bits[3] && !bits[4] && bits[5] && !bits[6] && bits[7],
          "младший байт A5 разложен");
    CHECK(wordFromBits(bits) == 0xA5A5, "сборка обратно");
    for (int i = 0; i < 16; ++i) bits[i] = true;
    CHECK(wordFromBits(bits) == 0xFFFF, "все шестнадцать");

    CHECK(wordBitsText(0x0124) == "0000 0001 0010 0100", "двоичная запись: %s",
          wordBitsText(0x0124).c_str());
    CHECK(wordBitsText(0) == "0000 0000 0000 0000", "ноль");
    CHECK(wordBitsList(0x0089) == "0, 3, 7", "список включённых: %s", wordBitsList(0x0089).c_str());
    CHECK(wordBitsList(0).empty(), "у нуля включённых нет");
    CHECK(wordBitWeight(0) == 1 && wordBitWeight(15) == 32768 && wordBitWeight(16) == 0, "вес бита");

    // Через модель: правка одного бита не задевает остальные и отмечается как
    // местная запись — так же, как правка значения в таблице.
    SlaveDevice d;
    CellMeta m;
    d.defineValue(TBL_HOLDING, 7, m);
    d.holding.set(7, 0x0102);
    d.holding.set(7, wordSetBit(d.holding.get(7), 4, true));
    CHECK(d.holding.get(7) == 0x0112, "бит 4 поднят, остальные целы: %04X", d.holding.get(7));
    d.holding.set(7, wordSetBit(d.holding.get(7), 8, false));
    CHECK(d.holding.get(7) == 0x0012, "бит 8 снят: %04X", d.holding.get(7));
    d.noteLocalWrite(TBL_HOLDING, 7, 1);
    const TagValue* tv = d.tags.find(TBL_HOLDING, 7);
    CHECK(tv && tv->quality.good(), "запись битов отмечена как местная");
}

static void testSplitRegisterRead() {
    std::printf("Чтение частями по пределу регистров\n");
    auto v = splitRegisterRead(0, 40, 15, 2);       // float
    CHECK(v.size() == 3 && v[0].qty == 14 && v[1].addr == 14 && v[2].addr == 28 && v[2].qty == 12,
          "float: 14 + 14 + 12, значение не разрезано");
    v = splitRegisterRead(100, 40, 15, 4);          // double
    CHECK(v.size() == 4 && v[0].qty == 12 && v[3].addr == 136 && v[3].qty == 4, "double: по 12");
    v = splitRegisterRead(1, 20, 15, 1);
    CHECK(v.size() == 2 && v[0].qty == 15 && v[1].addr == 16 && v[1].qty == 5, "uint16: 15 + 5");
    v = splitRegisterRead(0, 10, 15, 2);
    CHECK(v.size() == 1 && v[0].qty == 10, "короче предела — один запрос");
    v = splitRegisterRead(0, 125, 0, 1);
    CHECK(v.size() == 1 && v[0].qty == 125, "предел 0 — один запрос");
    CHECK(splitRegisterRead(0, 8, 3, 4).empty(), "значение длиннее предела — пусто");
    CHECK(splitRegisterRead(0, 0, 15, 1).empty(), "ноль регистров — пусто");
    v = splitRegisterRead(65530, 6, 4, 2);
    CHECK(v.size() == 2 && v[1].addr == 65534 && v[1].qty == 2, "у верхней границы адресов");
}

// Вид значений в окне опроса мастера: раскладка на строки, правка вида одного
// значения, чтение частями по границам значений и файл проекта.
static void testPollLayout() {
    std::printf("Окно опроса: вид отдельных значений\n");
    PollDef p;
    p.fc = FC_READ_HOLDING;
    p.address = 100;
    p.quantity = 10;

    auto rows = p.layout();
    CHECK(rows.size() == 10 && rows[0].addr == 100 && rows[9].addr == 109 && !rows[0].own,
          "без своего вида — слово на адрес");

    // Float по адресу 102 занимает 102–103; строки ниже остаются на местах.
    CHECK(p.setCell(102, FMT_FLOAT, BO_LITTLE_SWAP), "float по 102");
    rows = p.layout();
    CHECK(rows.size() == 9 && rows[2].addr == 102 && rows[2].span == 2 && rows[2].own &&
          rows[2].order == BO_LITTLE_SWAP && rows[3].addr == 104, "float занял два адреса");

    // Double поверх float: забирает 102–105, прежний float снят целиком.
    CHECK(p.setCell(102, FMT_DOUBLE, BO_BIG), "double по 102");
    rows = p.layout();
    CHECK(rows.size() == 7 && rows[2].span == 4 && rows[3].addr == 106, "double занял четыре адреса");

    // Обратно в слово: освободившиеся 103–105 становятся отдельными словами,
    // и 106 не сдвигается.
    CHECK(p.setCell(102, FMT_HEX, BO_BIG), "снова слово");
    rows = p.layout();
    CHECK(rows.size() == 10 && rows[2].format == FMT_HEX && rows[3].addr == 103 &&
          rows[3].format == FMT_UNSIGNED && rows[6].addr == 106, "остаток — отдельные слова");

    // Длинное значение, наступающее на половину соседнего float: сосед снят,
    // его вторая половина остаётся словом.
    CHECK(p.setCell(104, FMT_FLOAT, BO_BIG), "float по 104");
    CHECK(p.setCell(103, FMT_LONG, BO_BIG), "long по 103 поверх половины float");
    rows = p.layout();
    bool ok = false;
    for (size_t i = 0; i + 1 < rows.size(); ++i)
        if (rows[i].addr == 103 && rows[i].span == 2 && rows[i + 1].addr == 105 &&
            rows[i + 1].span == 1) ok = true;
    CHECK(ok, "половина чужого значения стала словом");

    CHECK(!p.setCell(109, FMT_FLOAT, BO_BIG), "значение не помещается в опрос");
    CHECK(!p.setCell(104, FMT_FLOAT, BO_BIG), "адрес внутри чужого значения — не начало строки");
    CHECK(!p.setCell(99, FMT_HEX, BO_BIG), "адрес вне опроса");

    // Формат самого опроса — для значений без своего вида; хвост, которому не
    // хватило места, показывается словом.
    PollDef f;
    f.fc = FC_READ_INPUT;
    f.address = 0;
    f.quantity = 5;
    f.format = FMT_FLOAT;
    rows = f.layout();
    CHECK(rows.size() == 3 && rows[0].span == 2 && rows[1].addr == 2 && rows[2].addr == 4 &&
          rows[2].span == 1 && rows[2].format == FMT_UNSIGNED, "float + float + хвост словом");

    // Чтение частями — по границам значений, какой бы вид у них ни был.
    PollDef c;
    c.fc = FC_READ_HOLDING;
    c.address = 0;
    c.quantity = 20;
    c.setCell(1, FMT_FLOAT, BO_BIG);       // 1–2
    c.setCell(13, FMT_DOUBLE, BO_BIG);     // 13–16
    auto parts = c.chunks(15);
    CHECK(parts.size() == 2 && parts[0].addr == 0 && parts[0].qty == 13 && parts[1].addr == 13 &&
          parts[1].qty == 7, "double не разрезан между запросами: 13 + 7");
    CHECK(c.chunks(0).size() == 1 && c.chunks(125).size() == 1, "без предела — один запрос");
    CHECK(c.chunks(3).empty(), "значение длиннее предела — читать нечем");
    uint32_t total = 0;
    for (const RegChunk& ch : c.chunks(4)) total += ch.qty;
    CHECK(total == 20, "части покрывают опрос целиком");

    // Битовый опрос вида не имеет.
    PollDef b;
    b.fc = FC_READ_COILS;
    b.quantity = 4;
    CHECK(b.layout().size() == 4 && !b.setCell(0, FMT_HEX, BO_BIG), "у битов вида нет");

    // Сужение опроса убирает вид значений, оказавшихся снаружи.
    p.quantity = 4;
    p.pruneCells();
    for (const auto& kv : p.cells) CHECK(kv.first >= 100 && kv.first < 104, "вид вне опроса снят");

    // Файл проекта.
    Project pr;
    PollDef s1;
    s1.id = 1;
    s1.linkId = 1;
    s1.fc = FC_READ_HOLDING;
    s1.address = 10;
    s1.quantity = 8;
    s1.format = FMT_SIGNED;
    s1.setCell(12, FMT_FLOAT, BO_LITTLE_SWAP);
    s1.setCell(16, FMT_BINARY, BO_BIG);
    pr.polls.push_back(s1);
    pr.pollStates.push_back(std::make_shared<PollState>());
    const std::string path = "тест_вид_опроса.mbv";
    std::string err;
    CHECK(saveProjectFile(pr, path, err), "сохранение: %s", err.c_str());
    Project q;
    CHECK(loadProjectFile(q, path, err), "загрузка: %s", err.c_str());
    removeForTest(path);
    if (q.polls.size() == 1) {
        const auto r2 = q.polls[0].layout();
        CHECK(q.polls[0].format == FMT_SIGNED && r2.size() == 7 && r2[2].addr == 12 &&
              r2[2].format == FMT_FLOAT && r2[2].order == BO_LITTLE_SWAP && r2[5].addr == 16 &&
              r2[5].format == FMT_BINARY, "вид значений опроса пережил сохранение");
    } else {
        CHECK(false, "опрос не прочитан");
    }
}

// Определение записи: вид отдельных значений — по тем же правилам, что у
// опроса, но привязан к номеру регистра от начала записи.
static void testWriteLayout() {
    std::printf("Определение записи: вид отдельных значений\n");
    WriteDef w;
    w.fc = FC_WRITE_MULTI_REGS;
    w.address = 200;
    w.quantity = 6;
    w.normalize();
    for (size_t i = 0; i < w.regs.size(); ++i) w.regs[i] = uint16_t(0x1100 + i);

    auto rows = w.layout();
    CHECK(rows.size() == 6 && rows[0].addr == 200 && rows[5].addr == 205 && !rows[0].own,
          "без своего вида — слово на адрес");

    CHECK(w.setCell(201, FMT_FLOAT, BO_LITTLE_SWAP), "float по 201");
    rows = w.layout();
    CHECK(rows.size() == 5 && rows[1].addr == 201 && rows[1].span == 2 && rows[1].own &&
          rows[1].order == BO_LITTLE_SWAP && rows[2].addr == 203, "float занял два адреса");
    CHECK(!w.setCell(202, FMT_HEX, BO_BIG), "середина значения — не начало строки");
    CHECK(!w.setCell(205, FMT_FLOAT, BO_BIG), "float не помещается в конец записи");
    CHECK(!w.setCell(199, FMT_HEX, BO_BIG), "адрес ниже начала записи");
    CHECK(w.regs.size() == 6 && w.regs[1] == 0x1101 && w.regs[2] == 0x1102,
          "смена вида не трогает сами слова");

    // Обратно в слово: 202 остаётся отдельной строкой, ниже ничего не сдвинулось.
    CHECK(w.setCell(201, FMT_HEX, BO_BIG), "hex по 201");
    rows = w.layout();
    CHECK(rows.size() == 6 && rows[1].format == FMT_HEX && rows[2].addr == 202 &&
          rows[2].format == FMT_UNSIGNED && rows[3].addr == 203, "после сужения строки на местах");

    // Перенос начала записи: вид и пояснение едут вместе со значением.
    w.setCell(203, FMT_FLOAT, BO_BIG);
    w.setComment(203, "уставка");
    w.address = 1000;
    rows = w.layout();
    CHECK(rows.size() == 5 && rows[3].addr == 1003 && rows[3].format == FMT_FLOAT &&
          rows[1].addr == 1001 && rows[1].format == FMT_HEX, "вид переехал вместе с началом");
    CHECK(w.comment(1003) == "уставка" && w.comment(203).empty(), "пояснение переехало");

    // Вид записи по умолчанию достаётся только значениям без своего вида.
    w.format = FMT_SIGNED;
    rows = w.layout();
    CHECK(rows[0].format == FMT_SIGNED && rows[1].format == FMT_HEX && rows[3].format == FMT_FLOAT,
          "вид записи — для значений без своего");

    // Хвост короче значения показывается словом.
    w.cells.clear();
    w.format = FMT_FLOAT;
    w.quantity = 3;
    w.normalize();
    rows = w.layout();
    CHECK(rows.size() == 2 && rows[0].span == 2 && rows[1].span == 1 &&
          rows[1].format == FMT_UNSIGNED, "хвост записи — словом");

    // Сужение записи и смена функции убирают лишний вид.
    w.format = FMT_UNSIGNED;
    w.quantity = 6;
    w.normalize();
    w.setCell(1004, FMT_FLOAT, BO_BIG);
    w.quantity = 4;
    w.normalize();
    CHECK(w.cells.empty(), "вид вне записи снят");
    w.setCell(1000, FMT_FLOAT, BO_BIG);
    w.fc = FC_WRITE_SINGLE_REG;
    w.normalize();
    rows = w.layout();
    CHECK(rows.size() == 1 && rows[0].span == 1 && rows[0].format == FMT_UNSIGNED,
          "FC06: одно слово, float в него не помещается");
    w.fc = FC_WRITE_MULTI_COILS;
    w.quantity = 4;
    w.normalize();
    CHECK(w.cells.empty() && !w.setCell(1000, FMT_HEX, BO_BIG) && w.layout().size() == 4,
          "у катушек вида нет");
    w.fc = FC_MASK_WRITE_REG;
    w.normalize();
    CHECK(w.layout().empty(), "у маскированной записи значений нет");

    // Файл проекта.
    Project pr;
    WriteDef s1;
    s1.id = 1;
    s1.linkId = 1;
    s1.fc = FC_RW_MULTI_REGS;
    s1.address = 40;
    s1.quantity = 8;
    s1.format = FMT_SIGNED;
    s1.normalize();
    s1.setCell(42, FMT_FLOAT, BO_LITTLE_SWAP);
    s1.setCell(46, FMT_BINARY, BO_BIG);
    s1.setComment(42, "давление");
    s1.regs[2] = 0x4048;
    s1.regs[3] = 0xF5C3;
    pr.writes.push_back(s1);
    pr.writeStates.push_back(std::make_shared<WriteState>());
    const std::string path = "тест_вид_записи.mbv";
    std::string err;
    CHECK(saveProjectFile(pr, path, err), "сохранение: %s", err.c_str());
    Project q;
    CHECK(loadProjectFile(q, path, err), "загрузка: %s", err.c_str());
    removeForTest(path);
    if (q.writes.size() == 1) {
        const WriteDef& r = q.writes[0];
        const auto r2 = r.layout();
        CHECK(r.format == FMT_SIGNED && r2.size() == 7 && r2[2].addr == 42 &&
              r2[2].format == FMT_FLOAT && r2[2].order == BO_LITTLE_SWAP && r2[5].addr == 46 &&
              r2[5].format == FMT_BINARY, "вид значений записи пережил сохранение");
        CHECK(r.comment(42) == "давление" && r.regs.size() == 8 && r.regs[2] == 0x4048 &&
              r.regs[3] == 0xF5C3, "пояснение и значения записи пережили сохранение");
    } else {
        CHECK(false, "определение записи не прочитано");
    }
}

int main() {
    std::printf("=== Тесты ядра MBVSim ===\n");
    testCrc();
    testFormats();
    testDataModel();
    testSheetsAndCells();
    testWordBits();
    testSplitRegisterRead();
    testPollLayout();
    testWriteLayout();
    testCellsInProjectFile();
    testSlaveReadWrite();
    testSlaveDiagnostics();
    testSlaveErrors();
    testFramerRtu();
    testFramerAscii();
    testFramerTcp();
    testEndToEnd();
    testSimulation();
    testSimulationLaws();
    testProjectFile();
    testModbusToolImport();
    testMasterWriteMarks();
    testWriteDefs();
    testTrafficNotes();
    testTrafficSince();
    testTagValue();
    testTagStore();
    testDeviceStamps();
    testEventLog();
    testProjectSchemaVersions();
    testTrafficDecode();
    testMbPlusRoute();
    testMbPlusChannel();
    testMbPlusProjectFile();
    std::printf("=== %d проверок, ошибок: %d ===\n", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
