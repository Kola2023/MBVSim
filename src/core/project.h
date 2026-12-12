// Конфигурация проекта: каналы связи, эмулируемые устройства (slave) и
// определения опроса (master). Один объект Project — то, что сохраняется в
// файл и над чем работают и интерфейс, и движки.
#pragma once

#include "../io/mbplus.h"
#include "../io/serialport.h"
#include "../io/socket.h"
#include "datamodel.h"
#include "../proto/iec/apci.h"
#include "event.h"
#include "framer.h"
#include "tag.h"
#include "traffic.h"

#include <atomic>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace mb {

enum LinkKind : uint8_t {
    LINK_SERIAL     = 0,   // COM-порт
    LINK_TCP_SERVER = 1,   // слушаем порт (обычно slave)
    LINK_TCP_CLIENT = 2,   // подключаемся сами (обычно master)
    LINK_UDP        = 3,   // UDP: датаграммы с адресами (BACnet/IP)
    LINK_MBPLUS     = 4,   // Modbus Plus через драйвер адаптера
};

const char* linkKindName(LinkKind k);

// На каком протоколе говорит канал. Вид канала (среда) и протокол — разные
// вещи: по TCP ходит и Modbus, и МЭК 104, а по COM-порту будет ходить и
// Modbus RTU, и МЭК 101.
enum ProtoKind : uint8_t {
    PROTO_MODBUS = 0,
    PROTO_IEC104 = 1,
    PROTO_IEC101 = 2,
    PROTO_MBUS   = 3,
    PROTO_BACNET = 4,   // BACnet/IP поверх UDP
    PROTO_EIP    = 5,   // EtherNet/IP (CIP) поверх TCP
};
const char* protoKindName(ProtoKind p);

// Настройки МЭК 60870-5-104 для канала.
struct IecConfig {
    // Общий адрес ASDU. У контролирующей станции (Master) — адрес той станции,
    // которую опрашиваем; у контролируемой (Slave) он берётся у устройства, и
    // это поле не используется.
    uint16_t commonAddress = 1;
    // Адрес источника — второй байт причины передачи. Ноль означает «не
    // используется», и так настроено у большинства систем.
    uint8_t  originator = 0;

    iec::T104Params t104;

    // Master: как часто просить общий опрос. 0 — только один раз, сразу после
    // разрешения передачи.
    uint32_t interrogationMs = 60000;
    // Master: синхронизировать время станции.
    bool     timeSync   = false;
    uint32_t timeSyncMs = 3600000;

    // --- только МЭК 101 -----------------------------------------------------
    // Адрес канального уровня и его размер в октетах. У 104 канального адреса
    // нет вовсе (адресует TCP-соединение), у 101 он задаётся проектом: 1 или 2
    // октета, а на линии «точка-точка» его может не быть совсем (0).
    uint16_t linkAddress  = 1;
    uint8_t  linkAddrSize = 1;

    // Размеры полей ASDU. У 104 они закреплены стандартом (2/2/3), у 101
    // задаются здесь — и обе стороны обязаны их знать заранее: в кадре этих
    // размеров нет, и ошибка выглядит как «мусор вместо данных».
    uint8_t cotSize = 2;
    uint8_t caSize  = 2;
    uint8_t ioaSize = 3;

    // Master: пауза между опросами класса 2.
    uint32_t class2PollMs = 1000;
};

// Настройки M-Bus для канала.
struct MbusConfig {
    // Master: пауза между обходами всех приборов канала. Счётчики обновляют
    // показания редко, а многие ещё и считают каждое чтение против батареи —
    // опрашивать их чаще, чем раз в несколько секунд, незачем.
    uint32_t pollMs = 10000;
    // Master: посылать SND_NKE каждому прибору перед первым опросом. Так
    // прибор начинает счёт FCB и многотелеграммное чтение с начала.
    bool     initOnStart = true;
};

