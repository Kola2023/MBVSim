// Интеграционный прогон движков: slave-сервер и master-клиент поднимаются в
// одном процессе и общаются через локальную петлю TCP. Проверяются опрос,
// ручная запись, исключения и инжектор отказов.
#include "../src/core/engine.h"
#include "../src/core/pdu.h"
#include "../src/io/mbplus.h"
#include "../src/proto/iec/apci.h"
#include "../src/io/socket.h"
#include "../src/core/iecpoint.h"
#include "../src/proto/iec/asdu.h"
#include "../src/io/mbplus_virtual.h"
#include "../src/io/mbplus_scan.h"
#include "../src/config/project_io.h"
#include "../src/proto/iec/ft12.h"
#include "../src/proto/mbus/mbuscodec.h"
#include "../src/proto/bacnet/baccodec.h"
#include "../src/core/eippoint.h"
#include "../src/proto/eip/eipcodec.h"

#include <cmath>
#include <chrono>
#include <cstdio>
#include <thread>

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

static void waitMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

// Дождаться условия не дольше timeoutMs.
template <class F>
static bool waitFor(F f, int timeoutMs) {
    const uint64_t end = nowMillis() + uint64_t(timeoutMs);
    while (nowMillis() < end) {
        if (f()) return true;
        waitMs(10);
    }
    return f();
}

struct Rig {
    Project proj;
    Engine  engine{proj};
    int     slaveLink = 0, masterLink = 0;
    SlaveDevice* dev = nullptr;

    explicit Rig(Mode mode, uint16_t port) {
        Project::Edit edit(proj);   // структурные правки — под блокировкой
        // --- канал slave: TCP-сервер
        proj.addDefaultLink();
        LinkConfig& sl = proj.links.back();
        slaveLink = sl.id;
        sl.name = "Слейв";
        sl.kind = LINK_TCP_SERVER;
        sl.mode = mode;
        sl.role = ROLE_SLAVE;
        sl.net.host = "127.0.0.1";
        sl.net.port = port;

        // --- эмулируемое устройство
        proj.addDefaultDevice(slaveLink);
        dev = proj.devices.back().get();
        dev->unitId = 30;
        dev->name = "DSE1";
        for (int i = 0; i < 128; ++i) dev->holding.set(uint16_t(i), uint16_t(1000 + i));
        dev->defineBlock(TBL_HOLDING, 0, 128);
        for (int i = 0; i < 32; ++i) dev->coil.set(uint16_t(i), (i % 2) == 0);
        dev->defineBlock(TBL_COIL, 0, 32);
        for (int i = 0; i < 16; ++i) dev->input.set(uint16_t(i), uint16_t(500 + i));
        dev->defineBlock(TBL_INPUT, 0, 16);

        // --- канал master: TCP-клиент
        proj.addDefaultLink();
        LinkConfig& ml = proj.links.back();
        masterLink = ml.id;
        ml.name = "Мастер";
        ml.kind = LINK_TCP_CLIENT;
        ml.mode = mode;
        ml.role = ROLE_MASTER;
        ml.net.host = "127.0.0.1";
        ml.net.port = port;
        ml.responseTimeoutMs = 600;
        ml.reconnectMs = 200;
    }

    int addPoll(uint8_t fc, uint16_t addr, uint16_t qty, uint32_t periodMs = 40) {
        Project::Edit edit(proj);
        proj.addDefaultPoll(masterLink);
        PollDef& p = proj.polls.back();
        p.unitId = 30;
        p.fc = fc;
        p.address = addr;
        p.quantity = qty;
        p.periodMs = periodMs;
        return p.id;
    }

    PollState& state(int pollId) { return *proj.pollStates[size_t(proj.pollIndexById(pollId))]; }

    int addWrite(uint8_t fc, uint16_t addr, uint16_t qty, bool periodic, uint32_t periodMs = 60) {
        Project::Edit edit(proj);
        proj.addDefaultWrite(masterLink);
        WriteDef& w = proj.writes.back();
        w.unitId = 30;
        w.fc = fc;
        w.address = addr;
        w.quantity = qty;
        w.periodic = periodic;
        w.periodMs = periodMs;
        w.normalize();
        return w.id;
    }

    WriteDef& writeDef(int id) { return proj.writes[size_t(proj.writeIndexById(id))]; }
    WriteState& writeState(int id) { return *proj.writeStates[size_t(proj.writeIndexById(id))]; }

    bool startBoth() {
        std::string err;
        if (!engine.startLink(slaveLink, err)) { std::printf("  slave: %s\n", err.c_str()); return false; }
        waitMs(50);
        if (!engine.startLink(masterLink, err)) { std::printf("  master: %s\n", err.c_str()); return false; }
        return true;
    }
};

// ---------------------------------------------------------------------------
static void testTcpPolling() {
    std::printf("Движок: опрос по Modbus TCP\n");
    Rig r(MODE_TCP, 15021);
    const int pHold = r.addPoll(FC_READ_HOLDING, 0, 20);
    const int pCoil = r.addPoll(FC_READ_COILS, 0, 16);
    const int pInp  = r.addPoll(FC_READ_INPUT, 0, 16);
    CHECK(r.startBoth(), "каналы запустились");

    const bool ok = waitFor([&] {
        std::lock_guard g(r.state(pHold).mtx);
        return r.state(pHold).valid && r.state(pHold).regs.size() == 20;
    }, 4000);
    CHECK(ok, "опрос holding получил данные");

    if (ok) {
        std::lock_guard g(r.state(pHold).mtx);
        CHECK(r.state(pHold).regs[0] == 1000, "reg[0] = %u", r.state(pHold).regs[0]);
        CHECK(r.state(pHold).regs[19] == 1019, "reg[19] = %u", r.state(pHold).regs[19]);
        CHECK(r.state(pHold).lastUs > 0 && r.state(pHold).lastUs < 500000,
              "время отклика %u мкс", r.state(pHold).lastUs);
    }

    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pCoil).mtx);
        return r.state(pCoil).valid && r.state(pCoil).bits.size() == 16;
    }, 3000), "опрос coils получил данные");
    {
        std::lock_guard g(r.state(pCoil).mtx);
        if (r.state(pCoil).bits.size() == 16) {
            CHECK(r.state(pCoil).bits[0] == 1 && r.state(pCoil).bits[1] == 0, "биты чередуются");
        }
    }

    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pInp).mtx);
        return r.state(pInp).valid && !r.state(pInp).regs.empty() && r.state(pInp).regs[0] == 500;
    }, 3000), "опрос input registers");

    // Статистика канала
    LinkStats& ms = r.proj.statsFor(r.masterLink);
    waitFor([&] { return ms.tx.load() > 12; }, 2000);
    CHECK(ms.tx.load() > 6 && ms.rx.load() > 6, "счётчики master: tx=%llu rx=%llu",
          (unsigned long long)ms.tx.load(), (unsigned long long)ms.rx.load());
    CHECK(ms.errTimeout.load() == 0, "нет тайм-аутов: %llu", (unsigned long long)ms.errTimeout.load());
    CHECK(r.proj.statsFor(r.slaveLink).clients.load() == 1, "одно соединение на слейве");

    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
static void testRtuOverTcp() {
    std::printf("Движок: RTU поверх TCP (CRC в кадре)\n");
    Rig r(MODE_RTU, 15022);
    const int p = r.addPoll(FC_READ_HOLDING, 100, 5);
    CHECK(r.startBoth(), "каналы запустились");

    const bool ok = waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        return r.state(p).valid && r.state(p).regs.size() == 5;
    }, 4000);
    CHECK(ok, "RTU over TCP: данные получены");
    if (ok) {
        std::lock_guard g(r.state(p).mtx);
        CHECK(r.state(p).regs[0] == 1100, "reg[100] = %u", r.state(p).regs[0]);
    }
    r.engine.stopAll();
}

static void testAsciiOverTcp() {
    std::printf("Движок: ASCII поверх TCP\n");
    Rig r(MODE_ASCII, 15023);
    const int p = r.addPoll(FC_READ_HOLDING, 10, 4);
    CHECK(r.startBoth(), "каналы запустились");
    const bool ok = waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        return r.state(p).valid && r.state(p).regs.size() == 4;
    }, 4000);
    CHECK(ok, "ASCII: данные получены");
    if (ok) {
        std::lock_guard g(r.state(p).mtx);
        CHECK(r.state(p).regs[0] == 1010, "reg[10] = %u", r.state(p).regs[0]);
    }
    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
static void testWrites() {
    std::printf("Движок: ручная запись\n");
    Rig r(MODE_TCP, 15024);
    r.addPoll(FC_READ_HOLDING, 0, 10);
    CHECK(r.startBoth(), "каналы запустились");
    CHECK(waitFor([&] { return r.proj.statsFor(r.masterLink).rx.load() > 0; }, 3000), "обмен пошёл");

    // FC06
    auto w = std::make_shared<WriteRequest>();
    w->linkId = r.masterLink;
    w->unitId = 30;
    w->fc = FC_WRITE_SINGLE_REG;
    w->address = 5;
    w->regs = {0xBEEF};
    CHECK(r.engine.queueWrite(r.masterLink, w), "запись поставлена в очередь");
    CHECK(waitFor([&] { return w->state.load() != 0; }, 3000), "запись завершилась");
    CHECK(w->state.load() == 1, "FC06 успех (%s)", w->error.c_str());
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.get(5) == 0xBEEF, "значение записано: %04X", r.dev->holding.get(5));
    }

    // FC16
    auto w2 = std::make_shared<WriteRequest>();
    w2->linkId = r.masterLink;
    w2->unitId = 30;
    w2->fc = FC_WRITE_MULTI_REGS;
    w2->address = 50;
    w2->quantity = 4;
    w2->regs = {11, 22, 33, 44};
    r.engine.queueWrite(r.masterLink, w2);
    CHECK(waitFor([&] { return w2->state.load() != 0; }, 3000), "FC16 завершилась");
    CHECK(w2->state.load() == 1, "FC16 успех (%s)", w2->error.c_str());
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.get(50) == 11 && r.dev->holding.get(53) == 44, "FC16 значения");
    }

    // FC15
    auto w3 = std::make_shared<WriteRequest>();
    w3->linkId = r.masterLink;
    w3->unitId = 30;
    w3->fc = FC_WRITE_MULTI_COILS;
    w3->address = 100;
    w3->quantity = 10;
    w3->bits = {1, 1, 0, 1, 0, 0, 1, 1, 1, 0};
    r.engine.queueWrite(r.masterLink, w3);
    CHECK(waitFor([&] { return w3->state.load() != 0; }, 3000), "FC15 завершилась");
    CHECK(w3->state.load() == 1, "FC15 успех (%s)", w3->error.c_str());
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->coil.get(100) && r.dev->coil.get(101) && !r.dev->coil.get(102) &&
              r.dev->coil.get(108) && !r.dev->coil.get(109), "FC15 биты");
    }

    // FC22 Mask Write
    { std::lock_guard g(r.dev->mtx); r.dev->holding.set(60, 0x0012); }
    auto w4 = std::make_shared<WriteRequest>();
    w4->linkId = r.masterLink;
    w4->unitId = 30;
    w4->fc = FC_MASK_WRITE_REG;
    w4->address = 60;
    w4->andMask = 0x00F2;
    w4->orMask = 0x0025;
    r.engine.queueWrite(r.masterLink, w4);
    CHECK(waitFor([&] { return w4->state.load() != 0; }, 3000), "FC22 завершилась");
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.get(60) == 0x0017, "FC22 = %04X", r.dev->holding.get(60));
    }

    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
static void testExceptionsAndFaults() {
    std::printf("Движок: исключения и инжектор отказов\n");
    Rig r(MODE_TCP, 15025);

    // Опрос несуществующего Unit ID — слейв молчит, мастер ловит тайм-аут.
    const int pGhost = r.addPoll(FC_READ_HOLDING, 0, 4);
    { Project::Edit e(r.proj); r.proj.polls.back().unitId = 99; }

    // Опрос за пределами объявленных адресов при строгой адресации.
    const int pBad = r.addPoll(FC_READ_HOLDING, 60000, 4);

    CHECK(r.startBoth(), "каналы запустились");

    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pGhost).mtx);
        return r.state(pGhost).timeouts > 0;
    }, 4000), "чужой Unit ID даёт тайм-аут");
    CHECK(r.proj.statsFor(r.slaveLink).ignored.load() > 0, "слейв посчитал чужие кадры");

    // Включаем строгую адресацию — незаявленный блок должен дать исключение 02.
    { std::lock_guard g(r.dev->mtx); r.dev->strictAddress = true; }
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pBad).mtx);
        return r.state(pBad).lastExc == EX_ILLEGAL_DATA_ADDRESS;
    }, 4000), "исключение 02 при строгой адресации");
    { std::lock_guard g(r.dev->mtx); r.dev->strictAddress = false; }

    // Принудительное исключение 06 Server Busy.
    const int pOk = r.addPoll(FC_READ_HOLDING, 0, 4);
    r.engine.stopLink(r.masterLink);
    std::string err;
    r.engine.startLink(r.masterLink, err);

    {
        std::lock_guard g(r.dev->mtx);
        r.dev->fault.enabled = true;
        r.dev->fault.forcedException = EX_SERVER_BUSY;
    }
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pOk).mtx);
        return r.state(pOk).lastExc == EX_SERVER_BUSY;
    }, 4000), "принудительное исключение 06 доходит до мастера");

    // Полная потеря ответов -> тайм-ауты.
    {
        std::lock_guard g(r.dev->mtx);
        r.dev->fault.forcedException = 0;
        r.dev->fault.dropPercent = 100;
    }
    const uint64_t t0 = r.state(pOk).timeouts;
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pOk).mtx);
        return r.state(pOk).timeouts > t0 + 1;
    }, 5000), "потеря ответов даёт тайм-ауты");

    // Возврат к норме
    {
        std::lock_guard g(r.dev->mtx);
        r.dev->fault.enabled = false;
        r.dev->fault.dropPercent = 0;
    }
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pOk).mtx);
        return r.state(pOk).valid;
    }, 5000), "связь восстановилась");

    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
