// BACnet/IP (ANSI/ASHRAE 135, приложение J) — обе роли.
//
//   * Slave — эмулируемый прибор BACnet: объект Device и список точек канала.
//     Отвечает на Who-Is (I-Am), ReadProperty, ReadPropertyMultiple (в том
//     числе «all»), WriteProperty с массивом приоритетов и SubscribeCOV — с
//     уведомлениями об изменениях, подтверждаемыми и нет. На одном UDP-порту —
//     один прибор: так устроен BACnet/IP, адрес прибора — это IP и порт.
//   * Master — клиент: поиск приборов (Who-Is), чтение списка объектов,
//     опрос через ReadPropertyMultiple (если прибор его не знает — через
//     ReadProperty), подписка на изменения, запись из окна мастера.
//
// Сегментация не поддерживается ни в какую сторону — и честно объявлена так в
// I-Am и в свойстве segmentationSupported. Всё, что не влезает в одну APDU,
// получает Abort «segmentation not supported», и клиент переходит на чтение
// по одному элементу массива.
#pragma once

#include "../core/protocol.h"
#include "../core/project.h"
#include "bacnet/baccodec.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mb {

class SlaveDevice;
struct BacObject;

class BacnetSession : public IProtocolSession {
public:
    explicit BacnetSession(const SessionContext& ctx) : ctx_(ctx) {}
    void run(IChannel& ch) override;

    // Куда отвечать: IP и порт, а если собеседник за маршрутизатором — ещё
    // его сеть и адрес в ней.
    struct Addr {
        NetPeer    peer;
        uint16_t   net = 0;
        bac::Bytes mac;
    };

private:
    // Разобранное входящее сообщение.
    struct Packet {
        Addr        from;
        bool        broadcast = false;
        bac::Npdu   npdu;
        bac::Apdu   apdu;          // apdu.data указывает в body
        bac::Bytes  body;
        bool        isApdu = false;
    };

    // Чем кончился запрос, если не ответом.
    enum { TX_OK = 0, TX_TIMEOUT, TX_ERROR, TX_REJECT, TX_ABORT, TX_LOCAL };
    struct TxFail {
        int      kind = TX_OK;
        uint32_t code = 0;         // код ошибки или причина Reject/Abort
    };

    // --- общее
    bool send(const Addr& to, bool broadcast, const bac::Bytes& apdu, bool expectReply);
    // Принять и разобрать одно сообщение. false — ничего (или не BACnet).
    bool receive(int timeoutMs, Packet& pk);
    void logPacket(uint8_t dir, const NetPeer& peer, const uint8_t* p, size_t n, uint16_t flags);
    void note(const std::string& text, uint16_t flags = 0);
    bool stop() const { return ctx_.host.shouldStop(); }
    std::vector<SlaveDevice*> linkDevices();

    // --- Slave
    void serverLoop();
    SlaveDevice* serverDevice();
    void sendIAm(SlaveDevice& d, const Addr* also);
    void onServerPacket(const Packet& pk);
    void onConfirmed(SlaveDevice& d, const Packet& pk);
    void replyError(const Packet& pk, uint32_t cls, uint32_t code);
    void replyReject(const Packet& pk, uint8_t reason);
    void replyAbort(const Packet& pk, uint8_t reason);
    // Ответ, который может не влезть в APDU собеседника.
    void replyAck(const Packet& pk, const bac::Bytes& body);
    bool readProp(SlaveDevice& d, uint32_t obj, const bac::PropRef& ref, bac::Bytes& out,
                  uint32_t& cls, uint32_t& code);
    bool writeProp(SlaveDevice& d, const bac::WriteProp& w, uint32_t& cls, uint32_t& code);
    std::vector<uint32_t> propList(const SlaveDevice& d, uint32_t obj, bool all);
    bool objectExists(const SlaveDevice& d, uint32_t obj);
    void onSubscribe(SlaveDevice& d, const Packet& pk);
    void covService(SlaveDevice& d, bool force);

    struct Sub {
        Addr     to;
        uint32_t processId = 0;
        uint32_t obj = 0;
        bool     confirmed = false;
        uint64_t expiresUs = 0;        // 0 — бессрочно
        bool     sent = false;
        double   lastPv = 0.0;
        uint8_t  lastFlags = 0;
    };
    std::vector<Sub> subs_;
    uint64_t         nextCovUs_ = 0;

    // --- Master
    struct DevState {
        bool     addrOk = false;
        Addr     addr;
        bool     rpm = true;           // прибор понимает ReadPropertyMultiple
        uint64_t nextResolveUs = 0;
        std::map<uint32_t, uint64_t> covRenewUs;   // объект → когда продлить
    };
    void clientLoop();
    void onIAm(const bac::IAm& a, const Addr& from);
    void onCov(const bac::CovNotification& c);
    bool resolve(SlaveDevice& d, DevState& st);
    // Запрос с подтверждением. resp — поля ответа; type — PDU_SIMPLE_ACK или
    // PDU_COMPLEX_ACK. false — ошибка, отказ, тайм-аут; why объясняет.
    bool transact(const Addr& to, uint32_t maxApdu, uint8_t service, const bac::Bytes& payload,
                  bac::Bytes& resp, std::string& why, TxFail* fail = nullptr);
    // Прочитать несколько свойств объекта: через RPM, а если прибор его не
    // знает — по одному. В got — то, что прочиталось. false — прибор молчит.
    bool readProps(SlaveDevice& d, DevState& st, uint32_t obj, const std::vector<uint32_t>& props,
                   std::vector<std::pair<uint32_t, bac::Bytes>>& got);
    void onUnsolicited(const Packet& pk);
    void pump(uint32_t ms);
    bool readObjectList(SlaveDevice& d, DevState& st);
    void readObjectShape(SlaveDevice& d, DevState& st, uint32_t obj);
    void pollDevice(SlaveDevice& d, DevState& st);
    void subscribeCov(SlaveDevice& d, DevState& st);
    void markStale(SlaveDevice& d, const std::string& why);
    void storeValue(SlaveDevice& d, uint32_t obj, const bac::Bytes& value, uint8_t* flags);
    void runScan();
    bool haveCommands();
    void serviceCommands();
    void runCommand(const ProtoCommand& c);
    DevState& state(const SlaveDevice& d) { return st_[&d]; }

    SessionContext    ctx_;
    IChannel*         ch_ = nullptr;
    IDatagramChannel* dg_ = nullptr;
    NetPeer           bcast_;
    uint8_t           invoke_ = 1;
    std::map<const SlaveDevice*, DevState> st_;
    std::vector<bac::IAm> scanHeard_;
    std::vector<Addr>     scanFrom_;
    bool              scanning_ = false;

    // Свои широковещательные посылки приходят обратно — их узнаём и не
    // показываем как чужие.
    bac::Bytes lastBcast_;
    uint64_t   lastBcastUs_ = 0;
};

class BacnetProtocol : public IProtocol {
public:
    const char* name() const override { return "BACnet/IP"; }
    ProtocolSessionPtr makeSession(const SessionContext& ctx) override {
        return ProtocolSessionPtr(new BacnetSession(ctx));
    }
};

}  // namespace mb