// Настройки BACnet/IP для канала. Свой адрес и порт — в net (host — интерфейс,
// port — UDP-порт, по умолчанию 47808).
struct BacnetConfig {
    // Куда слать широковещательные Who-Is и I-Am. 255.255.255.255 уходит в
    // одну сеть — ту, что Windows считает основной; адрес вида 192.168.1.255
    // точнее. Для проверки на одном компьютере годится и 127.0.0.1.
    std::string broadcast = "255.255.255.255";
    // На какой порт слать широковещательные. Сеть BACnet/IP — это один порт у
    // всех приборов (обычно 47808); отдельно он задаётся для случая, когда наш
    // собственный порт другой — например, клиент и прибор на одном компьютере.
    uint16_t broadcastPort = 47808;
    // Master: пауза между обходами приборов.
    uint32_t pollMs = 5000;
    // Master: подписываться на изменения (SubscribeCOV) и принимать
    // уведомления; опрос при этом продолжается, но может быть редким.
    bool     useCov = false;
    uint32_t covLifetimeS = 300;
    // Master: номер процесса подписчика — чтобы две программы на одном приборе
    // не отменяли подписки друг друга.
    uint32_t covProcessId = 1;
};

// Настройки EtherNet/IP для канала. Среда — TCP: сервер (адаптер) слушает порт
// 44818, клиент (сканер) к нему подключается.
struct EipConfig {
    // Master: пауза между обходами точек всех приборов канала.
    uint32_t pollMs = 1000;
    // Master: объединять запросы в Multiple_Service_Packet — один обмен вместо
    // десятка. Не все приборы это умеют; при отказе 0x08 программа сама
    // переходит на одиночные запросы.
    bool     packRequests = true;
    uint32_t maxPacked    = 8;
    // Master: оборачивать запросы в Unconnected_Send с маршрутом «плата, слот».
    // Слот задаётся у прибора; здесь — только общее разрешение.
    bool     useRoute = false;

    // Slave: отвечать на ListIdentity по UDP того же номера порта — так прибор
    // находят сканеры в сети. Выключается, если порт уже кем-то занят.
    bool     udpIdentity = true;
    // Таймаут неактивной сессии инкапсуляции, с (атрибут 13 объекта TCP/IP);
    // 0 — не закрывать.
    uint16_t inactivityS = 120;

    // Master: куда слать широковещательный ListIdentity при поиске приборов.
    std::string broadcast = "255.255.255.255";
};

// ------------------------------------------------------------ LinkConfig ----
struct LinkConfig {
    int         id      = 0;
    std::string name    = "Канал 1";
    LinkKind    kind    = LINK_SERIAL;
    Mode        mode    = MODE_RTU;    // для TCP допустимы MODE_TCP, MODE_RTU, MODE_ASCII
    Role        role    = ROLE_SLAVE;
    bool        enabled = true;
    bool        autoStart = true;

    ProtoKind    protocol = PROTO_MODBUS;

    SerialConfig serial;
    NetConfig    net;
    MbPlusConfig mbplus;
    IecConfig    iec;
    MbusConfig   mbus;
    BacnetConfig bacnet;
    EipConfig    eip;

    // Параметры master
    uint32_t responseTimeoutMs = 1000;
    uint32_t interFrameDelayMs = 0;    // пауза между запросами
    uint32_t reconnectMs       = 3000; // повтор подключения TCP
    int      retries           = 0;    // повторов при тайм-ауте
    // Не больше регистров в одном запросе; 0 — как в стандарте (125). Чтение
    // FC03/FC04 длиннее уходит частями (splitRegisterRead, по формату опроса),
    // запись FC16 длиннее не отправляется: по частям она не атомарна.
    uint16_t maxRegsPerRequest = 0;
    bool     retainTid         = true; // инкремент Transaction ID для TCP

    // Параметры slave
    uint32_t idleCloseMs       = 0;    // разрыв неактивных TCP-соединений

    std::string describe() const;
};