static void testMultipleDevices() {
    std::printf("Движок: несколько устройств на одном канале\n");
    Rig r(MODE_TCP, 15026);
    // Ещё три устройства с разными Unit ID.
    {
        Project::Edit edit(r.proj);
        for (int u = 31; u <= 33; ++u) {
            r.proj.addDefaultDevice(r.slaveLink);
            SlaveDevice* d = r.proj.devices.back().get();
            d->unitId = uint8_t(u);
            d->holding.set(0, uint16_t(u * 100));
            d->defineBlock(TBL_HOLDING, 0, 4);
        }
    }
    std::vector<int> ids;
    for (int u = 30; u <= 33; ++u) {
        const int id = r.addPoll(FC_READ_HOLDING, 0, 2);
        { Project::Edit e(r.proj); r.proj.polls.back().unitId = uint8_t(u); }
        ids.push_back(id);
    }
    CHECK(r.startBoth(), "каналы запустились");

    for (size_t i = 0; i < ids.size(); ++i) {
        const int u = 30 + int(i);
        const bool ok = waitFor([&] {
            std::lock_guard g(r.state(ids[i]).mtx);
            return r.state(ids[i]).valid && !r.state(ids[i]).regs.empty();
        }, 5000);
        CHECK(ok, "устройство %d отвечает", u);
        if (ok) {
            std::lock_guard g(r.state(ids[i]).mtx);
            const uint16_t want = (u == 30) ? 1000 : uint16_t(u * 100);
            CHECK(r.state(ids[i]).regs[0] == want, "устройство %d: %u (ожидалось %u)",
                  u, r.state(ids[i]).regs[0], want);
        }
    }
    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
// Modbus TCP: адреса 0 и 255 — обращение к самому прибору. Одно устройство на
// канале отвечает на них; когда устройств несколько, адрес обязан быть точным.
static void testTcpDirectUnit() {
    std::printf("Движок: Modbus TCP, Unit ID 0 и 255\n");
    {
        Rig r(MODE_TCP, 15041);
        const int p255 = r.addPoll(FC_READ_HOLDING, 0, 4);
        { Project::Edit e(r.proj); r.proj.polls.back().unitId = 255; }
        const int p0 = r.addPoll(FC_READ_HOLDING, 10, 2);
        { Project::Edit e(r.proj); r.proj.polls.back().unitId = 0; }
        CHECK(r.startBoth(), "каналы запустились");
        CHECK(waitFor([&] {
            std::lock_guard g(r.state(p255).mtx);
            return r.state(p255).valid && r.state(p255).regs.size() == 4 && r.state(p255).regs[0] == 1000;
        }, 4000), "единственное устройство ответило на Unit 255");
        CHECK(waitFor([&] {
            std::lock_guard g(r.state(p0).mtx);
            return r.state(p0).valid && r.state(p0).regs.size() == 2 && r.state(p0).regs[0] == 1010;
        }, 4000), "единственное устройство ответило на Unit 0");
        // Запись с адресом 0 по TCP — обычная запись с подтверждением.
        auto w = std::make_shared<WriteRequest>();
        w->linkId = r.masterLink;
        w->unitId = 0;
        w->fc = FC_WRITE_SINGLE_REG;
        w->address = 5;
        w->regs = {4321};
        CHECK(r.engine.queueWrite(r.masterLink, w), "запись поставлена");
        CHECK(waitFor([&] { return w->state.load() != 0; }, 3000) && w->state.load() == 1,
              "запись с Unit 0 по TCP подтверждена");
        {
            std::lock_guard g(r.dev->mtx);
            CHECK(r.dev->holding.get(5) == 4321, "значение записано: %u", r.dev->holding.get(5));
        }
        r.engine.stopAll();
    }
    {
        Rig r(MODE_TCP, 15042);
        {
            Project::Edit edit(r.proj);
            r.proj.addDefaultDevice(r.slaveLink);
            r.proj.devices.back()->unitId = 31;
        }
        const int p255 = r.addPoll(FC_READ_HOLDING, 0, 4);
        { Project::Edit e(r.proj); r.proj.polls.back().unitId = 255; }
        const int p30 = r.addPoll(FC_READ_HOLDING, 0, 4);
        CHECK(r.startBoth(), "каналы запустились");
        CHECK(waitFor([&] {
            std::lock_guard g(r.state(p30).mtx);
            return r.state(p30).valid;
        }, 4000), "точный адрес отвечает");
        CHECK(waitFor([&] {
            std::lock_guard g(r.state(p255).mtx);
            return r.state(p255).timeouts > 0;
        }, 4000), "два устройства: Unit 255 никому не адресован — тайм-аут");
        {
            std::lock_guard g(r.state(p255).mtx);
            CHECK(!r.state(p255).valid && r.state(p255).quality.reason == QR_TIMEOUT,
                  "качество — «нет ответа»");
        }
        r.engine.stopAll();
    }
}

// ---------------------------------------------------------------------------
static void testTrafficLog() {
    std::printf("Движок: монитор трафика\n");
    Rig r(MODE_TCP, 15027);
    r.addPoll(FC_READ_HOLDING, 0, 3, 30);
    CHECK(r.startBoth(), "каналы запустились");
    CHECK(waitFor([&] { return r.proj.traffic.size() > 8; }, 4000), "журнал наполняется");

    std::vector<TrafficEntry> snap;
    r.proj.traffic.snapshot(snap, 40);
    CHECK(!snap.empty(), "снимок журнала не пуст");

    bool sawTx = false, sawRx = false, sawDecode = false;
    for (const auto& e : snap) {
        if (e.dir == DIR_TX) sawTx = true;
        if (e.dir == DIR_RX) sawRx = true;
        const std::string s = TrafficLog::formatEntry(e, true);
        if (s.find("Read Holding Registers") != std::string::npos) sawDecode = true;
    }
    CHECK(sawTx && sawRx, "в журнале есть и передача, и приём");
    CHECK(sawDecode, "кадр расшифрован в читаемый вид");

    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
static void testSimulationRuns() {
    std::printf("Движок: фоновая симуляция значений\n");
    Rig r(MODE_TCP, 15028);
    {
        SimEntry s;
        s.table = TBL_HOLDING;
        s.address = 200;
        s.count = 1;
        s.kind = SIM_INCREMENT;
        s.format = FMT_UNSIGNED;
        s.minValue = 0;
        s.maxValue = 60000;
        s.step = 1;
        s.periodMs = 20;
        Project::Edit edit(r.proj);
        std::lock_guard g(r.dev->mtx);
        r.dev->sims.push_back(s);
        r.dev->defineBlock(TBL_HOLDING, 200, 1);
    }
    const int p = r.addPoll(FC_READ_HOLDING, 200, 1, 30);
    CHECK(r.startBoth(), "каналы запустились");

    uint16_t first = 0;
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        if (r.state(p).valid && !r.state(p).regs.empty()) { first = r.state(p).regs[0]; return true; }
        return false;
    }, 4000), "получено первое значение");

    CHECK(waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        return r.state(p).valid && !r.state(p).regs.empty() && r.state(p).regs[0] > first + 3;
    }, 4000), "значение растёт (было %u)", first);

    r.engine.stopAll();
}


// ---------------------------------------------------------------------------
// Определения записи: периодическая отправка, разовая по команде и то, что
// правка значения доезжает до слейва следующим же кадром.
static void testWriteDefinitions() {
    std::printf("Движок: определения записи\n");
    Rig r(MODE_TCP, 15027);

    // Периодическое определение: 4 регистра с адреса 200.
    const int wPeriodic = r.addWrite(FC_WRITE_MULTI_REGS, 200, 4, true, 50);
    {
        Project::Edit edit(r.proj);
        WriteDef& w = r.writeDef(wPeriodic);
        for (size_t i = 0; i < w.regs.size(); ++i) w.regs[i] = uint16_t(7000 + i);
    }
    // Определение «по команде»: один регистр по адресу 300.
    const int wManual = r.addWrite(FC_WRITE_SINGLE_REG, 300, 1, false);
    {
        Project::Edit edit(r.proj);
        r.writeDef(wManual).regs[0] = 4242;
    }

    CHECK(r.startBoth(), "каналы запущены");

    // 1. Периодическое уходит само.
    CHECK(waitFor([&] {
        std::lock_guard g(r.dev->mtx);
        return r.dev->holding.get(200) == 7000 && r.dev->holding.get(203) == 7003;
    }, 3000), "периодическая запись дошла до слейва");
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.rangeDefined(200, 4), "адреса 200..203 объявились у слейва");
        const WriteMark* m = r.dev->writeMarks.find(TBL_HOLDING, 201);
        CHECK(m != nullptr && m->fc == FC_WRITE_MULTI_REGS, "слейв отметил запись мастера");
    }
    {
        std::lock_guard g(r.writeState(wPeriodic).mtx);
        CHECK(r.writeState(wPeriodic).ok > 0, "счётчик удачных отправок вырос");
        CHECK(r.writeState(wPeriodic).lastError.empty(), "ошибок нет: %s",
              r.writeState(wPeriodic).lastError.c_str());
    }

    // 2. Правка значения в определении доезжает следующим кадром.
    {
        Project::Edit edit(r.proj);
        r.writeDef(wPeriodic).regs[1] = 9999;
    }
    CHECK(waitFor([&] {
        std::lock_guard g(r.dev->mtx);
        return r.dev->holding.get(201) == 9999;
    }, 3000), "изменённое значение ушло без перезапуска канала");

    // 3. Определение «по команде» само не отправляется.
    waitMs(300);
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.get(300) != 4242, "непериодическое определение молчит до команды");
    }
    // ...а по команде уходит.
    CHECK(r.engine.triggerWrite(wManual), "команда отправки принята");
    CHECK(waitFor([&] {
        std::lock_guard g(r.dev->mtx);
        return r.dev->holding.get(300) == 4242;
    }, 2000), "разовая отправка дошла");
    {
        std::lock_guard g(r.writeState(wManual).mtx);
        CHECK(r.writeState(wManual).ok == 1, "ровно одна удачная отправка: %llu",
              (unsigned long long)r.writeState(wManual).ok);
    }

    // 4. Выключенное определение не отправляется.
    {
        Project::Edit edit(r.proj);
        WriteDef& w = r.writeDef(wPeriodic);
        w.enabled = false;
        w.regs[0] = 1111;
    }
    waitMs(400);
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.get(200) == 7000, "выключенное определение больше не пишет");
    }

    // 5. Битовая запись: тот же путь, но через катушки.
    const int wBits = r.addWrite(FC_WRITE_MULTI_COILS, 50, 5, true, 50);
    {
        Project::Edit edit(r.proj);
        WriteDef& w = r.writeDef(wBits);
        const uint8_t v[5] = {1, 0, 1, 1, 0};
        for (size_t i = 0; i < w.bits.size(); ++i) w.bits[i] = v[i];
    }
    CHECK(waitFor([&] {
        std::lock_guard g(r.dev->mtx);
        return r.dev->coil.get(50) && !r.dev->coil.get(51) && r.dev->coil.get(52) &&
               r.dev->coil.get(53) && !r.dev->coil.get(54);
    }, 3000), "битовое определение записи дошло");

    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
// Качество и время: при удачном ответе точка достоверна, при тайм-ауте и
// отказе устройства — нет, а прежнее значение остаётся на экране. Это и есть
// смысл качества: значение видно, но верить ему уже нельзя.
static void testQualityAndTime() {
    std::printf("Движок: качество и метка времени\n");
    Rig r(MODE_TCP, 15029);
    const int pOk  = r.addPoll(FC_READ_HOLDING, 0, 4);
    const int pBad = r.addPoll(FC_READ_HOLDING, 500, 4);   // адрес вне объявленных

    // До запуска обмена не было ни по одной точке.
    {
        std::lock_guard g(r.state(pOk).mtx);
        CHECK(r.state(pOk).quality.reason == QR_NEVER_READ, "до обмена: данных не было");
        CHECK(r.state(pOk).timeUs == 0, "до обмена метки времени нет");
    }

    r.dev->strictAddress = true;   // чтобы на неизвестный адрес пришло исключение
    CHECK(r.startBoth(), "каналы запустились");

    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pOk).mtx);
        return r.state(pOk).quality.good();
    }, 4000), "удачный опрос: качество хорошее");

    uint64_t stamp = 0;
    {
        std::lock_guard g(r.state(pOk).mtx);
        stamp = r.state(pOk).timeUs;
        CHECK(r.state(pOk).timeSource == TS_LOCAL, "источник времени — программа");
        // Метка абсолютная (UTC), а не «от старта программы»: иначе её нельзя
        // будет сравнить с меткой, пришедшей от устройства в 104 или DNP3.
        CHECK(stamp > 1600000000ull * 1000000ull, "метка абсолютная: %llu",
              (unsigned long long)stamp);
    }
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pOk).mtx);
        return r.state(pOk).timeUs > stamp;
    }, 3000), "метка обновляется с каждым ответом");

    // Отказ устройства — плохое качество с причиной «отказ устройства».
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pBad).mtx);
        return r.state(pBad).quality.reason == QR_PROTOCOL_ERROR;
    }, 4000), "исключение Modbus: качество плохое, причина — отказ устройства");

    // Слейв ушёл: значения остаются, качество портится.
    uint16_t lastValue = 0;
    {
        std::lock_guard g(r.state(pOk).mtx);
        if (!r.state(pOk).regs.empty()) lastValue = r.state(pOk).regs[0];
    }
    r.engine.stopLink(r.slaveLink);
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pOk).mtx);
        return !r.state(pOk).quality.good();
    }, 4000), "после ухода слейва качество испортилось");
    {
        std::lock_guard g(r.state(pOk).mtx);
        const QualityReason why = r.state(pOk).quality.reason;
        CHECK(why == QR_TIMEOUT || why == QR_NOT_CONNECTED,
              "причина — нет ответа или нет связи (%d)", int(why));
        CHECK(!r.state(pOk).regs.empty() && r.state(pOk).regs[0] == lastValue,
              "прежнее значение осталось на экране");
    }

    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
// Три режима обмена на одном канале и журнал событий. Modbus умеет два из трёх:
// циклический опрос и общий (однократный). Спонтанной передачи в нём нет —
// проверяем, что цикл её не пытается выполнять.
static void testExchangeModes() {
    std::printf("Движок: режимы обмена и журнал событий\n");
    Rig r(MODE_TCP, 15030);
    r.proj.events.setCapacity(512);

    const int cyc  = r.addPoll(FC_READ_HOLDING, 0, 4, 40);
    const int once = r.addPoll(FC_READ_HOLDING, 10, 4, 40);
    const int spon = r.addPoll(FC_READ_HOLDING, 20, 4, 40);
    {
        Project::Edit edit(r.proj);
        r.proj.polls[size_t(r.proj.pollIndexById(once))].mode = XM_INTERROGATION;
        r.proj.polls[size_t(r.proj.pollIndexById(spon))].mode = XM_SPONTANEOUS;
        r.proj.polls[size_t(r.proj.pollIndexById(cyc))].traceChanges = true;
    }
    CHECK(r.startBoth(), "каналы запустились");

    // Циклическое определение повторяется само.
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(cyc).mtx);
        return r.state(cyc).tx > 3;
    }, 4000), "циклический опрос повторяется");

    // Однократное выполняется ровно один раз — при подключении канала.
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(once).mtx);
        return r.state(once).tx >= 1;
    }, 4000), "однократное выполнилось при подключении");
    uint64_t onceTx = 0;
    {
        std::lock_guard g(r.state(once).mtx);
        onceTx = r.state(once).tx;
        CHECK(r.state(once).valid, "однократное получило данные");
    }
    waitMs(600);
    {
        std::lock_guard g(r.state(once).mtx);
        CHECK(r.state(once).tx == onceTx, "однократное само не повторяется: было %llu, стало %llu",
              (unsigned long long)onceTx, (unsigned long long)r.state(once).tx);
    }

    // Спонтанное цикл не выполняет вовсе: устройство должно прислать само.
    {
        std::lock_guard g(r.state(spon).mtx);
        CHECK(r.state(spon).tx == 0, "спонтанное не опрашивается: tx=%llu",
              (unsigned long long)r.state(spon).tx);
    }

    // Общий опрос по команде: ставим флаг и будим канал.
    {
        std::lock_guard g(r.proj.cfgMtx);
        r.proj.pollStates[size_t(r.proj.pollIndexById(once))]->trigger.store(true);
    }
    r.engine.pokeLink(r.masterLink);
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(once).mtx);
        return r.state(once).tx > onceTx;
    }, 3000), "общий опрос по команде выполняет однократное определение");

    // События: линия поднялась, значения меняются (симуляции нет, но первое
    // чтение — это изменение с «данных не было» на значение).
    CHECK(r.proj.events.lastSeq() > 0, "события пишутся");
    std::vector<Event> all;
    CHECK(r.proj.events.readAfter(0, all), "журнал читается без разрыва");
    bool linkUp = false, valueFromPoll = false;
    for (const Event& e : all) {
        if (e.kind == EV_LINK && e.value.quality.good()) linkUp = true;
        if (e.kind == EV_VALUE && e.defId == cyc)        valueFromPoll = true;
    }
    CHECK(linkUp, "событие о поднятии линии");
    CHECK(valueFromPoll, "изменения помеченного определения попали в журнал");

    // Определения без пометки в журнал не пишут — иначе быстрый опрос забил бы
    // его за секунды.
    bool valueFromOnce = false;
    for (const Event& e : all)
        if (e.kind == EV_VALUE && e.defId == once) valueFromOnce = true;
    CHECK(!valueFromOnce, "непомеченное определение журнал не засоряет");

    r.engine.stopAll();
}

