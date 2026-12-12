// EtherNet/IP (CIP поверх TCP) — обе роли.
//
//   * Slave — адаптер: слушает TCP 44818, регистрирует сессии инкапсуляции и
//     отвечает на явные запросы (explicit messaging). Объекты: Identity (1),
//     Message Router (2), Assembly (4), Connection Manager (6, только
//     Unconnected_Send), TCP/IP Interface (0xF5), Ethernet Link (0xF6) и
//     объекты изготовителя — их атрибуты задаются точками устройства.
//     Дополнительно по UDP того же номера порта отвечает на ListIdentity,
//     чтобы прибор находили сканеры.
//   * Master — сканер: подключается к адаптеру, регистрирует сессию, читает
//     паспорт прибора и опрашивает точки (атрибуты, сборки, теги Logix),
//     пишет значения по команде из окна мастера. Несколько запросов
//     объединяются в Multiple_Service_Packet; если прибор его не знает —
//     программа сама переходит на одиночные запросы.
//
// Чего здесь нет и почему:
//   * неявный обмен (class 0/1 по UDP 2222, Forward_Open) — для него нужен
//     реальный циклический трафик и соглашение о сборках с обеих сторон;
//     сборки читаются и пишутся явными запросами;
//   * сегментация CIP и фрагментированное чтение сверх одного запроса: тег
//     длиннее одного ответа читается службой Read Tag Fragmented по частям;
//   * структуры и массивы Logix: из списка тегов берутся только одиночные
//     значения простых типов, структуры и массивы пропускаются с записью в
//     журнал — читать их значения по шаблону пока нечем.
//
// Чего мы о себе не знаем и не выдумываем: MAC-адрес и скорость интерфейса
// (объект Ethernet Link) программе недоступны — в этих атрибутах нули, и это
// честнее придуманного адреса. Смысл отдельных битов Interface flags в
// открытых источниках не подтверждён — там тоже нуль.
#pragma once

#include "../core/protocol.h"
#include "../core/project.h"
#include "../io/socket.h"
#include "eip/eipcodec.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mb {

class SlaveDevice;
struct EipPoint;

class EipSession : public IProtocolSession {
public:
    explicit EipSession(const SessionContext& ctx) : ctx_(ctx) {}
    void run(IChannel& ch) override;

private:
    // --- общее
    bool stop() const { return ctx_.host.shouldStop(); }
    void note(const std::string& text, uint16_t flags = 0);
    void logPacket(uint8_t dir, const uint8_t* p, size_t n, uint16_t flags = 0);
    std::vector<SlaveDevice*> linkDevices();
    bool sendPacket(const eip::Bytes& pkt, uint16_t flags = 0);
    // Прочитать один пакет инкапсуляции целиком. Коды возврата — CH_*;
    // >0 — пакет получен.
    int  readPacket(int timeoutMs, eip::Header& h, eip::Bytes& data);
    eip::Identity identityOf(const SlaveDevice& d) const;

    // --- адаптер
    void serverLoop();
    SlaveDevice* deviceForSlot(int slot);          // -1 — любой (первый)
    void onCommand(const eip::Header& h, const eip::Bytes& data);
    // Разобрать и выполнить запрос Message Router. Возвращает готовый ответ.
    eip::Bytes serveCip(const eip::Bytes& cip, SlaveDevice* dev, int depth);
    eip::Bytes serveRequest(const eip::Request& q, SlaveDevice* dev, int depth);
    uint8_t    getAttr(SlaveDevice& d, const eip::Path& path, eip::Bytes& out);
    uint8_t    setAttr(SlaveDevice& d, const eip::Path& path, const uint8_t* p, size_t n);
    uint8_t    classAttr(const SlaveDevice& d, uint16_t cls, uint16_t attr, eip::Bytes& out);
    uint8_t    serveTag(SlaveDevice& d, const eip::Request& q, const eip::Path& path,
                        eip::Bytes& out);
    void       udpIdentityOpen();
    void       udpIdentityService();

    // --- сканер
    void clientLoop();
    bool openSession();
    void closeSession();
    // Один обмен: запрос CIP → ответ. why объясняет неудачу; fatal — связь
    // кончилась и сессию надо завершить.
    bool transact(const SlaveDevice& d, const eip::Bytes& cip, eip::Response& resp,
                  std::string& why, bool& fatal);
    // Запрос, уже обёрнутый маршрутом прибора, если он нужен.
    eip::Bytes routed(const SlaveDevice& d, const eip::Bytes& cip);
    bool readIdentity(SlaveDevice& d);
    // Прочитать список тегов контроллера (Logix) и завести для них точки.
    bool readTagList(SlaveDevice& d);
    void pollDevice(SlaveDevice& d);
    bool readOne(SlaveDevice& d, const eip::Bytes& cip, eip::Response& resp, const char* what,
                 bool& fatal);
    bool writePoint(SlaveDevice& d, EipPoint& p, double v, std::string& why);
    bool readPoint(SlaveDevice& d, EipPoint& p, std::string& why);
    void markStale(SlaveDevice& d, const std::string& why);
    void serviceCommands();
    void runCommand(const ProtoCommand& c);
    bool haveCommands();
    void runScan();

    SessionContext ctx_;
    IChannel*      ch_ = nullptr;
    eip::Bytes     rx_;          // недобранный поток: пакет приходит частями

    // Адаптер: описатель выданной сессии (0 — ещё не регистрировали).
    uint32_t  srvSession_ = 0;
    uint64_t  lastRxUs_   = 0;
    UdpSocket udp_;
    bool      udpTried_   = false;

    // Сканер: описатель сессии, счётчик контекста и состояние приборов.
    uint32_t  session_ = 0;
    uint64_t  ctxCounter_ = 1;
    struct DevState {
        bool     packing = true;      // прибор понимает Multiple_Service_Packet
        bool     identityDone = false;
        uint64_t nextIdentityUs = 0;
        bool     tagsDone = false;
    };
    std::map<const SlaveDevice*, DevState> st_;
    DevState& state(const SlaveDevice& d) { return st_[&d]; }
};

class EipProtocol : public IProtocol {
public:
    const char* name() const override { return "EtherNet/IP"; }
    ProtocolSessionPtr makeSession(const SessionContext& ctx) override {
        return ProtocolSessionPtr(new EipSession(ctx));
    }
};

}  // namespace mb