// ------------------------------------------------------------- LinkStats ----
struct LinkStats {
    std::atomic<uint64_t> tx{0}, rx{0};
    std::atomic<uint64_t> errCrc{0}, errTimeout{0}, errOther{0}, exceptions{0};
    std::atomic<uint64_t> ignored{0};
    std::atomic<int>      clients{0};
    std::atomic<bool>     running{false};
    std::atomic<bool>     connected{false};
    std::atomic<uint32_t> lastRoundTripUs{0};

    mutable std::mutex statusMtx;
    std::string status = "Остановлен";

    void setStatus(const std::string& s) {
        std::lock_guard g(statusMtx);
        status = s;
    }
    std::string getStatus() const {
        std::lock_guard g(statusMtx);
        return status;
    }
    void reset() {
        tx = rx = errCrc = errTimeout = errOther = exceptions = ignored = 0;
        lastRoundTripUs = 0;
    }
};

// --------------------------------------------------------------- PollDef ----
// Одно определение опроса на стороне master (аналог окна Modbus Poll).
struct PollDef {
    int         id       = 0;
    std::string name     = "Опрос 1";
    int         linkId   = 0;
    uint8_t     unitId   = 1;
    uint8_t     fc       = FC_READ_HOLDING;
    uint16_t    address  = 0;
    uint16_t    quantity = 10;
    uint32_t    periodMs = 1000;
    bool        enabled  = true;

    // Режим выполнения. Циклический — как было всегда. Однократный
    // («общий опрос») выполняется один раз при подключении канала и по
    // команде: так читают то, что не меняется — настройки, серийный номер,
    // карту устройства, — не занимая линию каждую секунду.
    ExchangeMode mode = XM_POLL;

    // Писать изменения значений в журнал событий. По умолчанию выключено:
    // опрос на 125 регистров с периодом 40 мс забил бы журнал за секунды, а
    // нужно это обычно по одному-двум определениям при наладке.
    bool traceChanges = false;

    // Для FC08 / FC43 / FC20 / FC24
    uint16_t sub1 = 0;      // подфункция диагностики, код чтения ident, номер файла
    uint16_t sub2 = 0;      // данные диагностики, id объекта, номер записи

    // Отображение
    Format    format = FMT_UNSIGNED;
    ByteOrder order  = BO_BIG;

    // Вид отдельных значений. У настоящего прибора в одном диапазоне лежат
    // рядом float, счётчик на два регистра и слово признаков, поэтому формат
    // «на весь опрос» годится только как исходный: строка окна опроса, как и
    // строка листа устройства, — это значение, и вид у неё свой. Ключ — адрес
    // первого регистра значения. Адреса без записи читаются в формате опроса
    // (format/order выше).
    struct Cell {
        Format    format = FMT_UNSIGNED;
        ByteOrder order  = BO_BIG;
    };
    std::map<uint16_t, Cell> cells;

    // Строка окна опроса: одно значение.
    struct Row {
        uint16_t  addr   = 0;
        uint8_t   span   = 1;              // сколько регистров занимает
        Format    format = FMT_UNSIGNED;
        ByteOrder order  = BO_BIG;
        bool      own    = false;          // вид задан этой строке, а не взят у опроса
    };
    // Раскладка регистрового опроса на значения. Для битовых функций — по
    // строке на бит. Значение, которому не хватило места до конца опроса,
    // показывается словами без знака: половина float — не число.
    std::vector<Row> layout() const;
    // Задать вид значению, начинающемуся с addr (адрес должен быть началом
    // строки раскладки). Длинное значение забирает соседние адреса, короткое —
    // освобождает; освобождённые и «недобранные» адреса становятся отдельными
    // словами, чтобы строки ниже не съезжали. false — значение не помещается в
    // опрос или адрес не начало строки.
    bool setCell(uint16_t addr, Format f, ByteOrder o);
    // Вернуть значению вид опроса (снять собственный).
    void clearCell(uint16_t addr) { cells.erase(addr); }
    // Убрать записи вида, оказавшиеся вне диапазона опроса (после смены адреса
    // или количества).
    void pruneCells();
    // Чтение частями для канала с пределом регистров в запросе: части идут по
    // границам значений раскладки. Пусто — одно из значений длиннее предела.
    std::vector<RegChunk> chunks(uint16_t limit) const;