// ---------------------------------------------------------------------------
// Запись мастера — событие: она приходит, когда захочет мастер.
static void testMasterWriteEvents() {
    std::printf("Движок: запись мастера как событие\n");
    Rig r(MODE_TCP, 15031);
    r.proj.events.setCapacity(256);
    const int w = r.addWrite(FC_WRITE_SINGLE_REG, 7, 1, false);
    r.writeDef(w).regs.assign(1, 4242);
    CHECK(r.startBoth(), "каналы запустились");

    CHECK(r.engine.triggerWrite(w), "запись отправлена");
    CHECK(waitFor([&] {
        std::lock_guard g(r.writeState(w).mtx);
        return r.writeState(w).ok > 0;
    }, 4000), "запись прошла");

    CHECK(waitFor([&] {
        std::vector<Event> all;
        r.proj.events.readAfter(0, all);
        for (const Event& e : all)
            if (e.kind == EV_VALUE && e.deviceId == r.dev->id && e.addr == 7) return true;
        return false;
    }, 3000), "запись мастера попала в журнал событий");

    std::vector<Event> all;
    r.proj.events.readAfter(0, all);
    for (const Event& e : all) {
        if (e.kind != EV_VALUE || e.addr != 7) continue;
        CHECK(e.value.value.toU64() == 4242, "в событии записанное значение: %llu",
              (unsigned long long)e.value.value.toU64());
        CHECK(e.value.good(), "качество записанной точки хорошее");
        CHECK(e.note[0] != 0, "пояснение заполнено: %s", e.note);
        break;
    }

    r.engine.stopAll();
}

// Опросы и записи на одном канале не должны мешать друг другу: обе очереди
// обходятся по кругу, поэтому ни одна сторона не должна голодать.
static void testPollsAndWritesShareLink() {
    std::printf("Движок: опрос и запись на одном канале\n");
    Rig r(MODE_TCP, 15028);
    const int p = r.addPoll(FC_READ_HOLDING, 0, 10, 30);
    const int w = r.addWrite(FC_WRITE_MULTI_REGS, 400, 2, true, 30);
    {
        Project::Edit edit(r.proj);
        r.writeDef(w).regs[0] = 321;
        r.writeDef(w).regs[1] = 654;
    }
    CHECK(r.startBoth(), "каналы запущены");

    CHECK(waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        return r.state(p).valid && r.state(p).rx > 3;
    }, 3000), "опрос идёт");
    CHECK(waitFor([&] {
        std::lock_guard g(r.writeState(w).mtx);
        return r.writeState(w).ok > 3;
    }, 3000), "запись идёт параллельно опросу");
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.get(400) == 321 && r.dev->holding.get(401) == 654,
              "записанные значения на месте");
    }
    r.engine.stopAll();
}


// Разрыв связи должен быть СКАЗАН.
//
// Раньше об этом не писалось нигде. Мало того: сокет, закрытый другой стороной,
// оставался «живым» — recv возвращал ноль, канал считал это обычной ошибкой
// приёма, а сессия продолжала спрашивать в закрытое соединение до скончания
// века. Ни разрыва, ни переподключения, ни строчки в мониторе: со стороны
// пользователя шлюз просто «переставал отвечать». Проверяем всё разом: и
// сообщение, и то, что канал ожил после возвращения слейва.
static void testLinkLossReported() {
    std::printf("Движок: разрыв связи попадает в монитор и журнал событий\n");

    Rig r(MODE_TCP, 15590);
    const int p = r.addPoll(FC_READ_HOLDING, 0, 4);
    CHECK(r.startBoth(), "канал поднялся");
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        return r.state(p).valid;
    }, 4000), "обмен пошёл");

    // Слейв уходит — мастер обязан это заметить.
    r.engine.stopLink(r.slaveLink);

    const bool said = waitFor([&] {
        const size_t n = r.proj.traffic.size();
        for (size_t i = 0; i < n; ++i) {
            TrafficEntry e;
            if (!r.proj.traffic.at(i, e)) continue;
            if (e.linkId != r.masterLink || e.dir != DIR_ERR) continue;
            if (!(e.flags & TF_LINK_ERROR)) continue;
            if (std::string(e.note).find("Связь потеряна") != std::string::npos) return true;
        }
        return false;
    }, 6000);
    CHECK(said, "в мониторе сказано, что связь потеряна");

    // И качество больше не «хорошее»: значения на экране остались, но верить им
    // нельзя — иначе хорошее качество пережило бы саму связь.
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        return !r.state(p).quality.good();
    }, 4000), "качество испортилось");

    // Событие о закрытии линии — с причиной, а не «линия закрыта».
    {
        bool ev = false;
        const size_t n = r.proj.events.size();
        for (size_t i = 0; i < n; ++i) {
            Event e;
            if (!r.proj.events.at(i, e)) continue;
            if (e.kind == EV_LINK && e.linkId == r.masterLink &&
                std::string(e.note).find("Связь потеряна") != std::string::npos) ev = true;
        }
        CHECK(ev, "в журнале событий тоже");
    }

    // Слейв вернулся — мастер должен подняться сам, без вмешательства.
    std::string err;
    CHECK(r.engine.startLink(r.slaveLink, err), "слейв вернулся: %s", err.c_str());
    {
        std::lock_guard g(r.state(p).mtx);
        r.state(p).valid = false;
    }
    CHECK(waitFor([&] {
        std::lock_guard g(r.state(p).mtx);
        return r.state(p).valid && r.state(p).quality.good();
    }, 8000), "связь восстановилась сама");

    r.engine.stopAll();
}


// ----------------------------------------------------- МЭК 60870-5-104 ----
// Две станции в одном процессе: контролируемая (Slave, TCP-сервер) и
// контролирующая (Master, TCP-клиент). Проверяется то, ради чего этот протокол
// и устроен иначе, чем Modbus: станция не отвечает на опрос, а сама шлёт
// изменения, а общий опрос отдаёт всю картину разом.
struct IecRig {
    Project proj;
    Engine  engine{proj};
    int     slaveLink = 0, masterLink = 0;
    SlaveDevice* dev = nullptr;       // эмулируемая станция
    SlaveDevice* view = nullptr;      // картина станции у пункта управления

    explicit IecRig(uint16_t port) {
        Project::Edit edit(proj);
        proj.links.clear();

        // --- контролируемая станция
        proj.addDefaultLink();
        LinkConfig& sl = proj.links.back();
        slaveLink = sl.id;
        sl.name     = "Станция 104";
        sl.kind     = LINK_TCP_SERVER;
        sl.role     = ROLE_SLAVE;
        sl.protocol = PROTO_IEC104;
        sl.net.host = "127.0.0.1";
        sl.net.port = port;

        proj.addDefaultDevice(slaveLink);
        dev = proj.devices.back().get();
        dev->name = "Прибор";
        dev->iecCommonAddress = 1;
        dev->defineBlock(TBL_COIL, 0, 8);
        dev->defineBlock(TBL_HOLDING, 0, 16);
        dev->coil.set(0, true);
        dev->holding.set(10, 1234);
        dev->noteLocalWrite(TBL_COIL, 0, 8);
        dev->noteLocalWrite(TBL_HOLDING, 0, 16);
        {
            IecPoint p;
            p.ioa = 100;
            p.type = iec::M_SP_NA_1;
            p.name = "Реле";
            p.bind.enabled = true;
            p.bind.table = TBL_COIL;
            p.bind.address = 0;
            dev->iecPoints.set(p);
        }
        {
            IecPoint p;
            p.ioa = 1000;
            p.type = iec::M_ME_NC_1;
            p.name = "Ток";
            p.bind.enabled = true;
            p.bind.table = TBL_HOLDING;
            p.bind.address = 10;
            p.bind.format = FMT_UNSIGNED;
            p.bind.scale = 0.1;
            dev->iecPoints.set(p);
        }
        {
            // Точка, принимающая команды: по ней проверяется управление.
            IecPoint p;
            p.ioa = 2000;
            p.type = iec::C_SC_NA_1;
            p.name = "Команда на реле";
            p.acceptCommands = true;
            p.bind.enabled = true;
            p.bind.table = TBL_COIL;
            p.bind.address = 4;
            dev->iecPoints.set(p);
        }

        // --- контролирующая станция
        proj.addDefaultLink();
        LinkConfig& ml = proj.links.back();
        masterLink = ml.id;
        ml.name     = "Пункт управления";
        ml.kind     = LINK_TCP_CLIENT;
        ml.role     = ROLE_MASTER;
        ml.protocol = PROTO_IEC104;
        ml.net.host = "127.0.0.1";
        ml.net.port = port;
        ml.reconnectMs = 300;
        ml.iec.commonAddress   = 1;
        ml.iec.interrogationMs = 3000;

        proj.addDefaultDevice(masterLink);
        view = proj.devices.back().get();
        view->name = "Картина станции";
        view->iecCommonAddress = 1;
    }

    bool startBoth() {
        std::string err;
        if (!engine.startLink(slaveLink, err)) { std::printf("  станция: %s\n", err.c_str()); return false; }
        waitMs(200);
        if (!engine.startLink(masterLink, err)) { std::printf("  пункт: %s\n", err.c_str()); return false; }
        return true;
    }

    // Значение точки в картине у пункта управления.
    bool viewValue(uint32_t ioa, iec::Value& out, uint8_t& q) {
        std::lock_guard g(view->mtx);
        const IecPoint* p = view->iecPoints.find(ioa);
        if (!p) return false;
        out = p->value;
        q = p->quality;
        return true;
    }
};

static void testIec104EndToEnd() {
    std::printf("Движок: МЭК 104 — общий опрос и спорадическая передача\n");

    IecRig r(12404);
    CHECK(r.startBoth(), "обе станции запустились");

    // --- общий опрос: картина должна появиться сама, без единого запроса
    // значений — пункт управления только разрешил передачу и попросил опрос.
    iec::Value v;
    uint8_t q = 0;
    const bool got = waitFor([&] { return r.viewValue(100, v, q); }, 8000);
    CHECK(got, "точки появились у пункта управления после общего опроса");

    if (got) {
        CHECK(v.kind == iec::Value::V_SINGLE && v.i == 1,
              "одноэлементная пришла включённой: %d", v.i);
        CHECK(q == 0, "качество достоверное: %u", unsigned(q));
    }
    CHECK(waitFor([&] {
        iec::Value m; uint8_t mq = 0;
        return r.viewValue(1000, m, mq) && std::fabs(double(m.f) - 123.4) < 0.01;
    }, 4000), "измерение пришло с пересчётом по привязке");

    // --- спорадическая передача: меняем значение на станции, ничего не
    // спрашивая с той стороны.
    {
        std::lock_guard g(r.dev->mtx);
        r.dev->holding.set(10, 5000);
        r.dev->noteLocalWrite(TBL_HOLDING, 10, 1);
    }
    CHECK(waitFor([&] {
        iec::Value m; uint8_t mq = 0;
        return r.viewValue(1000, m, mq) && std::fabs(double(m.f) - 500.0) < 0.01;
    }, 5000), "изменение дошло само, без опроса");

    // То же для бита.
    {
        std::lock_guard g(r.dev->mtx);
        r.dev->coil.set(0, false);
        r.dev->noteLocalWrite(TBL_COIL, 0, 1);
    }
    CHECK(waitFor([&] {
        iec::Value m; uint8_t mq = 0;
        return r.viewValue(100, m, mq) && m.i == 0;
    }, 5000), "выключение реле дошло спорадически");

    // --- в мониторе должны быть кадры МЭК, а не модбасовские.
    bool sawStart = false, sawI = false, sawIec = false;
    const size_t n = r.proj.traffic.size();
    for (size_t i = 0; i < n; ++i) {
        TrafficEntry e;
        if (!r.proj.traffic.at(i, e)) continue;
        if (e.flags & TF_IEC) sawIec = true;
        const std::string note = e.note;
        if (note.find("STARTDT") != std::string::npos) sawStart = true;
        if (note.find("M_ME_NC_1") != std::string::npos) sawI = true;
    }
    CHECK(sawIec, "записи монитора помечены как МЭК");
    CHECK(sawStart, "разрешение передачи видно в мониторе");
    CHECK(sawI, "расшифровка называет тип объекта");

    r.engine.stopAll();
    waitMs(300);
}

// Дождаться итога команды из окна мастера.
static bool waitCommand(Engine& e, int link, int id, ProtoCommand& out, uint32_t ms = 15000) {
    return waitFor([&] {
        return e.commandStatus(link, id, out) &&
               (out.state == PCS_OK || out.state == PCS_FAILED);
    }, ms);
}

static void testIec104MasterCommands() {
    std::printf("Движок: МЭК 104 — команды из окна пункта управления\n");
    IecRig r(12407);
    CHECK(r.startBoth(), "обе станции запустились");
    iec::Value v; uint8_t q = 0;
    CHECK(waitFor([&] { return r.viewValue(100, v, q); }, 8000), "связь установилась");

    ProtoCommand c;
    c.kind = PCMD_IEC_COMMAND;
    c.commonAddress = 1;
    c.ioa = 2000;
    c.type = iec::C_SC_NA_1;
    c.intValue = 1;
    std::string err;
    int id = r.engine.queueCommand(r.masterLink, c, err);
    CHECK(id > 0, "команда поставлена: %s", err.c_str());
    ProtoCommand st;
    CHECK(waitCommand(r.engine, r.masterLink, id, st) && st.state == PCS_OK,
          "команда подтверждена: %s", st.result.c_str());
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->coil.get(4), "реле включилось");
    }
    CHECK(waitFor([&] {
        ProtoCommand x;
        return r.engine.commandStatus(r.masterLink, id, x) &&
               x.result.find("ACT_TERM") != std::string::npos;
    }, 5000), "завершение ACT_TERM замечено");

    // С выбором перед исполнением: две посылки, итог тот же.
    c.intValue = 0;
    c.selectFirst = true;
    id = r.engine.queueCommand(r.masterLink, c, err);
    CHECK(waitCommand(r.engine, r.masterLink, id, st) && st.state == PCS_OK,
          "выбор и исполнение: %s", st.result.c_str());
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(!r.dev->coil.get(4), "реле отключилось");
    }

    // Точка только для чтения — отказ станции, а не молчание.
    c.selectFirst = false;
    c.ioa = 100;
    id = r.engine.queueCommand(r.masterLink, c, err);
    CHECK(waitCommand(r.engine, r.masterLink, id, st) && st.state == PCS_FAILED &&
              st.result.find("отказ") != std::string::npos,
          "команда на точку без команд — отказ: %s", st.result.c_str());

    r.engine.stopAll();
    waitMs(300);
}

