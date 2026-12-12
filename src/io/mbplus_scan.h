// Поиск узлов Modbus Plus. Тот же приём, что у mbv_test_mbplus: каждому адресу
// диапазона уходит один запрос на чтение, и всё, что доказывает присутствие
// узла (данные, исключение Modbus, отказ драйвера вроде «узел не слушает»),
// считается находкой. В полном поиске каждый найденный узел затем пробуется
// как мост: если за ним кто-то откликнулся — это мост, и сеть за ним тоже в
// списке.
//
// Поиск идёт в своём потоке, диалог раз в полсекунды берёт снимок. Канал
// открывается на каждую пробу заново: у драйвера путь — это маршрут, и другого
// способа спросить другой узел нет.
#pragma once

#include "../core/types.h"
#include "mbplus.h"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mb {

struct MbPlusScanOptions {
    MbPlusConfig base;             // адаптер, виртуальная сеть, подпись unitId
    std::vector<uint8_t> via;      // маршрут до моста, за которым искать; пусто — своя сеть
    int      from = 1, to = 64;    // диапазон адресов узлов
    uint8_t  fc = FC_READ_HOLDING; // чем стучаться: 1, 2, 3, 4 или 8
    uint16_t addr = 0, count = 1;
    int      timeoutMs = 1000;
    bool     discover = false;     // полный поиск: за каждым найденным — как за мостом
    int      maxHops = 3;          // глубже трёх мостов автоматически не идём
};

struct MbPlusFound {
    enum Kind { NODE, BRIDGE, HOSTPATHS };
    std::vector<uint8_t> route;    // полный маршрут до узла: «8.3» — узел 3 за мостом 8
    Kind        kind = NODE;
    std::string answer;            // «ответил за 12 мс», «исключение 2 (…)», «узел не слушает»
    uint32_t    ms = 0;
    uint8_t     exception = 0;
    std::vector<int> behind;       // адреса, откликнувшиеся за этим узлом (у моста)
};

std::string mbPlusRouteString(const std::vector<uint8_t>& route);

class MbPlusScanner {
public:
    ~MbPlusScanner();

    // Запустить поиск. false — если уже идёт или параметры негодные.
    bool start(const MbPlusScanOptions& o, std::string& err);
    void cancel();
    bool running() const { return running_.load(); }
    // Дождаться конца (для тестов и закрытия диалога).
    void join();

    struct Snapshot {
        bool running = false;
        bool cancelled = false;
        std::string progress;            // «опрашиваю 8.3 (12 из 64)»
        std::vector<MbPlusFound> found;
        std::vector<std::string> log;    // построчно, как в консольной проверке
        int probes = 0, answered = 0;
    };
    void snapshot(Snapshot& out) const;

private:
    struct NetResult {
        std::vector<int> nodes;
        bool aborted = false;
        std::string abortWhy;
    };
    void run();
    NetResult scanNet(const std::vector<uint8_t>& prefix, bool earlyAbort);
    void log(const std::string& s);
    void setProgress(const std::string& s);

    MbPlusScanOptions opt_;
    std::thread       thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> cancel_{false};
    mutable std::mutex mtx_;
    Snapshot          st_;
};

}  // namespace mb