    // Пояснения к точкам опроса по абсолютному адресу регистра (бита): «насос
    // П-1», «уставка давления». Ключ — адрес, а не смещение в опросе: если
    // начало опроса сдвинуть, пояснение остаётся у своего регистра.
    std::map<uint16_t, std::string> comments;

    std::string comment(uint16_t addr) const {
        auto it = comments.find(addr);
        return it == comments.end() ? std::string() : it->second;
    }
    void setComment(uint16_t addr, const std::string& text) {
        if (text.empty()) comments.erase(addr);
        else              comments[addr] = text;
    }

    Table table() const {
        switch (fc) {
            case FC_READ_COILS:           return TBL_COIL;
            case FC_READ_DISCRETE_INPUTS: return TBL_DISCRETE;
            case FC_READ_INPUT:           return TBL_INPUT;
            default:                      return TBL_HOLDING;
        }
    }
    bool isBitFc() const { return fc == FC_READ_COILS || fc == FC_READ_DISCRETE_INPUTS; }
};

// ------------------------------------------------------------- PollState ----
struct PollState {
    mutable std::mutex    mtx;
    std::vector<uint16_t> regs;      // для регистровых функций
    std::vector<uint8_t>  bits;      // 0/1 для битовых
    std::vector<uint8_t>  raw;       // сырой ответ для «прочих» функций

    uint64_t tx = 0, rx = 0, errs = 0, timeouts = 0, excs = 0;
    uint8_t  lastExc = 0;
    std::string lastError;
    uint32_t lastUs = 0, minUs = 0xFFFFFFFFu, maxUs = 0;
    double   avgUs = 0;
    bool     valid = false;
    uint64_t lastOkMs = 0;
    uint64_t nextDueUs = 0;

    // Выполнить однократное определение («общий опрос»). Ставится при
    // подключении канала и по команде пользователя.
    std::atomic<bool> trigger{false};

    // Качество и время ответа. У Modbus они общие на весь опрос, а не на
    // каждый регистр: ответ либо пришёл целиком и верен, либо не пришёл —
    // отдельного признака достоверности у регистра в протоколе нет. У 104 и
    // DNP3 будет наоборот, и там качество ляжет на точку (TagStore).
    TagQuality quality;
    uint64_t   timeUs     = 0;    // когда получен ответ, UTC, микросекунды
    TimeSource timeSource = TS_LOCAL;

    void resetStats() {
        std::lock_guard g(mtx);
        tx = rx = errs = timeouts = excs = 0;
        lastExc = 0;
        lastError.clear();
        lastUs = 0; minUs = 0xFFFFFFFFu; maxUs = 0; avgUs = 0;
        valid = false;
        quality = TagQuality();
        timeUs = 0;
        timeSource = TS_LOCAL;
    }
};

// ---------------------------------------------------------- WriteRequest ----
// Ручная запись из интерфейса — ставится в очередь каналу и выполняется
// между циклами опроса.
struct WriteRequest {
    int      linkId  = 0;
    uint8_t  unitId  = 1;
    uint8_t  fc      = FC_WRITE_SINGLE_REG;
    uint16_t address = 0;
    uint16_t quantity = 1;
    std::vector<uint16_t> regs;
    std::vector<uint8_t>  bits;
    uint16_t andMask = 0xFFFF, orMask = 0x0000;
    uint16_t sub1 = 0, sub2 = 0;
    // Для FC23: что читать в том же запросе. 0 — читать по адресу записи.
    uint16_t readAddress = 0, readQuantity = 0;

    std::atomic<int> state{0};      // 0 — в очереди, 1 — успех, 2 — ошибка
    std::string      error;
    std::mutex       mtx;
};