static void testIec104Command() {
    std::printf("Движок: МЭК 104 — команда с подтверждением\n");

    IecRig r(12405);
    CHECK(r.startBoth(), "обе станции запустились");
    iec::Value v; uint8_t q = 0;
    CHECK(waitFor([&] { return r.viewValue(100, v, q); }, 8000), "связь установилась");

    // Команду шлём «руками» тем же путём, каким её пошлёт интерфейс: через
    // сессию пункта управления её ещё не с чего послать, поэтому проверяем
    // приём команды станцией — отдельным клиентом на том же порту.
    Socket s;
    NetConfig nc;
    nc.host = "127.0.0.1";
    nc.port = 12405;
    std::string err;
    CHECK(tcpConnect(s, nc, err), "тестовый клиент подключился: %s", err.c_str());

    uint8_t frame[64];
    int n = iec::buildU(iec::U_STARTDT_ACT, frame, sizeof(frame));
    s.sendAll(frame, n);
    waitMs(300);

    iec::Asdu cmd;
    cmd.type = iec::C_SC_NA_1;
    cmd.cause = iec::COT_ACTIVATION;
    cmd.commonAddress = 1;
    iec::Object o;
    o.ioa = 2000;
    o.value.kind = iec::Value::V_SINGLE;
    o.value.i = 1;
    cmd.objects.push_back(o);
    uint8_t body[64];
    const int bl = iec::build(cmd, iec::Params::forT104(), body, sizeof(body), err);
    n = iec::buildI(0, 0, body, size_t(bl), frame, sizeof(frame));
    s.sendAll(frame, n);

    // Станция обязана выполнить команду и подтвердить её дважды: «принято» и
    // «сделано». Проверяем и то, и другое.
    bool actCon = false, actTerm = false;
    const uint64_t deadline = nowMillis() + 5000;
    iec::ApduAssembler as;
    uint8_t rx[512];
    while (nowMillis() < deadline && !(actCon && actTerm)) {
        const int got = s.recvSome(rx, int(sizeof(rx)), 200);
        if (got <= 0) continue;
        as.push(rx, size_t(got));
        for (;;) {
            iec::Apdu ap;
            bool broken = false;
            if (!as.next(ap, broken) || broken) break;
            if (ap.format != iec::AP_I) continue;
            iec::Asdu a;
            std::string e2;
            if (!iec::parse(ap.asdu, ap.asduLen, iec::Params::forT104(), a, e2)) continue;
            if (a.type == iec::C_SC_NA_1 && a.cause == iec::COT_ACT_CON && !a.negative) actCon = true;
            if (a.type == iec::C_SC_NA_1 && a.cause == iec::COT_ACT_TERM) actTerm = true;
        }
    }
    CHECK(actCon, "станция подтвердила приём команды");
    CHECK(actTerm, "и сообщила о выполнении");
    {
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->coil.get(4), "команда действительно записала в таблицу");
    }

    // Команда на несуществующий адрес обязана получить отказ, а не молчание.
    cmd.objects[0].ioa = 9999;
    const int bl2 = iec::build(cmd, iec::Params::forT104(), body, sizeof(body), err);
    n = iec::buildI(1, 0, body, size_t(bl2), frame, sizeof(frame));
    s.sendAll(frame, n);
    bool refused = false;
    const uint64_t d2 = nowMillis() + 4000;
    while (nowMillis() < d2 && !refused) {
        const int got = s.recvSome(rx, int(sizeof(rx)), 200);
        if (got <= 0) continue;
        as.push(rx, size_t(got));
        for (;;) {
            iec::Apdu ap;
            bool broken = false;
            if (!as.next(ap, broken) || broken) break;
            if (ap.format != iec::AP_I) continue;
            iec::Asdu a;
            std::string e2;
            if (!iec::parse(ap.asdu, ap.asduLen, iec::Params::forT104(), a, e2)) continue;
            if (a.negative && !a.objects.empty() && a.objects[0].ioa == 9999) refused = true;
        }
    }
    CHECK(refused, "команда на чужой адрес отклонена отрицательным подтверждением");

    s.close();
    r.engine.stopAll();
    waitMs(300);
}


// ----------------------------------------------------- МЭК 60870-5-101 ----
// Те же точки, тот же прикладной уровень — но доставка другая: станция молчит,
// пока её не спросят, а события копит у себя и сообщает о них битом ACD.
//
// Проверяем поверх TCP: пары связанных COM-портов в среде сборки нет, а кадры
// FT1.2 от среды не зависят — это ровно те же байты. То, что проверить так
// нельзя (тайминги линии, RS-485), в тесте и не проверяется.
struct Iec101Rig {
    Project proj;
    Engine  engine{proj};
    int     slaveLink = 0, masterLink = 0;
    SlaveDevice* dev = nullptr;
    SlaveDevice* view = nullptr;

    explicit Iec101Rig(uint16_t port) {
        Project::Edit edit(proj);
        proj.links.clear();

        proj.addDefaultLink();
        LinkConfig& sl = proj.links.back();
        slaveLink = sl.id;
        sl.name     = "Станция 101";
        sl.kind     = LINK_TCP_SERVER;
        sl.role     = ROLE_SLAVE;
        sl.protocol = PROTO_IEC101;
        sl.net.host = "127.0.0.1";
        sl.net.port = port;
        sl.iec.linkAddress  = 3;
        sl.iec.linkAddrSize = 1;
        sl.iec.cotSize = 2; sl.iec.caSize = 2; sl.iec.ioaSize = 3;

        proj.addDefaultDevice(slaveLink);
        dev = proj.devices.back().get();
        dev->name = "Прибор 101";
        dev->iecCommonAddress = 1;
        dev->defineBlock(TBL_COIL, 0, 8);
        dev->defineBlock(TBL_HOLDING, 0, 16);
        dev->coil.set(0, true);
        dev->holding.set(10, 4321);
        dev->noteLocalWrite(TBL_COIL, 0, 8);
        dev->noteLocalWrite(TBL_HOLDING, 0, 16);
        {
            IecPoint p;
            p.ioa = 100; p.type = iec::M_SP_NA_1; p.name = "Реле";
            p.bind.enabled = true; p.bind.table = TBL_COIL; p.bind.address = 0;
            dev->iecPoints.set(p);
        }
        {
            IecPoint p;
            p.ioa = 1000; p.type = iec::M_ME_NB_1; p.name = "Ток";
            p.acceptCommands = true;
            p.bind.enabled = true; p.bind.table = TBL_HOLDING; p.bind.address = 10;
            p.bind.format = FMT_UNSIGNED;
            dev->iecPoints.set(p);
        }

        proj.addDefaultLink();
        LinkConfig& ml = proj.links.back();
        masterLink = ml.id;
        ml.name     = "Пункт управления 101";
        ml.kind     = LINK_TCP_CLIENT;
        ml.role     = ROLE_MASTER;
        ml.protocol = PROTO_IEC101;
        ml.net.host = "127.0.0.1";
        ml.net.port = port;
        ml.reconnectMs = 300;
        ml.responseTimeoutMs = 1000;
        ml.retries = 1;
        ml.iec.commonAddress = 1;
        ml.iec.linkAddress   = 3;
        ml.iec.linkAddrSize  = 1;
        ml.iec.cotSize = 2; ml.iec.caSize = 2; ml.iec.ioaSize = 3;
        ml.iec.interrogationMs = 5000;
        ml.iec.class2PollMs    = 200;

        proj.addDefaultDevice(masterLink);
        view = proj.devices.back().get();
        view->name = "Картина станции";
        view->iecCommonAddress = 1;
    }

    bool startBoth() {
        std::string err;
        if (!engine.startLink(slaveLink, err)) { std::printf("  станция: %s\n", err.c_str()); return false; }
        waitMs(200);
        if (!engine.startLink(masterLink, err)) { std::printf("  пункт: %s\n", err.c_str()); return false; }
        return true;
    }

    bool viewValue(uint32_t ioa, iec::Value& out, uint8_t& q) {
        std::lock_guard g(view->mtx);
        const IecPoint* p = view->iecPoints.find(ioa);
        if (!p) return false;
        out = p->value;
        q = p->quality;
        return true;
    }
};

static void testIec101EndToEnd() {
    std::printf("Движок: МЭК 101 — сброс канала, общий опрос, классы 1 и 2\n");

    Iec101Rig r(12501);
    CHECK(r.startBoth(), "обе станции запустились");

    iec::Value v;
    uint8_t q = 0;
    CHECK(waitFor([&] { return r.viewValue(100, v, q); }, 10000),
          "точки появились после общего опроса");
    if (v.kind == iec::Value::V_SINGLE) CHECK(v.i == 1, "реле включено: %d", v.i);
    CHECK(waitFor([&] {
        iec::Value m; uint8_t mq = 0;
        return r.viewValue(1000, m, mq) && m.i == 4321;
    }, 6000), "измерение дошло целым");

    // Событие: меняем значение на станции. Станция молчать не может — но и
    // говорить без спроса тоже: она поднимет ACD, а пункт управления запросит
    // класс 1. Проверяем, что это произошло.
    {
        std::lock_guard g(r.dev->mtx);
        r.dev->holding.set(10, 777);
        r.dev->noteLocalWrite(TBL_HOLDING, 10, 1);
    }
    CHECK(waitFor([&] {
        iec::Value m; uint8_t mq = 0;
        return r.viewValue(1000, m, mq) && m.i == 777;
    }, 8000), "изменение доставлено классом 1");

    // Уставка из окна пункта управления: уходит данными пользователя, а
    // подтверждение приходит классом 1.
    {
        ProtoCommand c;
        c.kind = PCMD_IEC_COMMAND;
        c.commonAddress = 1;
        c.ioa = 1000;
        c.type = iec::C_SE_NB_1;
        c.intValue = 555;
        std::string err;
        const int id = r.engine.queueCommand(r.masterLink, c, err);
        CHECK(id > 0, "уставка поставлена: %s", err.c_str());
        ProtoCommand st;
        CHECK(waitCommand(r.engine, r.masterLink, id, st) && st.state == PCS_OK,
              "уставка по 101 подтверждена: %s", st.result.c_str());
        std::lock_guard g(r.dev->mtx);
        CHECK(r.dev->holding.get(10) == 555, "в регистре 555, а не %u",
              unsigned(r.dev->holding.get(10)));
    }

    // В мониторе должны быть кадры FT1.2, названные словами.
    bool sawReset = false, sawClass = false, sawData = false;
    const size_t n = r.proj.traffic.size();
    for (size_t i = 0; i < n; ++i) {
        TrafficEntry e;
        if (!r.proj.traffic.at(i, e)) continue;
        const std::string note = e.note;
        if (note.find("сброс канала") != std::string::npos) sawReset = true;
        if (note.find("запрос класса") != std::string::npos) sawClass = true;
        if (note.find("M_ME_NB_1") != std::string::npos) sawData = true;
    }
    CHECK(sawReset, "сброс канала виден в мониторе");
    CHECK(sawClass, "опрос классов виден");
    CHECK(sawData, "расшифровка ASDU на месте");

    r.engine.stopAll();
    waitMs(300);
}


// ------------------------------------------------- Виртуальная сеть MB+ ----
// Это единственный способ прогнать канал Modbus Plus целиком, не имея платы:
// два канала одной программы находят друг друга по маршруту и обмениваются
// сообщениями. Проверяется весь мой код — разбор маршрута, подбор пути, сессии
// мастера и слейва на канале сообщений. Вызовы netlib.dll здесь не участвуют:
// их подтвердит только живой адаптер.
struct MbpRig {
    Project proj;
    Engine  engine{proj};
    int     slaveLink = 0, masterLink = 0;
    SlaveDevice* dev = nullptr;

    MbpRig(uint16_t port, uint8_t node, uint8_t path, const char* route) {
        Project::Edit edit(proj);

        proj.addDefaultLink();
        LinkConfig& sl = proj.links.back();
        slaveLink = sl.id;
        sl.name = "MB+ слейв";
        sl.kind = LINK_MBPLUS;
        sl.role = ROLE_SLAVE;
        sl.mbplus.adapter     = kMbPlusVirtualAdapter;
        sl.mbplus.netPort     = port;
        sl.mbplus.virtualNode = node;
        sl.mbplus.slavePath   = path;
        sl.mbplus.unitId      = 7;

        proj.addDefaultDevice(slaveLink);
        dev = proj.devices.back().get();
        dev->unitId = 7;              // совпадает с подписью канала
        for (int i = 0; i < 64; ++i) dev->holding.set(uint16_t(i), uint16_t(3000 + i));
        dev->defineBlock(TBL_HOLDING, 0, 64);
        for (int i = 0; i < 16; ++i) dev->coil.set(uint16_t(i), (i % 3) == 0);
        dev->defineBlock(TBL_COIL, 0, 16);

        proj.addDefaultLink();
        LinkConfig& ml = proj.links.back();
        masterLink = ml.id;
        ml.name = "MB+ мастер";
        ml.kind = LINK_MBPLUS;
        ml.role = ROLE_MASTER;
        ml.mbplus.adapter = kMbPlusVirtualAdapter;
        ml.mbplus.netPort = port;
        ml.mbplus.unitId  = 7;
        std::string err;
        mbPlusRouteParse(route, ml.mbplus.route, err);
        ml.responseTimeoutMs = 1500;
        ml.reconnectMs = 300;
    }

    int addPoll(uint8_t fc, uint16_t addr, uint16_t qty, uint32_t periodMs = 40) {
        Project::Edit edit(proj);
        proj.addDefaultPoll(masterLink);
        PollDef& p = proj.polls.back();
        p.unitId = 7;
        p.fc = fc;
        p.address = addr;
        p.quantity = qty;
        p.periodMs = periodMs;
        return p.id;
    }
    PollState& state(int id) { return *proj.pollStates[size_t(proj.pollIndexById(id))]; }

    bool startBoth() {
        std::string err;
        if (!engine.startLink(slaveLink, err)) { std::printf("  слейв: %s\n", err.c_str()); return false; }
        waitMs(300);          // дать сети подняться и занять путь
        if (!engine.startLink(masterLink, err)) { std::printf("  мастер: %s\n", err.c_str()); return false; }
        return true;
    }
};

static void testMbPlusVirtual() {
    std::printf("Движок: виртуальная сеть Modbus Plus\n");

    // Маршрут «5» — узел 5, путь слейва 1 по умолчанию.
    MbpRig r(15611, 5, 1, "5");
    const int pHold = r.addPoll(FC_READ_HOLDING, 0, 20);
    const int pCoil = r.addPoll(FC_READ_COILS, 0, 16);
    CHECK(r.startBoth(), "каналы виртуальной сети запустились без платы");

    const bool okHold = waitFor([&] {
        std::lock_guard g(r.state(pHold).mtx);
        return r.state(pHold).valid && r.state(pHold).regs.size() == 20;
    }, 4000);
    if (!okHold) {
        std::lock_guard g(r.state(pHold).mtx);
        std::printf("  опрос: tx=%llu rx=%llu errs=%llu timeouts=%llu last=«%s»; мастер: %s; слейв: %s\n",
                    (unsigned long long)r.state(pHold).tx, (unsigned long long)r.state(pHold).rx,
                    (unsigned long long)r.state(pHold).errs,
                    (unsigned long long)r.state(pHold).timeouts,
                    r.state(pHold).lastError.c_str(),
                    r.proj.statsFor(r.masterLink).getStatus().c_str(),
                    r.proj.statsFor(r.slaveLink).getStatus().c_str());
    }
    CHECK(okHold, "опрос регистров прошёл по виртуальной сети");
    if (okHold) {
        std::lock_guard g(r.state(pHold).mtx);
        CHECK(r.state(pHold).regs[0] == 3000 && r.state(pHold).regs[19] == 3019,
              "значения дошли целыми: %u…%u", unsigned(r.state(pHold).regs[0]),
              unsigned(r.state(pHold).regs[19]));
        CHECK(r.state(pHold).quality.good(), "качество хорошее");
    }

    CHECK(waitFor([&] {
        std::lock_guard g(r.state(pCoil).mtx);
        return r.state(pCoil).valid && r.state(pCoil).bits.size() == 16;
    }, 3000), "опрос битов прошёл");
    {
        std::lock_guard g(r.state(pCoil).mtx);
        if (r.state(pCoil).bits.size() == 16) {
            CHECK(r.state(pCoil).bits[0] == 1 && r.state(pCoil).bits[1] == 0 &&
                  r.state(pCoil).bits[3] == 1, "биты дошли верно");
        }
    }

    // Обмен без обрамления: в мониторе кадр должен начинаться с кода функции и
    // нести признак TF_RAW_PDU.
    bool sawRaw = false, sawFc = false;
    const size_t n = r.proj.traffic.size();
    for (size_t i = 0; i < n; ++i) {
        TrafficEntry e;
        if (!r.proj.traffic.at(i, e)) continue;
        if (e.dir != DIR_TX && e.dir != DIR_RX) continue;
        if (e.flags & TF_RAW_PDU) sawRaw = true;
        if (e.len >= 1 && e.data[0] == FC_READ_HOLDING) sawFc = true;
    }
    CHECK(sawRaw, "записи монитора помечены как голый PDU");
    CHECK(sawFc, "кадр начинается с кода функции, а не с адреса");

    r.engine.stopAll();
    waitMs(300);
}

