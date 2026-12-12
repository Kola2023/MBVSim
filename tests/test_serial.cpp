// Проверка работы класса SerialPort на паре связанных портов.
// Запуск:  test_serial.exe COM1 COM2 [скорость]
// Порт A пишет кадр, порт B его принимает и отвечает — как slave и master.
#include "../src/core/crc.h"
#include "../src/core/framer.h"
#include "../src/core/pdu.h"
#include "../src/core/traffic.h"
#include "../src/io/serialport.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>

using namespace mb;

static int g_fail = 0, g_total = 0;
#define CHECK(c, ...) do { ++g_total; if (!(c)) { ++g_fail; \
    std::printf("  FAIL %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

static std::string hex(const uint8_t* p, size_t n) {
    std::string s; char b[4];
    for (size_t i = 0; i < n; ++i) { std::snprintf(b, 4, "%02X", p[i]); s += b; if (i + 1 < n) s += ' '; }
    return s;
}

int main(int argc, char** argv) {
    const std::string portA = (argc > 1) ? argv[1] : "COM1";
    const std::string portB = (argc > 2) ? argv[2] : "COM2";
    const uint32_t baud = (argc > 3) ? uint32_t(std::atoi(argv[3])) : 19200;

    std::printf("=== Проверка COM: %s <-> %s, %u бод ===\n", portA.c_str(), portB.c_str(), baud);

    SerialConfig ca, cb;
    ca.port = portA; ca.baud = baud; ca.parity = PAR_NONE; ca.dataBits = 8; ca.stopBits = STOP_1;
    cb = ca; cb.port = portB;

    SerialPort a, b;
    std::string err;
    if (!a.open(ca, err)) { std::printf("Не удалось открыть %s: %s\n", portA.c_str(), err.c_str()); return 2; }
    if (!b.open(cb, err)) { std::printf("Не удалось открыть %s: %s\n", portB.c_str(), err.c_str()); return 2; }
    std::printf("Оба порта открыты.\n");

    // --- 1. Простая передача байтов A -> B
    const uint8_t probe[] = {0x11, 0x03, 0x00, 0x6B, 0x00, 0x03, 0x76, 0x87};
    std::atomic<int> got{0};
    uint8_t rx[64] = {0};

    std::thread reader([&] {
        int total = 0;
        const uint64_t end = nowMillis() + 3000;
        while (nowMillis() < end && total < int(sizeof(probe))) {
            bool gap = false;
            const int n = b.read(rx + total, int(sizeof(rx)) - total, 200, &gap);
            if (n > 0) total += n;
            else if (n == -1) { std::printf("  ошибка чтения: %s\n", b.lastError().c_str()); break; }
        }
        got.store(total);
    });
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const int sent = a.write(probe, int(sizeof(probe)));
    CHECK(sent == int(sizeof(probe)), "передано %d из %u", sent, unsigned(sizeof(probe)));
    reader.join();
    CHECK(got.load() == int(sizeof(probe)), "принято %d байт: %s", got.load(), hex(rx, size_t(got.load() > 0 ? got.load() : 0)).c_str());
    if (got.load() == int(sizeof(probe)))
        CHECK(std::memcmp(rx, probe, sizeof(probe)) == 0, "содержимое совпало");

    // --- 2. Полный обмен: B работает как slave, A как master
    SlaveDevice dev;
    dev.unitId = 17;
    for (int i = 0; i < 10; ++i) dev.holding.set(uint16_t(i), uint16_t(1000 + i));
    dev.defineBlock(TBL_HOLDING, 0, 10);

    std::atomic<bool> stop{false};
    std::thread slave([&] {
        FrameAssembler fa;
        fa.configure(MODE_RTU, ROLE_SLAVE);
        uint8_t buf[512], adu[300];
        while (!stop.load()) {
            bool gap = false;
            const int n = b.read(buf, int(sizeof(buf)), 100, &gap);
            if (n > 0) { fa.push(buf, size_t(n)); if (gap) fa.onGap(); }
            else fa.onGap();
            Frame f;
            while (fa.next(f)) {
                if (!f.crcOk || f.unit != dev.unitId) continue;
                SlaveResult r = slaveProcess(dev, f.pdu, f.pduLen, false);
                if (!r.respond) continue;
                const uint16_t len = buildAdu(MODE_RTU, f.unit, 0, r.pdu.data, r.pdu.len, adu);
                b.write(adu, len);
            }
        }
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(200));

    for (int attempt = 0; attempt < 3; ++attempt) {
        PduBuf q;
        req::read(q, FC_READ_HOLDING, 0, 10);
        uint8_t adu[300];
        const uint16_t len = buildAdu(MODE_RTU, 17, 0, q.data, q.len, adu);
        a.purge();
        a.write(adu, len);

        FrameAssembler fm;
        fm.configure(MODE_RTU, ROLE_MASTER);
        uint8_t buf[512];
        Frame f;
        bool ok = false;
        const uint64_t end = nowMillis() + 1500;
        while (nowMillis() < end && !ok) {
            bool gap = false;
            const int n = a.read(buf, int(sizeof(buf)), 100, &gap);
            if (n > 0) { fm.push(buf, size_t(n)); if (gap) fm.onGap(); }
            else fm.onGap();
            while (fm.next(f)) {
                if (!f.crcOk) { std::printf("  CRC не сошлась: %s\n", hex(f.raw, f.rawLen).c_str()); continue; }
                RespInfo ri = parseResponse(f.pdu, f.pduLen, q.data, q.len);
                if (ri.ok && ri.count == 10) {
                    CHECK(rd16(ri.data) == 1000, "первый регистр = %u", rd16(ri.data));
                    CHECK(rd16(ri.data + 18) == 1009, "последний регистр = %u", rd16(ri.data + 18));
                    ok = true;
                }
            }
        }
        CHECK(ok, "обмен FC03 завершён (попытка %d)", attempt + 1);
        if (ok) break;
    }

    stop.store(true);
    b.cancel();
    slave.join();
    a.close();
    b.close();

    std::printf("=== %d проверок, ошибок: %d ===\n", g_total, g_fail);
    return g_fail ? 1 : 0;
}