// ------------------------------------------------------------- WriteDef -----
// Определение записи — полный аналог определения опроса, только в обратную
// сторону. Живёт в проекте, показывается в дереве, значения правятся прямо в
// таблице и сохраняются в файл. Отправляется по команде или по периоду.
struct WriteDef {
    int         id       = 0;
    std::string name     = "Запись";
    int         linkId   = 0;
    uint8_t     unitId   = 1;
    uint8_t     fc       = FC_WRITE_MULTI_REGS;
    uint16_t    address  = 0;
    uint16_t    quantity = 1;
    bool        enabled  = true;

    // Периодическая отправка: false — только по команде «Отправить».
    bool     periodic = false;
    uint32_t periodMs = 1000;

    // Для FC22 (маскированная запись).
    uint16_t andMask = 0xFFFF, orMask = 0x0000;
    // Для FC23 — откуда читать в том же запросе.
    uint16_t readAddress = 0, readQuantity = 0;

    // Значения к отправке. Длина держится равной quantity.
    std::vector<uint16_t> regs;
    std::vector<uint8_t>  bits;

    // Отображение в таблице: вид значений, которым свой не задан.
    Format    format = FMT_UNSIGNED;
    ByteOrder order  = BO_BIG;

    // Вид отдельных значений — то же, что PollDef::cells: в одной записи
    // рядом уходят уставка float, счётчик на два регистра и слово признаков.
    // Ключ здесь — номер регистра от начала записи, а не адрес, как у опроса:
    // значения записи лежат списком и переезжают вместе с её началом, и вид с
    // пояснением должны переезжать вместе с ними.
    std::map<uint16_t, PollDef::Cell> cells;
    // Пояснения к значениям — по тому же номеру от начала записи.
    std::map<uint16_t, std::string> comments;

    // Пояснение значения по его адресу.
    std::string comment(uint16_t addr) const {
        auto it = comments.find(uint16_t(addr - address));
        return (addr < address || it == comments.end()) ? std::string() : it->second;
    }
    void setComment(uint16_t addr, const std::string& text) {
        if (addr < address) return;
        if (text.empty()) comments.erase(uint16_t(addr - address));
        else              comments[uint16_t(addr - address)] = text;
    }

    static bool fcIsBit(uint8_t fc) {
        return fc == FC_WRITE_SINGLE_COIL || fc == FC_WRITE_MULTI_COILS;
    }
    // Функция пишет слова (06, 16, 23): только у них есть тип, порядок байт и
    // биты слова. У маскированной записи (22) значений нет вовсе.
    bool hasWords() const {
        return fc == FC_WRITE_SINGLE_REG || fc == FC_WRITE_MULTI_REGS || fc == FC_RW_MULTI_REGS;
    }
    // Раскладка значений записи по строкам и задание вида значения — по тем
    // же правилам, что у определения опроса. Адреса здесь настоящие (как в
    // таблице), в номера от начала записи их переводят сами функции.
    std::vector<PollDef::Row> layout() const;
    bool setCell(uint16_t addr, Format f, ByteOrder o);
    void pruneCells();
    bool  isBitFc() const { return fcIsBit(fc); }
    Table table()   const { return isBitFc() ? TBL_COIL : TBL_HOLDING; }
    // Сколько значений имеет смысл для этой функции.
    uint16_t effectiveQuantity() const {
        if (fc == FC_WRITE_SINGLE_REG || fc == FC_WRITE_SINGLE_COIL) return 1;
        if (fc == FC_MASK_WRITE_REG) return 0;
        return quantity ? quantity : 1;
    }
    void normalize() {
        const uint16_t n = effectiveQuantity();
        quantity = n ? n : quantity;
        if (isBitFc()) { bits.resize(n, 0); regs.clear(); }
        else           { regs.resize(n, 0); bits.clear(); }
        // Вид значений, оказавшихся вне диапазона или у функции без слов.
        if (hasWords()) pruneCells();
        else            cells.clear();
    }
};

