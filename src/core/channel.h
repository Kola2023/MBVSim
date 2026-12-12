// Канал связи — нижний слой обмена: среда, по которой ходят байты, и то,
// откуда эта среда берётся. Канал ничего не знает о протоколе: он не разбирает
// кадры, не считает контрольные суммы и не различает запрос и ответ.
//
// Слой разделён надвое:
//   * IChannel       — уже открытая двусторонняя линия (COM-порт, установленное
//                      TCP-соединение, в будущем — сессия Modbus Plus);
//   * IChannelSource — то, откуда линии появляются: порт открывается, клиент
//                      подключается, сервер принимает входящие соединения.
//
// Источник нужен затем, чтобы рабочий поток канала был один на все виды связи.
// Раньше на каждый вид был свой цикл (runSerial, runTcpServer, runTcpClient) и
// три почти одинаковых куска кода расходились при каждой правке.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace mb {

struct LinkConfig;   // project.h

// Что умеет среда. Протокол смотрит сюда, чтобы не задавать вопросов, на
// которые у канала нет ответа: например, у сокета нет понятия «пауза на линии».
struct ChannelCaps {
    bool     stream     = true;   // байтовый поток без готовых границ сообщений
    bool     idleDetect = false;  // среда сама отмечает паузу после посылки
    bool     multidrop  = false;  // на одной среде несколько абонентов
    bool     halfDuplex = false;  // приём и передача разделены во времени
    uint32_t maxFrame   = 260;    // наибольшая посылка, байт
};

// Коды возврата read(). Значения совпадают с прежним IStream, чтобы поведение
// сессий не изменилось: -2 от COM-порта по-прежнему попадает в «n <= 0».
enum : int {
    CH_TIMEOUT = 0,    // данных не было (среда может вернуть и -2)
    CH_ERROR   = -1,   // сбой среды; смертелен ли он — решает errorIsFatal()
    CH_CANCEL  = -3,   // ожидание прервано снаружи
};

class IChannel {
public:
    virtual ~IChannel() {}

    virtual const ChannelCaps& caps() const = 0;

    // >0 — принято байт, иначе один из кодов выше.
    virtual int read(uint8_t* buf, int cap, int timeoutMs) = 0;
    // Наступила ли пауза на линии сразу после последнего чтения. Это свойство
    // среды — молчание линии, а не признак конца кадра: Modbus RTU использует
    // его как границу кадра, другим протоколам он не нужен, поэтому флаг и
    // убран из сигнатуры чтения.
    virtual bool idleAfterRead() const { return false; }

    virtual int  write(const uint8_t* buf, int len) = 0;
    virtual bool alive() const = 0;
    virtual void close() {}
    virtual void purge() {}

    // Прервать незавершённый обмен и начать с чистого листа.
    //
    // Зачем это отдельно от purge(). purge() выбрасывает то, что уже пришло, а
    // reset() нужен против того, что ещё в пути. В средах без номера транзакции
    // — а Modbus Plus именно такая — опоздавший ответ на прошлый запрос ничем
    // не отличается от ответа на текущий: он придёт уже после очистки очереди и
    // будет принят за свой. Дальше все ответы едут на один запрос назад, и сам
    // по себе сдвиг не проходит. Поэтому после тайм-аута среда обязана сбросить
    // разговор целиком. Там, где номер транзакции есть (TCP) или где чужой ответ
    // невозможен, это пустышка.
    virtual bool reset(std::string& err) { (void)err; return true; }

    // Каким адресом подписывать сообщения, если в протоколе адресного поля нет.
    // У Modbus Plus адресует маршрут, а не байт в кадре, и этот адрес знает
    // только канал. 0 — подсказки нет, адрес берётся из самого кадра.
    virtual uint8_t unitHint() const { return 0; }

    virtual const char* peer() const { return ""; }
    virtual const char* lastError() const { return ""; }