// Предел канала «регистров в запросе» (у ABB Advant по Modbus Plus — 15):
// длинное чтение уходит частями по формату опроса, значения собираются в один
// ответ; запись длиннее предела не отправляется.
static void testSplitReadsByLimit() {
    std::printf("Движок: чтение частями при пределе регистров в запросе\n");

    MbpRig r(15641, 5, 1, "5");
    {
        Project::Edit edit(r.proj);
        r.proj.findLink(r.masterLink)->maxRegsPerRequest = 15;
    }
    const int pFloat = r.addPoll(FC_READ_HOLDING, 0, 40);     // float: части 14 + 14 + 12
    const int pWord  = r.addPoll(FC_READ_HOLDING, 1, 20);     // uint16: 15 + 5
    {
        Project::Edit edit(r.proj);
        r.proj.polls[size_t(r.proj.pollIndexById(pFloat))].format = FMT_FLOAT;
    }
    CHECK(r.startBoth(), "каналы запустились");

    auto full = [&](int id, size_t n) {
        return waitFor([&] {
            std::lock_guard g(r.state(id).mtx);
            return r.state(id).valid && r.state(id).regs.size() == n;
        }, 4000);
    };
    CHECK(full(pFloat, 40), "опрос float на 40 регистров собран целиком");
    CHECK(full(pWord, 20), "опрос uint16 на 20 регистров собран целиком");
    {
        std::lock_guard g(r.state(pFloat).mtx);
        const auto& v = r.state(pFloat).regs;
        bool same = v.size() == 40;
        for (size_t i = 0; same && i < v.size(); ++i) same = v[i] == 3000 + i;
        CHECK(same, "значения float-опроса на своих местах");
    }
    {
        std::lock_guard g(r.state(pWord).mtx);
        const auto& v = r.state(pWord).regs;
        CHECK(v.size() == 20 && v[0] == 3001 && v[19] == 3020, "значения uint16-опроса на своих местах");
    }

    // Что ушло в линию: ни одного запроса чтения длиннее 15 регистров; части
    // float-опроса начинаются на 0, 14, 28 — значение не разрезано.
    bool over = false, at14 = false, at28 = false, at16 = false;
    const size_t n = r.proj.traffic.size();
    for (size_t i = 0; i < n; ++i) {
        TrafficEntry e;
        if (!r.proj.traffic.at(i, e) || e.dir != DIR_TX || e.len < 5) continue;
        if (e.linkId != r.masterLink || e.data[0] != FC_READ_HOLDING) continue;   // запросы мастера
        const unsigned a = rd16(e.data + 1), q = rd16(e.data + 3);
        if (q > 15) over = true;
        if (a == 14 && q == 14) at14 = true;
        if (a == 28 && q == 12) at28 = true;
        if (a == 16 && q == 5)  at16 = true;
    }
    CHECK(!over, "в линию не ушло ни одного запроса длиннее 15 регистров");
    CHECK(at14 && at28, "части float-опроса: 14 с адреса 14, 12 с адреса 28");
    CHECK(at16, "остаток uint16-опроса: 5 регистров с адреса 16");

    // Запись длиннее предела не отправляется.
    auto w = std::make_shared<WriteRequest>();
    w->linkId = r.masterLink;
    w->unitId = 7;
    w->fc = FC_WRITE_MULTI_REGS;
    w->address = 0;
    w->quantity = 20;
    w->regs.assign(20, 1);
    r.engine.queueWrite(r.masterLink, w);
    CHECK(waitFor([&] { return w->state.load() != 0; }, 3000), "длинная запись завершилась");
    CHECK(w->state.load() == 2 && w->error.find("предела") != std::string::npos,
          "запись 20 регистров отклонена до отправки (%s)", w->error.c_str());
    CHECK(r.dev->holding.get(5) == 3005, "в устройстве ничего не записано");

    r.engine.stopAll();
    waitMs(300);
}

static void testMbPlusVirtualRouting() {
    std::printf("Движок: виртуальная сеть — маршруты и занятые пути\n");

    // Слейв на узле 9, путь 3. Мастер с маршрутом «9.3» должен его найти.
    {
        MbpRig r(15612, 9, 3, "9.3");
        const int p = r.addPoll(FC_READ_HOLDING, 0, 4);
        CHECK(r.startBoth(), "канал с маршрутом «9.3» запустился");
        CHECK(waitFor([&] {
            std::lock_guard g(r.state(p).mtx);
            return r.state(p).valid && r.state(p).regs.size() == 4;
        }, 3000), "маршрут «узел.путь» доводит до слейва");
        r.engine.stopAll();
        waitMs(300);
    }

    // Тот же слейв, но мастер стучится не туда: ответа быть не должно, и это
    // обычный тайм-аут, а не сбой канала — как и в живой сети.
    {
        MbpRig r(15613, 9, 3, "11");
        const int p = r.addPoll(FC_READ_HOLDING, 0, 4);
        CHECK(r.startBoth(), "канал с неверным маршрутом всё равно запустился");
        CHECK(waitFor([&] {
            std::lock_guard g(r.state(p).mtx);
            return !r.state(p).quality.good();
        }, 3000), "молчащий узел даёт тайм-аут, а не ошибку связи");
        {
            std::lock_guard g(r.state(p).mtx);
            CHECK(!r.state(p).valid, "значений не появилось");
        }
        r.engine.stopAll();
        waitMs(300);
    }

    // Один и тот же путь двумя каналами занять нельзя — ровно как на плате,
    // где путь занимает одна программа. Проверяем через сами каналы: сеть одна
    // на всех, и ограничение должно действовать на всю сеть, а не на программу.
    {
        MbPlusConfig a;
        a.adapter     = kMbPlusVirtualAdapter;
        a.netPort     = 15614;
        a.virtualNode = 12;
        a.slavePath   = 4;
        MbPlusVirtualChannel first, second;
        std::string err;
        CHECK(first.openPath(a, ROLE_SLAVE, err), "первый занял путь: %s", err.c_str());
        err.clear();
        CHECK(!second.openPath(a, ROLE_SLAVE, err), "второй получил отказ");
        CHECK(err.find("занят") != std::string::npos,
              "отказ объясняет причину: «%s»", err.c_str());

        // Путь данных и путь программы независимы — как и на настоящей плате.
        MbPlusConfig b = a;
        b.programPath = true;
        MbPlusVirtualChannel third;
        err.clear();
        CHECK(third.openPath(b, ROLE_SLAVE, err), "путь программы свободен: %s", err.c_str());

        first.close();
        third.close();
        waitMs(200);
    }

    // Мостов в виртуальной сети нет, и об этом говорится прямо — до запуска
    // обмена, а не тайм-аутами потом.
    {
        MbPlusConfig m;
        m.adapter = kMbPlusVirtualAdapter;
        m.netPort = 15615;
        std::string err;
        CHECK(mbPlusRouteParse("5.42.17", m.route, err), "длинный маршрут разобран");
        MbPlusVirtualChannel ch;
        err.clear();
        CHECK(!ch.openPath(m, ROLE_MASTER, err), "длинный маршрут в виртуальной сети отвергнут");
        CHECK(err.find("Мостов") != std::string::npos,
              "причина названа: «%s»", err.c_str());
    }
}


// ------------------------------------------------------------ M-Bus ----------
// Эмулятор счётчиков и мастер в одной программе, по TCP (так устроены
// прозрачные шлюзы M-Bus ↔ Ethernet). Проверяется весь разговор: опрос по
// первичному адресу, выбор по вторичному, чтение нескольких телеграмм подряд,
// поиск приборов на линии, запись данных командой SND_UD и смена адреса.
struct MbusRig {
    Project proj;
    Engine  engine{proj};
    int     slaveLink = 0, masterLink = 0;
    SlaveDevice* heat = nullptr;      // эмулируемый теплосчётчик, адрес 5
    SlaveDevice* water = nullptr;     // водосчётчик, адрес 6
    SlaveDevice* readHeat = nullptr;  // у мастера: читаем по первичному
    SlaveDevice* readWater = nullptr; // у мастера: читаем по вторичному
    size_t heatRecords = 0;

    explicit MbusRig(uint16_t port) {
        Project::Edit edit(proj);
        proj.links.clear();

        proj.addDefaultLink();
        LinkConfig& sl = proj.links.back();
        slaveLink = sl.id;
        sl.name = "Счётчики M-Bus";
        sl.kind = LINK_TCP_SERVER;
        sl.role = ROLE_SLAVE;
        sl.protocol = PROTO_MBUS;
        sl.net.host = "127.0.0.1";
        sl.net.port = port;

        proj.addDefaultDevice(slaveLink);
        heat = proj.devices.back().get();
        heat->unitId = 5;
        heat->mbus.id = 11112222;
        heat->mbus.man = "KAM";
        mbusApplyTemplate(0, heat->mbus, heat->mbusRecords);
        heat->defineBlock(TBL_HOLDING, 0, 16);
        heat->holding.set(0, 12345);
        {
            MbusRecord r;
            r.name = "Энергия из регистра";
            r.vif = 0x03;
            r.dataCode = mbus::DC_INT32;
            r.storage = 2;
            r.acceptWrite = true;
            r.bind.enabled = true;
            r.bind.table = TBL_HOLDING;
            r.bind.address = 0;
            r.bind.scale = 0.1;
            heat->mbusRecords.add(r);
        }
        // Сорок лишних записей — чтобы ответ не влез в одну телеграмму.
        for (int i = 0; i < 40; ++i) {
            MbusRecord r;
            r.vif = 0x13;
            r.dataCode = mbus::DC_INT32;
            r.storage = uint32_t(10 + i);
            r.value = 100.0 + i;
            heat->mbusRecords.add(r);
        }
        heatRecords = heat->mbusRecords.size();

        proj.addDefaultDevice(slaveLink);
        water = proj.devices.back().get();
        water->unitId = 6;
        water->mbus.id = 11113333;
        water->mbus.man = "MBV";
        mbusApplyTemplate(1, water->mbus, water->mbusRecords);

        proj.addDefaultLink();
        LinkConfig& ml = proj.links.back();
        masterLink = ml.id;
        ml.name = "Опрос M-Bus";
        ml.kind = LINK_TCP_CLIENT;
        ml.role = ROLE_MASTER;
        ml.protocol = PROTO_MBUS;
        ml.net.host = "127.0.0.1";
        ml.net.port = port;
        ml.reconnectMs = 300;
        ml.responseTimeoutMs = 250;
        ml.retries = 0;
        ml.mbus.pollMs = 300;

        proj.addDefaultDevice(masterLink);
        readHeat = proj.devices.back().get();
        readHeat->unitId = 5;
        readHeat->name = "Теплосчётчик (читаем)";

        proj.addDefaultDevice(masterLink);
        readWater = proj.devices.back().get();
        readWater->unitId = 0;
        readWater->mbus.secondary = true;
        readWater->mbus.id = 11113333;
        readWater->mbus.man = "";          // любой изготовитель
        readWater->mbus.version = 0xFF;
        readWater->mbus.medium = 0xFF;
    }

    bool startBoth() {
        std::string err;
        if (!engine.startLink(slaveLink, err)) { std::printf("  приборы: %s\n", err.c_str()); return false; }
        waitMs(200);
        if (!engine.startLink(masterLink, err)) { std::printf("  мастер: %s\n", err.c_str()); return false; }
        return true;
    }

    // Значение n-й записи мастера с этим VIF и архивом, если она пришла.
    bool masterValue(SlaveDevice* d, uint8_t vif, uint32_t storage, double& v) {
        std::lock_guard g(d->mtx);
        for (const MbusRecord& r : d->mbusRecords.all()) {
            if (r.vif == vif && r.storage == storage && r.fresh) { v = r.value; return true; }
        }
        return false;
    }
    size_t masterCount(SlaveDevice* d) {
        std::lock_guard g(d->mtx);
        return d->mbusRecords.size();
    }
};

// Кадр M-Bus «руками» — для команд, которые мастер из интерфейса не шлёт.
static bool mbusExchange(Socket& s, const uint8_t* frame, int n, iec::Ft12Frame& reply,
                         iec::Ft12Assembler& as, uint32_t timeoutMs = 2000) {
    if (!s.sendAll(frame, n)) return false;
    const uint64_t deadline = nowMillis() + timeoutMs;
    uint8_t rx[512];
    while (nowMillis() < deadline) {
        std::string note;
        if (as.next(reply, note)) return true;
        const int got = s.recvSome(rx, int(sizeof(rx)), 100);
        if (got > 0) as.push(rx, size_t(got));
    }
    return false;
}