// ------------------------------------------------------------ WriteState ----
struct WriteState {
    mutable std::mutex mtx;
    uint64_t tx = 0, ok = 0, errs = 0, excs = 0;
    uint8_t  lastExc = 0;
    std::string lastError;
    uint32_t lastUs = 0;
    uint64_t lastOkMs = 0;
    uint64_t nextDueUs = 0;
    // Разовая отправка по команде интерфейса.
    std::atomic<bool> trigger{false};
    // Счётчик завершённых отправок — интерфейс по нему видит результат.
    std::atomic<uint64_t> doneSeq{0};

    void resetStats() {
        std::lock_guard g(mtx);
        tx = ok = errs = excs = 0;
        lastExc = 0;
        lastError.clear();
        lastUs = 0;
    }
};

// ----------------------------------------------------------------- Project --
class Project {
public:
    std::string fileName;
    std::string title = "Новый проект";
    bool        dirty = false;

    std::vector<LinkConfig>                   links;
    std::vector<std::unique_ptr<SlaveDevice>> devices;
    std::vector<PollDef>                      polls;
    // shared_ptr, а не unique_ptr: рабочий поток берёт ссылку на состояние под
    // cfgMtx и продолжает работать с ним после снятия блокировки — объект
    // должен пережить удаление опроса из списка.
    std::vector<std::shared_ptr<PollState>>   pollStates;   // параллельно polls
    std::vector<WriteDef>                     writes;
    std::vector<std::shared_ptr<WriteState>>  writeStates;  // параллельно writes

    TrafficLog traffic;
    EventLog   events;

    // Защищает СТРУКТУРУ проекта (списки каналов, устройств, опросов) от
    // изменений во время работы движков. Содержимое конкретного устройства
    // защищено собственным SlaveDevice::mtx; порядок захвата всегда
    // cfgMtx -> device.mtx.
    //
    // Мьютекс рекурсивный: интерфейс захватывает его повторно из того же
    // потока — обработчик извещения списка или дерева, вызванный изнутри
    // правки под блокировкой, снова читает проект. С обычным std::mutex это
    // работало только там, где он устроен как критическая секция Windows
    // (MinGW с потоками win32); сборка MSVC или MinGW с потоками posix
    // зависала на первом же перестроении дерева.
    mutable std::recursive_mutex cfgMtx;

    // RAII-обёртка для любых структурных правок проекта из интерфейса.
    // Пример:  { Project::Edit e(proj); proj.addDefaultDevice(id); }
    struct Edit {
        explicit Edit(Project& p) : lk(p.cfgMtx) {}
        std::unique_lock<std::recursive_mutex> lk;
    };

    Project();

    int  nextLinkId()   { return ++lastLinkId_; }
    int  nextDeviceId() { return ++lastDeviceId_; }
    int  nextPollId()   { return ++lastPollId_; }
    int  nextWriteId()  { return ++lastWriteId_; }
    void bumpIds();

    LinkConfig*  findLink(int id);
    SlaveDevice* findDevice(int id);
    int          pollIndexById(int id) const;
    int          writeIndexById(int id) const;

    // Устройства, обслуживаемые каналом (linkId == -1 означает «на всех каналах»).
    std::vector<SlaveDevice*> devicesForLink(int linkId);
    // Устройство по Unit ID на канале; nullptr — адрес не наш.
    SlaveDevice* deviceFor(int linkId, uint8_t unitId);

    void addDefaultLink();
    void addDefaultDevice(int linkId);
    void addDefaultPoll(int linkId);
    void addDefaultWrite(int linkId);
    void removeLink(int id);
    void removeDevice(int id);
    void removePoll(int id);
    void removeWrite(int id);
    void clear();

    LinkStats& statsFor(int linkId);

private:
    int lastLinkId_ = 0, lastDeviceId_ = 0, lastPollId_ = 0, lastWriteId_ = 0;
    std::mutex statsMtx_;
    std::vector<std::pair<int, std::unique_ptr<LinkStats>>> stats_;
};

}  // namespace mb