    // Для сокета ошибка чтения означает разрыв соединения и завершает сессию.
    // Для COM-порта это может быть кратковременный сбой драйвера — сессия
    // продолжается, порт переоткрывается только после серии ошибок подряд.
    virtual bool errorIsFatal() const { return true; }
};

using ChannelPtr = std::shared_ptr<IChannel>;

// Адрес в датаграммной среде: IPv4 и порт в порядке узла.
struct NetPeer {
    uint32_t ip   = 0;
    uint16_t port = 0;
    bool operator==(const NetPeer& o) const { return ip == o.ip && port == o.port; }
    bool operator!=(const NetPeer& o) const { return !(*this == o); }
};

// Датаграммная среда (UDP). Поток байт без адресов ей не подходит: у каждой
// посылки свой отправитель, а ответ может уйти и одному, и всем сразу. Канал
// такой среды реализует и IChannel (чтобы рабочий поток был прежним), и этот
// интерфейс; протокол, которому важны адреса, — BACnet/IP — получает его через
// dynamic_cast.
class IDatagramChannel {
public:
    virtual ~IDatagramChannel() {}
    // >0 — принято, иначе один из кодов CH_*.
    virtual int recvFrom(uint8_t* buf, int cap, int timeoutMs, NetPeer& from) = 0;
    virtual int sendTo(const uint8_t* buf, int len, const NetPeer& to) = 0;
    virtual uint16_t localPort() const = 0;
};

// --------------------------------------------------------------- Источник ---

// Как источник ведёт себя между попытками. Вынесено в данные, чтобы рабочий
// цикл остался один и не содержал «если это COM-порт, то…».
struct SourcePolicy {
    uint32_t    retryDelayMs   = 2000;   // пауза после неудачной попытки
    uint32_t    afterSessionMs = 500;    // пауза после завершения сессии
    bool        failureIsError = false;  // считать неудачу ошибкой в статистике
    std::string pendingNote;             // состояние перед очередной попыткой
    std::string afterSessionNote;        // состояние после завершения сессии
};

// Чем закончилось ожидание очередного канала.
enum SourceWait {
    SRC_CHANNEL,   // канал получен
    SRC_IDLE,      // пока ничего, можно спросить снова
    SRC_RETRY,     // попытка не удалась: выдержать паузу и повторить
    SRC_CLOSED,    // источник исчерпан, поток канала завершается
};

// Полученный канал вместе с подписями для журнала.
struct ChannelSlot {
    ChannelPtr  ch;
    std::string openNote;    // «COM3 открыт: …», «Соединён с …», «Подключился …»
    std::string closeNote;   // «Отключился …» либо пусто
};

class IChannelSource {
public:
    virtual ~IChannelSource() {}

    // Быстрая проверка доступности ресурса до запуска потока: она даёт
    // пользователю ошибку сразу, а не через журнал.
    virtual bool probe(std::string& err) { (void)err; return true; }

    virtual bool open(std::string& err) = 0;
    virtual void close() = 0;

    // true — источник отдаёт несколько каналов одновременно (TCP-сервер).
    virtual bool multi() const { return false; }
    // Подпись состояния сразу после open (TCP-сервер: «Слушает …»).
    virtual std::string describe() const { return {}; }
    virtual SourcePolicy policy() const { return {}; }

    // Ждать очередной канал не дольше timeoutMs.
    virtual SourceWait next(int timeoutMs, ChannelSlot& out, std::string& err) = 0;
};

using ChannelSourcePtr = std::unique_ptr<IChannelSource>;

// Создать источник каналов для настроек канала; nullptr — вид канала не
// поддерживается. Объявлено здесь, а сделано в `src/io/channels.cpp`: так ядро
// пользуется средами, ничего о них не зная, и правило «зависимости только
// сверху вниз» остаётся в силе. Ссылка на cfg должна пережить источник —
// источник читает настройки при каждой попытке, поэтому правки применяются без
// перезапуска канала.
ChannelSourcePtr makeChannelSource(const LinkConfig& cfg);

}  // namespace mb