static void testMbusEndToEnd() {
    std::printf("Движок: M-Bus — опрос, вторичный адрес, несколько телеграмм\n");
    MbusRig r(12611);
    CHECK(r.startBoth(), "приборы и мастер запустились");

    double v = 0;
    CHECK(waitFor([&] { return r.masterValue(r.readHeat, 0x03, 2, v); }, 8000),
          "теплосчётчик прочитан по первичному адресу");
    CHECK(std::fabs(v - 1234.5) < 1e-6, "энергия из регистра: 12345 × 0.1 = 1234.5 кВт·ч, а не %g", v);
    CHECK(waitFor([&] { return r.masterCount(r.readHeat) == r.heatRecords; }, 8000),
          "прочитаны все %u записей — все телеграммы, а не только первая (%u)",
          unsigned(r.heatRecords), unsigned(r.masterCount(r.readHeat)));
    CHECK(r.masterValue(r.readHeat, 0x13, 49, v) && std::fabs(v - 139.0) < 1e-9,
          "последняя запись из второй телеграммы: %g", v);

    CHECK(waitFor([&] { return r.masterValue(r.readWater, 0x13, 0, v); }, 8000),
          "водосчётчик прочитан по вторичному адресу");
    CHECK(std::fabs(v - 123.456) < 1e-9, "объём 123.456 м³, а не %g", v);
    {
        std::lock_guard g(r.readWater->mtx);
        CHECK(r.readWater->mbus.lastValid && r.readWater->mbus.last.id == 11113333 &&
                  mbus::manDecode(r.readWater->mbus.last.man) == "MBV",
              "заголовок ответа сохранён: № и изготовитель");
    }

    // Меняем регистр у эмулятора — мастер видит новое значение сам.
    {
        std::lock_guard g(r.heat->mtx);
        r.heat->holding.set(0, 20000);
    }
    CHECK(waitFor([&] { return r.masterValue(r.readHeat, 0x03, 2, v) && std::fabs(v - 2000.0) < 1e-6; },
                  6000), "изменение регистра дошло: %g", v);

    bool sawMore = false, sawSelect = false, sawPart2 = false;
    const size_t n = r.proj.traffic.size();
    for (size_t i = 0; i < n; ++i) {
        TrafficEntry e;
        if (!r.proj.traffic.at(i, e)) continue;
        const std::string note = e.note;
        if (note.find("будет ещё телеграмма") != std::string::npos) sawMore = true;
        if (note.find("выбор № 11113333") != std::string::npos) sawSelect = true;
        if (note.find("телеграмма 2 из 2") != std::string::npos) sawPart2 = true;
    }
    CHECK(sawMore, "в мониторе видно «будет ещё телеграмма»");
    CHECK(sawPart2, "и вторая телеграмма");
    CHECK(sawSelect, "выбор по вторичному адресу виден словами");

    // ---- Поиск приборов перебором вторичных адресов. Оба номера начинаются
    // с 1111 — поиск обязан пройти через столкновения и различить их.
    std::string err;
    CHECK(r.engine.mbusScanStart(r.masterLink, MBSCAN_SECONDARY, err), "поиск начат: %s", err.c_str());
    Engine::MbusScanSnapshot snap;
    CHECK(waitFor([&] { r.engine.mbusScanSnapshot(r.masterLink, snap); return snap.done; }, 60000),
          "поиск закончился: %s", snap.progress.c_str());
    bool f1 = false, f2 = false;
    for (const MbusFound& f : snap.found) {
        if (f.id == 11112222 && f.primary == 5) f1 = true;
        if (f.id == 11113333 && f.primary == 6) f2 = true;
    }
    CHECK(snap.found.size() == 2 && f1 && f2, "найдены оба прибора с их первичными адресами (найдено %u)",
          unsigned(snap.found.size()));

    // ---- SND_UD: запись данных и смена адреса — отдельным клиентом.
    Socket s;
    NetConfig nc;
    nc.host = "127.0.0.1";
    nc.port = 12611;
    CHECK(tcpConnect(s, nc, err), "клиент подключился: %s", err.c_str());
    iec::Ft12Assembler as;
    as.setAddressSize(1);
    iec::Ft12Frame f;
    uint8_t frame[64];

    // 5000 кВт·ч с шагом 1 Вт·ч в архив 2 — в регистр должно лечь 50000.
    mbus::Record w;
    w.vif = 0x03;
    w.dataCode = mbus::DC_INT32;
    w.storage = 2;
    mbus::encodeNumber(w.dataCode, 5000000, w.data, err);
    std::vector<uint8_t> ud{mbus::CI_DATA_SEND};
    mbus::encodeRecord(w, ud, err);
    int fl = iec::ft12BuildVariable(mbus::C_SND_UD, 5, 1, ud.data(), ud.size(), frame, sizeof(frame));
    CHECK(mbusExchange(s, frame, fl, f, as) && f.kind == iec::Ft12Frame::K_SINGLE,
          "SND_UD подтверждён E5");
    {
        std::lock_guard g(r.heat->mtx);
        CHECK(r.heat->holding.get(0) == 50000, "в регистре 50000, а не %u",
              unsigned(r.heat->holding.get(0)));
    }

    // Та же посылка с тем же FCB — это повтор после потерянного E5: прибор
    // подтверждает, но второй раз не применяет.
    {
        std::lock_guard g(r.heat->mtx);
        r.heat->holding.set(0, 1);
    }
    CHECK(mbusExchange(s, frame, fl, f, as) && f.kind == iec::Ft12Frame::K_SINGLE,
          "повтор SND_UD подтверждён");
    {
        std::lock_guard g(r.heat->mtx);
        CHECK(r.heat->holding.get(0) == 1, "повтор не применён второй раз (%u)",
              unsigned(r.heat->holding.get(0)));
    }

    // Запись только для чтения не меняется, но кадр всё равно подтверждён.
    mbus::Record ro;
    ro.vif = 0x13;
    ro.dataCode = mbus::DC_INT32;
    mbus::encodeNumber(ro.dataCode, 1, ro.data, err);
    std::vector<uint8_t> ud2{mbus::CI_DATA_SEND};
    mbus::encodeRecord(ro, ud2, err);
    fl = iec::ft12BuildVariable(mbus::C_SND_UD | mbus::C_FCB, 6, 1, ud2.data(), ud2.size(), frame,
                                sizeof(frame));
    CHECK(mbusExchange(s, frame, fl, f, as) && f.kind == iec::Ft12Frame::K_SINGLE, "E5 и на запрет");
    {
        std::lock_guard g(r.water->mtx);
        CHECK(std::fabs(r.water->mbusRecords.at(0).value - 123.456) < 1e-9, "объём не тронут");
    }

    // Смена первичного адреса водосчётчика: 6 → 9 (DIF 01, VIF 7A).
    const uint8_t addr[] = {mbus::CI_DATA_SEND, 0x01, 0x7A, 0x09};
    fl = iec::ft12BuildVariable(mbus::C_SND_UD, 6, 1, addr, sizeof(addr), frame, sizeof(frame));
    CHECK(mbusExchange(s, frame, fl, f, as) && f.kind == iec::Ft12Frame::K_SINGLE, "смена адреса подтверждена");
    CHECK(r.water->unitId == 9, "адрес стал 9, а не %u", unsigned(r.water->unitId));
    fl = iec::ft12BuildFixed(mbus::C_REQ_UD2, 9, 1, frame, sizeof(frame));
    CHECK(mbusExchange(s, frame, fl, f, as) && f.kind == iec::Ft12Frame::K_VARIABLE && f.address == 9,
          "по новому адресу прибор отвечает");
    fl = iec::ft12BuildFixed(mbus::C_REQ_UD2, 6, 1, frame, sizeof(frame));
    CHECK(!mbusExchange(s, frame, fl, f, as, 600), "по старому — молчит");

    // Смена скорости не поддержана — прибор молчит, а не делает вид.
    const uint8_t baud[] = {0xBB};
    fl = iec::ft12BuildVariable(mbus::C_SND_UD, 5, 1, baud, sizeof(baud), frame, sizeof(frame));
    CHECK(!mbusExchange(s, frame, fl, f, as, 600), "на смену скорости ответа нет");

    s.close();

    // ---- Команды из окна мастера: запись значения и смена адреса.
    {
        size_t recIdx = 0;
        bool found = false;
        {
            std::lock_guard g(r.readHeat->mtx);
            for (size_t i = 0; i < r.readHeat->mbusRecords.size(); ++i) {
                const MbusRecord& x = r.readHeat->mbusRecords.at(i);
                if (x.vif == 0x03 && x.storage == 2) { recIdx = i; found = true; }
            }
        }
        CHECK(found, "у мастера есть запись энергии из архива 2");
        ProtoCommand c;
        c.kind = PCMD_MBUS_WRITE;
        c.deviceId = r.readHeat->id;
        c.record = recIdx;
        c.value = 3000.0;          // кВт·ч
        std::string err2;
        int id = r.engine.queueCommand(r.masterLink, c, err2);
        CHECK(id > 0, "запись поставлена: %s", err2.c_str());
        ProtoCommand st;
        CHECK(waitCommand(r.engine, r.masterLink, id, st) && st.state == PCS_OK,
              "запись подтверждена: %s", st.result.c_str());
        {
            std::lock_guard g(r.heat->mtx);
            CHECK(r.heat->holding.get(0) == 30000, "в регистре прибора 30000, а не %u",
                  unsigned(r.heat->holding.get(0)));
        }

        c = ProtoCommand();
        c.kind = PCMD_MBUS_SET_ADDRESS;
        c.deviceId = r.readHeat->id;
        c.newAddress = 8;
        id = r.engine.queueCommand(r.masterLink, c, err2);
        CHECK(waitCommand(r.engine, r.masterLink, id, st) && st.state == PCS_OK,
              "смена адреса подтверждена: %s", st.result.c_str());
        CHECK(r.heat->unitId == 8 && r.readHeat->unitId == 8,
              "адрес 8 и у прибора, и у мастера (%u, %u)", unsigned(r.heat->unitId),
              unsigned(r.readHeat->unitId));
        // Снимаем свежесть и ждём нового чтения — уже по адресу 8.
        {
            std::lock_guard g(r.readHeat->mtx);
            for (MbusRecord& x : r.readHeat->mbusRecords.all()) x.fresh = false;
        }
        double v2 = 0;
        CHECK(waitFor([&] { return r.masterValue(r.readHeat, 0x03, 2, v2); }, 8000),
              "по новому адресу прибор читается");

        // Несуществующая запись — отказ сразу, линия не занимается.
        c = ProtoCommand();
        c.kind = PCMD_MBUS_WRITE;
        c.deviceId = r.readHeat->id;
        c.record = 999;
        id = r.engine.queueCommand(r.masterLink, c, err2);
        CHECK(waitCommand(r.engine, r.masterLink, id, st) && st.state == PCS_FAILED,
              "запись в несуществующую запись отвергнута: %s", st.result.c_str());
    }
    r.engine.stopAll();
    waitMs(300);
}


// ================================================================ BACnet/IP ==
struct BacRig {
    Project proj;
    Engine  engine{proj};
    int     serverLink = 0, clientLink = 0;
    SlaveDevice* server = nullptr;
    SlaveDevice* client = nullptr;
    uint16_t sport, cport;

    BacRig(uint16_t sp, uint16_t cp) : sport(sp), cport(cp) {
        Project::Edit edit(proj);
        proj.links.clear();

        proj.addDefaultLink();
        LinkConfig& sl = proj.links.back();
        serverLink = sl.id;
        sl.name = "Прибор BACnet";
        sl.kind = LINK_UDP;
        sl.role = ROLE_SLAVE;
        sl.protocol = PROTO_BACNET;
        sl.net.host = "127.0.0.1";
        sl.net.port = sp;
        sl.bacnet.broadcast = "127.0.0.1";
        sl.bacnet.broadcastPort = cp;

        proj.addDefaultDevice(serverLink);
        server = proj.devices.back().get();
        server->name = "Вентустановка";
        server->bacnet.instance = 4321;
        bacApplyTemplate(0, server->bacObjects);
        server->defineBlock(TBL_HOLDING, 0, 16);
        server->holding.set(0, 215);                 // 21.5 °C
        {
            BacObject& ai = server->bacObjects.at(0);   // AI 1 — T притока
            ai.bind.enabled = true;
            ai.bind.table = TBL_HOLDING;
            ai.bind.address = 0;
            ai.bind.scale = 0.1;
            ai.covIncrement = 0.5f;
        }

        proj.addDefaultLink();
        LinkConfig& cl = proj.links.back();
        clientLink = cl.id;
        cl.name = "Клиент BACnet";
        cl.kind = LINK_UDP;
        cl.role = ROLE_MASTER;
        cl.protocol = PROTO_BACNET;
        cl.net.host = "127.0.0.1";
        cl.net.port = cp;
        cl.bacnet.broadcast = "127.0.0.1";
        cl.bacnet.broadcastPort = sp;
        cl.bacnet.pollMs = 20000;                    // редко: изменения — по COV
        cl.bacnet.useCov = true;
        cl.bacnet.covLifetimeS = 60;
        cl.responseTimeoutMs = 400;
        cl.retries = 0;

        proj.addDefaultDevice(clientLink);
        client = proj.devices.back().get();
        client->name = "Вентустановка (читаем)";
        client->bacnet.instance = 4321;              // адрес узнаем по Who-Is
    }

    bool startBoth() {
        std::string err;
        if (!engine.startLink(serverLink, err)) { std::printf("  прибор: %s\n", err.c_str()); return false; }
        waitMs(150);
        if (!engine.startLink(clientLink, err)) { std::printf("  клиент: %s\n", err.c_str()); return false; }
        return true;
    }

    bool clientValue(uint16_t type, uint32_t inst, double& v) {
        std::lock_guard g(client->mtx);
        const int i = client->bacObjects.find(type, inst);
        if (i < 0 || !client->bacObjects.at(size_t(i)).fresh) return false;
        v = client->bacObjects.at(size_t(i)).value;
        return true;
    }
};

// Посылка «руками» прямо на порт прибора и ответ на неё.
static bool bacExchange(UdpSocket& u, uint16_t port, const bac::Bytes& apdu, bac::Apdu& reply,
                        bac::Bytes& keep, uint32_t timeoutMs = 1500) {
    bac::Npdu n;
    n.expectReply = true;
    bac::Bytes np;
    bac::buildNpdu(np, n);
    np.insert(np.end(), apdu.begin(), apdu.end());
    const bac::Bytes pkt = bac::buildBvll(bac::BVLC_ORIGINAL_UNICAST, np);
    NetPeer to{0x7F000001u, port};
    if (u.sendTo(pkt.data(), int(pkt.size()), to) < 0) return false;
    const uint64_t deadline = nowMillis() + timeoutMs;
    uint8_t rx[1600];
    while (nowMillis() < deadline) {
        NetPeer from;
        const int got = u.recvFrom(rx, sizeof(rx), 100, from);
        if (got <= 0) continue;
        uint8_t func;
        size_t off, aoff;
        uint32_t fip;
        uint16_t fport;
        bac::Npdu rn;
        if (!bac::parseBvll(rx, size_t(got), func, off, fip, fport)) continue;
        if (!bac::parseNpdu(rx + off, size_t(got) - off, rn, aoff)) continue;
        keep.assign(rx + off + aoff, rx + got);
        if (!bac::parseApdu(keep.data(), keep.size(), reply)) continue;
        if (reply.type == bac::PDU_UNCONFIRMED) continue;   // I-Am и прочее — мимо
        return true;
    }
    return false;
}

