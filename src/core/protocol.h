// Протокол — средний слой обмена: правила, по которым байты канала становятся
// осмысленным разговором. Протокол не знает, какая под ним среда (это дело
// канала) и как устроены данные устройства (это дело модели) — он знает только
// порядок вопросов и ответов.
//
// Разделение сделано так:
//   * IProtocol        — сам протокол: умеет создавать сессии;
//   * IProtocolSession — один разговор по одной линии, от её открытия до
//                        закрытия. Для TCP-сервера сессий несколько, по одной
//                        на соединение, и у каждой своё состояние;
//   * SessionContext   — всё, что сессии нужно от остальной программы.
//
// Благодаря этому слою добавление второго протокола не трогает ни канал, ни
// рабочий поток: появляется ещё одна реализация IProtocol.
#pragma once

#include "channel.h"

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace mb {

struct Project;
struct LinkConfig;
struct LinkStats;
struct WriteRequest;
class  TrafficLog;

// Поиск приборов M-Bus на линии: просьба от интерфейса и то, что найдено.
// Интерфейс кладёт просьбу, сессия мастера её забирает, ведёт поиск и пишет
// сюда ход и находки; интерфейс их читает. Всё под одним мьютексом — поиск
// идёт минуты, а читается раз в полсекунды, так что спорить здесь не за что.
struct MbusFound {
    uint8_t     primary = 0;       // первичный адрес из ответа
    uint32_t    id      = 0;
    uint16_t    man     = 0;
    uint8_t     version = 0;
    uint8_t     medium  = 0;
    bool        bySecondary = false;
};

enum MbusScanMode : int { MBSCAN_NONE = 0, MBSCAN_SECONDARY = 1, MBSCAN_PRIMARY = 2 };

struct MbusScanState {
    std::mutex             mtx;
    int                    request = MBSCAN_NONE;
    bool                   running = false;
    bool                   done    = false;
    bool                   cancel  = false;
    std::string            progress;
    std::vector<MbusFound> found;
};

// Поиск приборов BACnet (Who-Is): просьба, ход и находки — как у M-Bus.
struct BacFound {
    uint32_t instance = 0;
    uint32_t ip       = 0;      // в порядке узла
    uint16_t port     = 0;
    uint16_t net      = 0;      // сеть за маршрутизатором; 0 — наша
    std::vector<uint8_t> mac;
    uint32_t maxApdu  = 0;
    uint32_t segmentation = 3;
    uint32_t vendor   = 0;
};

struct BacScanState {
    std::mutex            mtx;
    bool                  request = false;
    uint32_t              low = 0, high = 0x3FFFFF;   // диапазон номеров
    bool                  running = false;
    bool                  done    = false;
    bool                  cancel  = false;
    std::string           progress;
    std::vector<BacFound> found;
};

// Поиск приборов EtherNet/IP (ListIdentity): просьба, ход и находки — как у
// M-Bus и BACnet. ListIdentity уходит широковещательно по UDP того же порта,
// что и обмен, и каждый прибор отвечает своим паспортом.
struct EipFound {
    uint32_t    ip   = 0;        // в порядке узла
    uint16_t    port = 0;
    uint16_t    vendor = 0, deviceType = 0, productCode = 0;
    uint8_t     major = 0, minor = 0;
    uint16_t    status = 0;
    uint32_t    serial = 0;
    std::string product;
    uint8_t     state = 0;
};

struct EipScanState {
    std::mutex            mtx;
    bool                  request = false;
    std::string           target;          // куда слать: адрес или широковещательный
    bool                  running = false;
    bool                  done    = false;
    bool                  cancel  = false;
    std::string           progress;
    std::vector<EipFound> found;
};

// Команда, поставленная пользователем из окна мастера: «включить», «уставка
// 42.5», «записать значение в счётчик», «сменить адрес». Что именно уйдёт в
// линию, решает сессия протокола по виду команды; здесь только то, что нужно
// всем: куда, что и чем кончилось.
enum ProtoCmdKind : int {
    PCMD_NONE = 0,
    PCMD_IEC_COMMAND,        // команда или уставка МЭК на объект IOA
    PCMD_MBUS_WRITE,         // SND_UD, CI 51h: значение в запись прибора
    PCMD_MBUS_SET_ADDRESS,   // SND_UD, запись 01 7A nn: новый первичный адрес
    PCMD_MBUS_RESET,         // SND_NKE: сброс канала прибора
    PCMD_MBUS_APP_RESET,     // SND_UD, CI 50h: сброс прикладного уровня
    PCMD_BAC_WRITE,          // BACnet WriteProperty в presentValue
    PCMD_BAC_READ_OBJECTS,   // BACnet: перечитать список объектов прибора
    PCMD_EIP_WRITE,          // EtherNet/IP: записать значение точки
    PCMD_EIP_READ,           // EtherNet/IP: прочитать точку сейчас же
    PCMD_EIP_IDENTITY,       // EtherNet/IP: перечитать паспорт прибора
    PCMD_EIP_READ_TAGS,      // EtherNet/IP: прочитать список тегов контроллера
};

enum ProtoCmdState : int {
    PCS_QUEUED = 0,          // ждёт своей очереди в сессии
    PCS_SENT,                // ушла в линию, ждём подтверждения
    PCS_OK,                  // подтверждена
    PCS_FAILED,              // отказ, тайм-аут или связи нет
};

struct ProtoCommand {
    int      id       = 0;
    int      kind     = PCMD_NONE;
    int      deviceId = 0;

    // МЭК: общий адрес, объект, тип команды и значение. Значение хранится
    // двумя полями, как в самом ASDU: целое для команд и масштабированных
    // уставок, число с плавающей запятой — для уставки C_SE_NC_1.
    uint16_t commonAddress = 1;
    uint32_t ioa      = 0;
    uint8_t  type     = 0;
    int32_t  intValue = 0;
    float    floatValue = 0.0f;
    bool     selectFirst = false;   // выбор перед исполнением (Select/Execute)
    uint8_t  qualifier = 0;         // QU/QL — вид исполнения

    // M-Bus: запись прибора (номер в списке), значение в показываемых
    // единицах, новый адрес. У EtherNet/IP record — номер точки в списке
    // устройства, value — значение.
    size_t   record   = 0;
    double   value    = 0.0;
    uint8_t  newAddress = 0;

    // BACnet: объект (тип << 22 | номер), приоритет 1…16 (0 — без приоритета),
    // relinquish — записать NULL, то есть отпустить своё место в массиве.
    uint32_t objectId   = 0;
    uint8_t  priority   = 0;
    bool     relinquish = false;

    // Итог — пишет сессия, читает интерфейс.
    int         state = PCS_QUEUED;
    std::string result;
};

// Очередь команд канала. Интерфейс кладёт, сессия забирает и отчитывается;
// последние итоги хранятся, чтобы окно команды могло показать, чем кончилось.
struct ProtoCommandQueue {
    std::mutex               mtx;
    std::deque<ProtoCommand> pending;
    std::deque<ProtoCommand> recent;   // и выполняемые, и законченные
    int                      nextId = 1;

    bool take(ProtoCommand& out) {
        std::lock_guard g(mtx);
        if (pending.empty()) return false;
        out = pending.front();
        pending.pop_front();
        out.state = PCS_SENT;
        remember(out);
        return true;
    }
    void report(int id, int state, const std::string& text) {
        std::lock_guard g(mtx);
        for (ProtoCommand& c : recent)
            if (c.id == id) { c.state = state; c.result = text; return; }
    }
    // Всё, что стояло в очереди, — отказом: связь кончилась, слать некому.
    void failAll(const std::string& why) {
        std::lock_guard g(mtx);
        while (!pending.empty()) {
            ProtoCommand c = pending.front();
            pending.pop_front();
            c.state = PCS_FAILED;
            c.result = why;
            remember(c);
        }
    }

private:
    void remember(const ProtoCommand& c) {
        for (ProtoCommand& x : recent)
            if (x.id == c.id) { x = c; return; }
        recent.push_back(c);
        while (recent.size() > 64) recent.pop_front();
    }
};

// Состояние, общее для всех сессий одного канала. У TCP-сервера сессий
// несколько, и работу они должны делить, а не дублировать: круговые курсоры
// обхода определений — общие, иначе каждое соединение начало бы слать один и
// тот же опрос.
struct LinkSharedState {
    std::atomic<uint16_t> seq{0};   // счётчик транзакций (в Modbus — Transaction ID)

    // Курсоры защищены Project::cfgMtx: он всё равно берётся, чтобы заглянуть
    // в списки определений.
    size_t pollCursor  = 0;
    size_t writeCursor = 0;

    // Генератор псевдослучайных чисел инжектора отказов. Свой мьютекс: он
    // нужен там, где cfgMtx уже отпущен.
    std::mutex rngMtx;
    uint32_t   rng = 0x2545F491u;

    MbusScanState mbusScan;
    BacScanState  bacScan;
    EipScanState  eipScan;
    ProtoCommandQueue cmds;
};

// То, что сессия просит у рабочего потока канала. Сессия не знает ни про
// потоки, ни про очереди — она только спрашивает.
class ISessionHost {
public:
    virtual ~ISessionHost() {}

    virtual bool shouldStop() const = 0;
    virtual void sleepMs(uint32_t ms) = 0;
    // Ручная запись, поставленная пользователем вне очереди. nullptr — пусто.
    virtual std::shared_ptr<WriteRequest> takeQueuedWrite() = 0;
    // Подождать не дольше waitUs появления работы: новой записи или срока опроса.
    virtual void waitForWork(uint64_t waitUs) = 0;
};

// Всё, что нужно сессии от остальной программы. Держится ссылками: и проект, и
// настройки читаются живьём, поэтому правки применяются без перезапуска.
struct SessionContext {
    Project&          proj;
    const LinkConfig& cfg;
    LinkStats&        stats;
    TrafficLog&       log;
    ISessionHost&     host;
    LinkSharedState&  shared;
};

class IProtocolSession {
public:
    virtual ~IProtocolSession() {}
    // Вести обмен, пока линия жива и канал не остановлен.
    virtual void run(IChannel& ch) = 0;
};

class IProtocol {
public:
    virtual ~IProtocol() {}
    virtual const char* name() const = 0;
    virtual std::unique_ptr<IProtocolSession> makeSession(const SessionContext& ctx) = 0;
};

using ProtocolPtr        = std::unique_ptr<IProtocol>;
using ProtocolSessionPtr = std::unique_ptr<IProtocolSession>;

// Создать протокол для настроек канала. Как и у каналов, объявление здесь, а
// реализация — в `src/proto/`: ядро говорит на протоколе, не зная, на каком.
ProtocolPtr makeProtocol(const LinkConfig& cfg);

}  // namespace mb