static void testBacnetEndToEnd() {
    std::printf("Движок: BACnet/IP — поиск, список объектов, опрос, COV, запись\n");
    BacRig r(12701, 12702);
    CHECK(r.startBoth(), "прибор и клиент запустились");

    size_t serverCount;
    {
        std::lock_guard g(r.server->mtx);
        serverCount = r.server->bacObjects.size();
    }
    CHECK(waitFor([&] {
        std::lock_guard g(r.client->mtx);
        return r.client->bacObjects.size() == serverCount;
    }, 8000), "клиент прочитал список объектов (%u)", unsigned(serverCount));
    // Список объектов и их свойства читаются разными запросами: имя и подписи
    // состояний приходят чуть позже самого списка. Ждём их, а не проверяем
    // сразу — иначе тест зависит от того, успел ли клиент между двумя строками.
    waitFor([&] {
        std::lock_guard g(r.client->mtx);
        const int i = r.client->bacObjects.find(bac::OT_MULTISTATE_VALUE, 1);
        return i >= 0 && r.client->bacObjects.at(size_t(i)).stateText.size() == 3;
    }, 8000);
    {
        std::lock_guard g(r.client->mtx);
        CHECK(r.client->bacnet.ip == "127.0.0.1" && r.client->bacnet.port == r.sport,
              "адрес прибора узнан по I-Am: %s:%u", r.client->bacnet.ip.c_str(), unsigned(r.client->bacnet.port));
        const int i = r.client->bacObjects.find(bac::OT_MULTISTATE_VALUE, 1);
        CHECK(i >= 0, "MSV 1 есть у клиента");
        if (i >= 0) {
            const BacObject& o = r.client->bacObjects.at(size_t(i));
            CHECK(o.name == "Режим" && o.states == 3 && o.stateText.size() == 3 && o.stateText[1] == "Ручной",
                  "имя и подписи состояний прочитаны: %s", o.name.c_str());
        }
        const int a = r.client->bacObjects.find(bac::OT_ANALOG_INPUT, 1);
        CHECK(a >= 0 && r.client->bacObjects.at(size_t(a)).units == 62, "единицы °C прочитаны");
    }
    double v = 0;
    CHECK(waitFor([&] { return r.clientValue(bac::OT_ANALOG_INPUT, 1, v); }, 5000) &&
          std::fabs(v - 21.5) < 1e-4, "AI 1 из регистра: %.3f", v);

    // COV: регистр поменялся — клиент узнаёт без опроса (опрос раз в 20 с).
    {
        std::lock_guard g(r.server->mtx);
        r.server->holding.set(0, 250);
    }
    CHECK(waitFor([&] { return r.clientValue(bac::OT_ANALOG_INPUT, 1, v) && std::fabs(v - 25.0) < 1e-4; }, 4000),
          "COV: новое значение 25.0 пришло уведомлением: %.3f", v);
    // Изменение меньше шага COV (0.5) — уведомления нет.
    {
        std::lock_guard g(r.server->mtx);
        r.server->holding.set(0, 252);
    }
    waitMs(800);
    CHECK(r.clientValue(bac::OT_ANALOG_INPUT, 1, v) && std::fabs(v - 25.0) < 1e-4,
          "изменение на 0.2 < шага 0.5 — без уведомления: %.3f", v);

    // Запись с приоритетом в командуемый AV 1 (уставка).
    ProtoCommand c;
    c.kind = PCMD_BAC_WRITE;
    c.deviceId = r.client->id;
    c.objectId = bac::objId(bac::OT_ANALOG_VALUE, 1);
    c.value = 22.5;
    c.priority = 8;
    std::string err;
    int id = r.engine.queueCommand(r.clientLink, c, err);
    CHECK(id > 0, "команда поставлена: %s", err.c_str());
    ProtoCommand st;
    CHECK(waitCommand(r.engine, r.clientLink, id, st, 5000) && st.state == PCS_OK,
          "запись принята: %s", st.result.c_str());
    {
        std::lock_guard g(r.server->mtx);
        const BacObject& o = r.server->bacObjects.at(size_t(r.server->bacObjects.find(bac::OT_ANALOG_VALUE, 1)));
        CHECK(o.paSet[7] && o.pa[7] == 22.5 && bacResolved(o) == 22.5, "в приборе: приоритет 8 = 22.5");
    }
    CHECK(r.clientValue(bac::OT_ANALOG_VALUE, 1, v) && v == 22.5, "у клиента сразу перечитано: %.2f", v);

    c.relinquish = true;
    id = r.engine.queueCommand(r.clientLink, c, err);
    CHECK(id > 0 && waitCommand(r.engine, r.clientLink, id, st, 5000) && st.state == PCS_OK,
          "приоритет 8 отпущен: %s", st.result.c_str());
    {
        std::lock_guard g(r.server->mtx);
        const BacObject& o = r.server->bacObjects.at(size_t(r.server->bacObjects.find(bac::OT_ANALOG_VALUE, 1)));
        CHECK(!o.paSet[7] && bacResolved(o) == 20.0, "действует значение по умолчанию 20");
    }

    // BO 1 — выход; привязан ни к чему, пишем 1 с приоритетом 16 (по умолчанию).
    c = ProtoCommand();
    c.kind = PCMD_BAC_WRITE;
    c.deviceId = r.client->id;
    c.objectId = bac::objId(bac::OT_BINARY_OUTPUT, 1);
    c.value = 1;
    id = r.engine.queueCommand(r.clientLink, c, err);
    CHECK(id > 0 && waitCommand(r.engine, r.clientLink, id, st, 5000) && st.state == PCS_OK,
          "BO 1 включён: %s", st.result.c_str());

    // Вход в работе не пишется — прибор отвечает ошибкой, и она видна.
    c.objectId = bac::objId(bac::OT_ANALOG_INPUT, 1);
    c.value = 5;
    id = r.engine.queueCommand(r.clientLink, c, err);
    CHECK(id > 0 && waitCommand(r.engine, r.clientLink, id, st, 5000) && st.state == PCS_FAILED &&
          st.result.find("write-access-denied") != std::string::npos, "AI в работе: %s", st.result.c_str());

    // Поиск приборов.
    CHECK(r.engine.bacScanStart(r.clientLink, 0, bac::INSTANCE_MAX, err), "поиск начат: %s", err.c_str());
    Engine::BacScanSnapshot snap;
    CHECK(waitFor([&] { return r.engine.bacScanSnapshot(r.clientLink, snap) && snap.done && !snap.running; }, 8000),
          "поиск закончился");
    bool found = false;
    for (const BacFound& f : snap.found)
        if (f.instance == 4321 && f.port == r.sport && f.maxApdu == 1476) found = true;
    CHECK(found, "прибор 4321 найден (всего %u)", unsigned(snap.found.size()));

    // Посылки «руками»: то, чего клиент программы сам не шлёт.
    UdpSocket u;
    CHECK(u.bindOn("127.0.0.1", 12703, err), "свой UDP-порт: %s", err.c_str());
    bac::Bytes keep, o;
    bac::Apdu a;
    // objectList у «любого прибора» (4194303) по индексу 0 — длина списка.
    bac::ReadProp rp;
    rp.obj = bac::objId(bac::OT_DEVICE, bac::INSTANCE_MAX);
    rp.ref.prop = bac::PROP_OBJECT_LIST;
    rp.ref.index = 0;
    bac::apduConfirmed(o, 9, bac::SC_READ_PROPERTY, 5);
    bac::encReadProp(o, rp);
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_COMPLEX_ACK && a.invokeId == 9,
          "ReadProperty прибору 4194303");
    {
        bac::ReadPropAck ack;
        std::vector<bac::AppValue> vs;
        CHECK(bac::decReadPropAck(a.data, a.len, ack) && bac::decodeValues(ack.value, vs) && vs.size() == 1 &&
              vs[0].u == serverCount + 1 && ack.obj == bac::objId(bac::OT_DEVICE, 4321),
              "длина objectList — объекты и сам Device");
    }
    // Неизвестный объект — Error object / unknown-object.
    o.clear();
    rp.obj = bac::objId(bac::OT_ANALOG_INPUT, 999);
    rp.ref.index = bac::NO_INDEX;
    rp.ref.prop = bac::PROP_PRESENT_VALUE;
    bac::apduConfirmed(o, 10, bac::SC_READ_PROPERTY, 5);
    bac::encReadProp(o, rp);
    bac::ErrorInfo ei;
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_ERROR &&
          bac::decError(a.data, a.len, ei) && ei.cls == bac::EC_OBJECT && ei.code == bac::ERR_UNKNOWN_OBJECT,
          "неизвестный объект — ошибка unknown-object");
    // Индекс у не-массива.
    o.clear();
    rp.obj = bac::objId(bac::OT_ANALOG_INPUT, 1);
    rp.ref.index = 1;
    bac::apduConfirmed(o, 11, bac::SC_READ_PROPERTY, 5);
    bac::encReadProp(o, rp);
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_ERROR &&
          bac::decError(a.data, a.len, ei) && ei.code == bac::ERR_PROPERTY_IS_NOT_AN_ARRAY,
          "индекс у не-массива — property-is-not-an-array");
    // Незнакомая служба — Reject.
    o.clear();
    bac::apduConfirmed(o, 12, 20, 5);   // reinitializeDevice — не поддерживается
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_REJECT &&
          a.reason == bac::REJ_UNRECOGNIZED_SERVICE, "незнакомая служба — Reject unrecognized-service");
    // Сегментированный запрос — Abort.
    o = {0x08, 0x05, 13, 0, 1, bac::SC_READ_PROPERTY, 0x0C, 0, 0, 0, 1, 0x19, 0x55};
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_ABORT && a.srv &&
          a.reason == bac::ABORT_SEGMENTATION_NOT_SUPPORTED, "сегментированный запрос — Abort");
    // RPM «all» у Device в маленькую APDU (206) не влезает — Abort, а не обрезок.
    o.clear();
    bac::apduConfirmed(o, 14, bac::SC_READ_PROPERTY_MULTIPLE, 2);
    bac::ReadAccessSpec sp;
    sp.obj = bac::objId(bac::OT_DEVICE, 4321);
    bac::PropRef all;
    all.prop = bac::PROP_ALL;
    sp.props = {all};
    bac::encRpm(o, {sp});
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_ABORT &&
          a.reason == bac::ABORT_SEGMENTATION_NOT_SUPPORTED, "«all» не влезает в 206 — Abort");
    // То же в 1476 — ответ со всеми свойствами.
    o.clear();
    bac::apduConfirmed(o, 15, bac::SC_READ_PROPERTY_MULTIPLE, 5);
    bac::encRpm(o, {sp});
    std::vector<bac::ReadAccessResult> rs;
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_COMPLEX_ACK &&
          bac::decRpmAck(a.data, a.len, rs) && rs.size() == 1 && rs[0].results.size() >= 20,
          "RPM «all» у Device: %u свойств", rs.empty() ? 0u : unsigned(rs[0].results.size()));
    // Подписка с подтверждением: уведомление приходит запросом ConfirmedCOVNotification.
    o.clear();
    bac::apduConfirmed(o, 16, bac::SC_SUBSCRIBE_COV, 5);
    bac::SubscribeCov sc;
    sc.processId = 77;
    sc.obj = bac::objId(bac::OT_BINARY_INPUT, 1);
    sc.confirmed = true;
    sc.hasLifetime = true;
    sc.lifetime = 30;
    bac::encSubscribeCov(o, sc);
    CHECK(bacExchange(u, r.sport, o, a, keep) && a.type == bac::PDU_SIMPLE_ACK, "SubscribeCOV принят");
    bool gotConfirmed = false;
    {
        const uint64_t deadline = nowMillis() + 1500;
        uint8_t rx[1600];
        while (nowMillis() < deadline && !gotConfirmed) {
            NetPeer from;
            const int n = u.recvFrom(rx, sizeof(rx), 100, from);
            if (n <= 0) continue;
            uint8_t func;
            size_t off, aoff;
            uint32_t fip;
            uint16_t fport;
            bac::Npdu rn;
            if (bac::parseBvll(rx, size_t(n), func, off, fip, fport) &&
                bac::parseNpdu(rx + off, size_t(n) - off, rn, aoff) &&
                bac::parseApdu(rx + off + aoff, size_t(n) - off - aoff, a) &&
                a.type == bac::PDU_CONFIRMED && a.service == bac::SC_CONFIRMED_COV_NOTIFICATION) {
                bac::CovNotification cn;
                gotConfirmed = bac::decCovNotification(a.data, a.len, cn) && cn.processId == 77 &&
                               cn.obj == sc.obj && cn.values.size() == 2;
            }
        }
    }
    CHECK(gotConfirmed, "первое уведомление с подтверждением пришло сразу после подписки");

    r.engine.stopAll();
}


// =============================================== EtherNet/IP: адаптер и сканер ==
struct EipRig {
    Project proj;
    Engine  engine{proj};
    int     serverLink = 0, clientLink = 0;
    SlaveDevice* server = nullptr;
    SlaveDevice* client = nullptr;
    uint16_t port;

    // Один и тот же набор точек у прибора и у сканера: сканер должен знать,
    // что спрашивать, — списка точек по сети EtherNet/IP не выдаёт.
    static void fillPoints(SlaveDevice* d, bool master) {
        d->defineBlock(TBL_HOLDING, 0, 16);
        d->defineBlock(TBL_INPUT, 0, 16);
        d->defineBlock(TBL_COIL, 0, 16);
        EipAssembly in;
        in.instance = 100;
        in.size = 4;
        in.name = "Вход";
        EipAssembly out;
        out.instance = 150;
        out.size = 4;
        out.writable = true;
        out.name = "Выход";
        d->eipAssemblies.push_back(in);
        d->eipAssemblies.push_back(out);

        EipPoint p;
        p.kind = EIP_ASSEMBLY;
        p.name = "Измерение";
        p.asmInstance = 100;
        p.asmOffset = 0;
        p.type = eip::T_INT;
        p.bind.enabled = true;
        p.bind.table = master ? TBL_HOLDING : TBL_INPUT;
        p.bind.format = FMT_SIGNED;
        p.bind.address = master ? 8 : 0;
        d->eipPoints.add(p);

        p = EipPoint();
        p.kind = EIP_ASSEMBLY;
        p.name = "Команда";
        p.asmInstance = 150;
        p.asmOffset = 0;
        p.type = eip::T_BYTE;
        p.bit = 3;
        p.writable = true;
        p.bind.enabled = true;
        p.bind.table = TBL_COIL;
        p.bind.address = master ? 5 : 1;
        d->eipPoints.add(p);

        p = EipPoint();
        p.kind = EIP_ATTR;
        p.name = "Уставка";
        p.cls = 0x64;
        p.instance = 1;
        p.attr = 3;
        p.type = eip::T_REAL;
        p.writable = true;
        p.bind.enabled = true;
        p.bind.table = TBL_HOLDING;
        p.bind.format = FMT_FLOAT;
        p.bind.address = master ? 10 : 2;
        d->eipPoints.add(p);

        p = EipPoint();
        p.kind = EIP_TAG;
        p.name = "Counter";
        p.type = eip::T_DINT;
        p.writable = true;
        p.bind.enabled = true;
        p.bind.table = TBL_HOLDING;
        p.bind.format = FMT_LONG;
        p.bind.address = master ? 12 : 4;
        d->eipPoints.add(p);
    }

    explicit EipRig(uint16_t p) : port(p) {
        Project::Edit edit(proj);
        proj.links.clear();

        proj.addDefaultLink();
        LinkConfig& sl = proj.links.back();
        serverLink = sl.id;
        sl.name = "Адаптер EtherNet/IP";
        sl.kind = LINK_TCP_SERVER;
        sl.role = ROLE_SLAVE;
        sl.protocol = PROTO_EIP;
        sl.net.host = "127.0.0.1";
        sl.net.port = p;
        sl.eip.inactivityS = 0;

        proj.addDefaultDevice(serverLink);
        server = proj.devices.back().get();
        server->name = "Привод";
        server->eipnet.id.product = "MBVSim-привод";
        server->eipnet.id.vendor = 1271;
        server->eipnet.id.serial = 0x00ABCDEF;
        server->eipnet.id.major = 2;
        server->eipnet.id.minor = 8;
        fillPoints(server, false);
        {   // Тег, которого у сканера нет: он должен появиться из списка тегов.
            EipPoint extra;
            extra.kind = EIP_TAG;
            extra.name = "Extra";
            extra.type = eip::T_INT;
            extra.bind.enabled = true;
            extra.bind.table = TBL_HOLDING;
            extra.bind.format = FMT_SIGNED;
            extra.bind.address = 6;
            server->eipPoints.add(extra);
            server->holding.set(6, 321);
        }
        server->input.set(0, uint16_t(int16_t(-1234)));    // Измерение
        server->holding.set(2, 0x4248);                    // Уставка 50.0
        server->holding.set(3, 0x0000);
        server->holding.set(4, 0);                         // Counter = 7
        server->holding.set(5, 7);

        proj.addDefaultLink();
        LinkConfig& cl = proj.links.back();
        clientLink = cl.id;
        cl.name = "Сканер EtherNet/IP";
        cl.kind = LINK_TCP_CLIENT;
        cl.role = ROLE_MASTER;
        cl.protocol = PROTO_EIP;
        cl.net.host = "127.0.0.1";
        cl.net.port = p;
        cl.eip.pollMs = 200;
        cl.eip.packRequests = true;
        cl.eip.broadcast = "127.0.0.1";
        cl.responseTimeoutMs = 600;
        cl.retries = 0;

        proj.addDefaultDevice(clientLink);
        client = proj.devices.back().get();
        client->name = "Привод (читаем)";
        fillPoints(client, true);
        client->eipnet.readTags = true;
    }

    bool startBoth() {
        std::string err;
        if (!engine.startLink(serverLink, err)) { std::printf("  адаптер: %s\n", err.c_str()); return false; }
        waitMs(150);
        if (!engine.startLink(clientLink, err)) { std::printf("  сканер: %s\n", err.c_str()); return false; }
        return true;
    }

    bool value(SlaveDevice* d, const char* name, double& v) {
        std::lock_guard g(d->mtx);
        const int i = d->eipPoints.findName(name);
        if (i < 0) return false;
        const EipPoint& p = d->eipPoints.at(size_t(i));
        if (!p.haveValue) return false;
        v = eipRead(*d, p);
        return true;
    }
};

static void testEipEndToEnd() {
    std::printf("Движок: EtherNet/IP — паспорт, опрос пачкой, запись, поиск\n");
    EipRig r(12801);
    CHECK(r.startBoth(), "адаптер и сканер запустились");

    CHECK(waitFor([&] {
        std::lock_guard g(r.client->mtx);
        return r.client->eipnet.identityRead;
    }, 6000), "сканер прочитал паспорт прибора");
    {
        std::lock_guard g(r.client->mtx);
        CHECK(r.client->eipnet.id.product == "MBVSim-привод" && r.client->eipnet.id.vendor == 1271 &&
              r.client->eipnet.id.serial == 0x00ABCDEF && r.client->eipnet.id.major == 2 &&
              r.client->eipnet.id.minor == 8, "паспорт: %s, изг. %u, №%u, вер. %u.%u",
              r.client->eipnet.id.product.c_str(), unsigned(r.client->eipnet.id.vendor),
              unsigned(r.client->eipnet.id.serial), unsigned(r.client->eipnet.id.major),
              unsigned(r.client->eipnet.id.minor));
    }

    // Сборка: регистр прибора → сканер → регистр сканера.
    double v = 0;
    CHECK(waitFor([&] { return r.value(r.client, "Измерение", v) && std::fabs(v + 1234) < 0.5; }, 5000),
          "сборка 100 прочитана: %g", v);
    {
        std::lock_guard g(r.client->mtx);
        CHECK(int16_t(r.client->holding.get(8)) == -1234, "значение легло в регистр сканера: %d",
              int(int16_t(r.client->holding.get(8))));
    }
    // Атрибут CIP: REAL 50.0.
    CHECK(waitFor([&] { return r.value(r.client, "Уставка", v) && std::fabs(v - 50.0) < 1e-3; }, 5000),
          "атрибут класса 0x64 прочитан: %g", v);
    // Тег Logix.
    CHECK(waitFor([&] { return r.value(r.client, "Counter", v) && std::fabs(v - 7) < 0.5; }, 5000),
          "тег Counter прочитан: %g", v);

    // Прибор поменял значение — сканер подхватил на следующем обходе.
    {
        std::lock_guard g(r.server->mtx);
        r.server->holding.set(5, 99);
    }
    CHECK(waitFor([&] { return r.value(r.client, "Counter", v) && std::fabs(v - 99) < 0.5; }, 4000),
          "новое значение тега: %g", v);

    // Запись атрибута: уставка 12.5.
    ProtoCommand c;
    c.kind = PCMD_EIP_WRITE;
    c.deviceId = r.client->id;
    {
        std::lock_guard g(r.client->mtx);
        c.record = size_t(r.client->eipPoints.findName("Уставка"));
    }
    c.value = 12.5;
    std::string err;
    int id = r.engine.queueCommand(r.clientLink, c, err);
    CHECK(id > 0, "команда записи поставлена: %s", err.c_str());
    CHECK(waitFor([&] {
        ProtoCommand st;
        return r.engine.commandStatus(r.clientLink, id, st) && st.state == PCS_OK;
    }, 5000), "запись подтверждена прибором");
    {
        std::lock_guard g(r.server->mtx);
        const uint16_t hi = r.server->holding.get(2), lo = r.server->holding.get(3);
        float f = 0;
        const uint32_t raw = (uint32_t(hi) << 16) | lo;
        std::memcpy(&f, &raw, 4);
        CHECK(std::fabs(f - 12.5f) < 1e-4, "у прибора уставка 12.5: %g", double(f));
    }

    // Запись бита сборки: катушка прибора поднимается.
    c.kind = PCMD_EIP_WRITE;
    {
        std::lock_guard g(r.client->mtx);
        c.record = size_t(r.client->eipPoints.findName("Команда"));
    }
    c.value = 1;
    id = r.engine.queueCommand(r.clientLink, c, err);
    CHECK(id > 0, "команда записи бита поставлена: %s", err.c_str());
    CHECK(waitFor([&] {
        std::lock_guard g(r.server->mtx);
        return r.server->coil.get(1);
    }, 5000), "бит сборки 150 записан в катушку прибора");

    // Запись тега Logix — служба Write Tag.
    {
        std::lock_guard g(r.client->mtx);
        c.record = size_t(r.client->eipPoints.findName("Counter"));
    }
    c.value = 4242;
    id = r.engine.queueCommand(r.clientLink, c, err);
    CHECK(id > 0, "команда записи тега поставлена: %s", err.c_str());
    CHECK(waitFor([&] {
        std::lock_guard g(r.server->mtx);
        return r.server->holding.get(5) == 4242;
    }, 5000), "тег записан: %u", unsigned(r.server->holding.get(5)));

    // Список тегов: сканер спросил его у прибора и завёл точку сам.
    CHECK(waitFor([&] {
        std::lock_guard g(r.client->mtx);
        return r.client->eipPoints.findTag("Extra", -1) >= 0;
    }, 6000), "тег Extra добавлен из списка тегов прибора");
    {
        std::lock_guard g(r.client->mtx);
        const int i = r.client->eipPoints.findTag("Extra", -1);
        if (i >= 0)
            CHECK(r.client->eipPoints.at(size_t(i)).type == eip::T_INT,
                  "тип тега из списка: %s",
                  eip::typeText(r.client->eipPoints.at(size_t(i)).type).c_str());
        CHECK(!r.client->eipnet.readTags, "признак «прочитать теги» снят");
    }
    CHECK(waitFor([&] { return r.value(r.client, "Extra", v) && std::fabs(v - 321) < 0.5; }, 5000),
          "значение нового тега прочитано: %g", v);

    // Поиск приборов: ListIdentity по UDP на 127.0.0.1.
    CHECK(r.engine.eipScanStart(r.clientLink, "127.0.0.1", err), "поиск начат: %s", err.c_str());
    Engine::EipScanSnapshot snap;
    CHECK(waitFor([&] {
        return r.engine.eipScanSnapshot(r.clientLink, snap) && snap.done && !snap.found.empty();
    }, 8000), "прибор найден по ListIdentity: %s",
          snap.found.empty() ? snap.progress.c_str() : snap.found[0].product.c_str());
    if (!snap.found.empty())
        CHECK(snap.found[0].product == "MBVSim-привод" && snap.found[0].serial == 0x00ABCDEF,
              "паспорт из ListIdentity: %s", snap.found[0].product.c_str());

    // Разговор «руками»: RegisterSession и Get_Attribute_Single имени изделия.
    {
        Socket s;
        NetConfig nc;
        nc.host = "127.0.0.1";
        nc.port = r.port;
        CHECK(tcpConnect(s, nc, err), "тестовый клиент подключился: %s", err.c_str());
        eip::Bytes pkt = eip::packet(eip::CMD_REGISTER_SESSION, 0, eip::registerSessionData());
        s.sendAll(pkt.data(), int(pkt.size()));
        uint8_t rx[600];
        int got = 0;
        const uint64_t deadline = nowMillis() + 2000;
        while (got < 28 && nowMillis() < deadline) {
            const int n = s.recvSome(rx + got, int(sizeof(rx)) - got, 200);
            if (n > 0) got += n;
        }
        eip::Header h;
        CHECK(got >= 28 && eip::parseHeader(rx, size_t(got), h) && h.status == eip::ENCAP_OK &&
              h.session != 0, "сессия выдана, описатель 0x%08X", unsigned(h.session));
        const uint32_t sess = h.session;

        const eip::Bytes cip = eip::request(eip::SVC_GET_ATTR,
                                            eip::pathTo(eip::CLASS_IDENTITY, 1,
                                                        eip::IDENT_PRODUCT_NAME));
        pkt = eip::packet(eip::CMD_SEND_RR_DATA, sess, eip::sendRRData(cip, 5));
        s.sendAll(pkt.data(), int(pkt.size()));
        got = 0;
        const uint64_t d2 = nowMillis() + 2000;
        while (nowMillis() < d2) {
            const int n = s.recvSome(rx + got, int(sizeof(rx)) - got, 200);
            if (n > 0) got += n;
            if (got >= 24 && eip::parseHeader(rx, size_t(got), h) &&
                got >= int(eip::HEADER_SIZE + h.length))
                break;
        }
        eip::Bytes resp;
        eip::Response rs;
        CHECK(got > 24 && eip::parseHeader(rx, size_t(got), h) &&
              eip::parseSendRRData(rx + eip::HEADER_SIZE, size_t(h.length), resp) &&
              eip::decResponse(resp.data(), resp.size(), rs) && rs.status == eip::ST_OK,
              "ответ на Get_Attribute_Single получен");
        std::string name;
        if (!rs.data.empty() && rs.data.size() >= 1u + rs.data[0])
            name.assign(reinterpret_cast<const char*>(rs.data.data() + 1), rs.data[0]);
        CHECK(name == "MBVSim-привод", "имя изделия: «%s»", name.c_str());

        // Несуществующий атрибут — честный отказ, а не выдумка.
        const eip::Bytes bad = eip::request(eip::SVC_GET_ATTR,
                                            eip::pathTo(eip::CLASS_IDENTITY, 1, 99));
        pkt = eip::packet(eip::CMD_SEND_RR_DATA, sess, eip::sendRRData(bad, 5));
        s.sendAll(pkt.data(), int(pkt.size()));
        got = 0;
        const uint64_t d3 = nowMillis() + 2000;
        while (nowMillis() < d3) {
            const int n = s.recvSome(rx + got, int(sizeof(rx)) - got, 200);
            if (n > 0) got += n;
            if (got >= 24 && eip::parseHeader(rx, size_t(got), h) &&
                got >= int(eip::HEADER_SIZE + h.length))
                break;
        }
        CHECK(got > 24 && eip::parseHeader(rx, size_t(got), h) &&
              eip::parseSendRRData(rx + eip::HEADER_SIZE, size_t(h.length), resp) &&
              eip::decResponse(resp.data(), resp.size(), rs) &&
              rs.status == eip::ST_ATTR_NOT_SUPPORTED,
              "атрибут 99 — статус 0x14: 0x%02X", unsigned(rs.status));
    }

    r.engine.stopAll();
}


// Поиск узлов по виртуальной сети: слейв на узле 5, путь 1. В диапазоне 3…7
// откликнуться должен ровно он; остальные — тайм-аут. Заодно — пояснения к
// точкам опроса переживают сохранение и чтение проекта.
static void testMbPlusScan() {
    std::printf("Движок: поиск узлов Modbus Plus по виртуальной сети\n");
    MbpRig r(15615, 5, 1, "5");
    std::string err;
    CHECK(r.engine.startLink(r.slaveLink, err), "слейв виртуальной сети запущен: %s", err.c_str());
    waitMs(300);

    MbPlusScanOptions o;
    o.base.adapter = kMbPlusVirtualAdapter;
    o.base.netPort = 15615;
    o.base.unitId  = 7;
    o.from = 3;
    o.to   = 7;
    o.timeoutMs = 300;
    MbPlusScanner sc;
    err.clear();
    CHECK(sc.start(o, err), "поиск запустился: %s", err.c_str());
    CHECK(waitFor([&] { return !sc.running(); }, 8000), "поиск закончился сам");
    sc.join();
    MbPlusScanner::Snapshot s;
    sc.snapshot(s);
    CHECK(s.found.size() == 1, "откликнулся один узел (найдено %u)", unsigned(s.found.size()));
    if (!s.found.empty()) {
        CHECK(mbPlusRouteString(s.found[0].route) == "5", "это узел 5: «%s»",
              mbPlusRouteString(s.found[0].route).c_str());
        CHECK(s.found[0].kind == MbPlusFound::NODE, "без полного поиска он просто узел");
    }
    CHECK(s.probes == 5, "проб было пять (%d)", s.probes);
    CHECK(s.progress.find("Готово") == 0, "итог: «%s»", s.progress.c_str());

    // Неверный диапазон отвергается до запуска.
    MbPlusScanOptions bad = o;
    bad.from = 10; bad.to = 3;
    err.clear();
    CHECK(!sc.start(bad, err) && !err.empty(), "диапазон 10…3 отвергнут: «%s»", err.c_str());

    r.engine.stopAll();
    waitMs(300);

    // Пояснения к точкам опроса — в файл и обратно.
    {
        const int pid = r.addPoll(FC_READ_HOLDING, 100, 10);
        {
            Project::Edit edit(r.proj);
            PollDef& p = r.proj.polls[size_t(r.proj.pollIndexById(pid))];
            p.setComment(103, "уставка давления");
            p.setComment(105, "");          // пустое — не хранится
            CHECK(p.comment(103) == "уставка давления" && p.comment(105).empty() &&
                  p.comments.size() == 1, "пояснение хранится по адресу, пустое не хранится");
        }
        const std::string path = "/tmp/mbv_scan_test.mbv";
        err.clear();
        CHECK(saveProjectFile(r.proj, path, err), "проект сохранён: %s", err.c_str());
        Project back;
        err.clear();
        CHECK(loadProjectFile(back, path, err), "проект прочитан: %s", err.c_str());
        const int idx = back.pollIndexById(pid);
        CHECK(idx >= 0 && back.polls[size_t(idx)].comment(103) == "уставка давления",
              "пояснение к точке опроса пережило сохранение");
        std::remove(path.c_str());
    }
}

int main() {
    std::printf("=== Интеграционные тесты движков MBVSim ===\n");
    testTcpPolling();
    testRtuOverTcp();
    testAsciiOverTcp();
    testWrites();
    testExceptionsAndFaults();
    testMultipleDevices();
    testTcpDirectUnit();
    testTrafficLog();
    testSimulationRuns();
    testWriteDefinitions();
    testQualityAndTime();
    testExchangeModes();
    testMasterWriteEvents();
    testPollsAndWritesShareLink();
    testLinkLossReported();
    testIec104EndToEnd();
    testIec101EndToEnd();
    testIec104Command();
    testIec104MasterCommands();
    testMbPlusVirtual();
    testSplitReadsByLimit();
    testMbPlusVirtualRouting();
    testMbPlusScan();
    testMbusEndToEnd();
    testBacnetEndToEnd();
    testEipEndToEnd();
    std::printf("=== %d проверок, ошибок: %d ===\n", g_total, g_fail);
    return g_fail == 0 ? 0 : 1;
}
