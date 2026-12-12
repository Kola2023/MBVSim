// Виртуальная сеть Modbus Plus — поверх TCP.
//
// Зачем. Настоящая сеть Modbus Plus соединяет разные устройства, и проверять
// надо ровно это: две копии MBVSim, MBVSim со шлюзом, программы на разных
// компьютерах. Виртуальная сеть даёт то же самое без платы.
//
// Сеть одна, и у неё есть адрес. Раньше сетей было две — одна внутри процесса,
// другая поверх TCP, — и выбирать между ними приходилось пользователю, не
// зная разницы; заодно два почти одинаковых пути успели разойтись в поведении,
// и одна ошибка нашлась ровно в этом зазоре. Теперь путь один, а «насколько
// далеко видно» — это просто адрес: 127.0.0.1 — в пределах своего компьютера,
// чужой адрес — между машинами. Код от этого не меняется вовсе.
//
// Как устроено. У среды есть место, где она сходится: узел-держатель. Кто
// первым занял адрес и порт, тот и держит сеть; остальные к нему подключаются.
// Держатель при этом ничем не особеннее прочих — он подключается к самому себе
// таким же клиентом, и путь сообщения у всех один и тот же. Так меньше кода и,
// главное, меньше разницы между «у себя» и «по сети»: ошибка, которая вылезет
// на двух компьютерах, вылезет и на одном.
//
// Что это по-прежнему НЕ эмулирует: маркерное кольцо, тайминги MB+, Peer Cop,
// глобальные данные. Только то, что видит через драйвер прикладная программа —
// сообщения, адресованные маршрутом. И по-прежнему не проверяет вызовы
// netlib.dll: их подтвердит только живой адаптер.
#pragma once

#include "../core/channel.h"
#include "../core/types.h"
#include "mbplus.h"
#include "socket.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace mb {
namespace mbpv {

// Адрес сети: где сходится общая среда.
struct NetAddr {
    std::string host = "127.0.0.1";
    uint16_t    port = 5010;

    std::string text() const { return host + ":" + std::to_string(port); }
    bool operator<(const NetAddr& o) const {
        if (host != o.host) return host < o.host;
        return port < o.port;
    }
};

// Куда отвечать: соединение плюс точка внутри него. Пара однозначна во всём
// сети, и по ней слейв отвечает именно тому, кто спросил, — даже если
// спрашивавший на другом компьютере.
struct PeerId {
    uint32_t conn = 0;
    uint32_t endpoint = 0;
    bool valid() const { return conn || endpoint; }
};

// Ящик входящих одной точки: сюда складывается всё, что пришло этой точке.
// Отправитель запомнен адресом, а не указателем, — отвечать можно и на другую
// машину.
class Inbox {
public:
    void deliver(const uint8_t* data, int len, PeerId from);
    // >0 — принято, 0 — ничего, <0 — закрыт.
    int  take(uint8_t* buf, int cap, int timeoutMs);
    PeerId lastFrom();
    void drain();
    void close();
    bool alive() const;

private:
    struct Msg { std::vector<uint8_t> data; PeerId from; };
    mutable std::mutex      mtx_;
    std::condition_variable cv_;
    std::deque<Msg>         inbox_;
    PeerId                  lastFrom_;
    bool                    open_ = true;
};

using InboxPtr = std::shared_ptr<Inbox>;

// --------------------------------------------------------------------- Сеть --
// Один объект на адрес. Держит подключение к сети и, если досталось,
// держит саму сеть.
class Net {
public:
    // Получить сеть по адресу; подключение поднимается при первом обращении.
    static std::shared_ptr<Net> get(const NetAddr& addr);

    ~Net();

    // Занять путь слейва во всей сети. Занят другим — отказ с причиной, так
    // же как на настоящем адаптере.
    InboxPtr claimSlave(uint8_t node, bool programPath, uint8_t path,
                        uint32_t& endpointId, std::string& err);
    void releaseSlave(uint32_t endpointId, uint8_t node, bool programPath, uint8_t path);

    // Завести точку для мастера: её никто не ищет, ответ приходит туда, откуда
    // пришёл запрос.
    InboxPtr makeMaster(uint32_t& endpointId);
    void     dropEndpoint(uint32_t endpointId);

    // Послать запрос по маршруту. false — сеть недоступна; «никто не
    // отозвался» ошибкой не считается: для мастера это обычный тайм-аут.
    bool sendTo(uint8_t node, bool programPath, uint8_t path, uint32_t fromEndpoint,
                const uint8_t* data, int len, std::string& err);
    // Ответить тому, кто спросил.
    bool replyTo(PeerId to, uint32_t fromEndpoint, const uint8_t* data, int len,
                 std::string& err);

    bool connected() const { return connected_.load(); }
    bool hosting()   const { return hosting_.load(); }
    // Человекочитаемое состояние для журнала и строки состояния.
    std::string status() const;

private:
    explicit Net(const NetAddr& addr);
    void start();
    void stop();

    void hubLoop();          // приём и раздача, если сеть держим мы
    void clientLoop();       // наша собственная связь с сетью
    bool clientConnect(std::string& err);
    bool clientSend(uint8_t type, const std::vector<uint8_t>& payload);
    void handleFrame(uint8_t type, const uint8_t* p, size_t n);
    void reclaimAll();       // после переподключения занять пути заново

    struct Claim { uint8_t node, kind, path; uint32_t endpointId; };

    NetAddr addr_;
    std::atomic<bool> stopping_{false};
    std::atomic<bool> connected_{false};
    std::atomic<bool> hosting_{false};

    // --- сторона клиента
    Socket      sock_;
    std::mutex  sendMtx_;
    std::thread client_;
    uint32_t    connId_ = 0;
    std::atomic<uint32_t> nextEndpoint_{1};

    std::mutex  epMtx_;
    std::map<uint32_t, InboxPtr> endpoints_;
    std::vector<Claim> claims_;

    // Ответ на занятие пути приходит из потока чтения — ждём его здесь.
    std::mutex              claimMtx_;
    std::condition_variable claimCv_;
    uint32_t                claimWaiting_ = 0;
    bool                    claimDone_ = false;
    bool                    claimOk_ = false;
    std::string             claimErr_;

    // --- сторона держателя сети
    TcpListener lis_;
    std::thread hub_;

    mutable std::mutex statusMtx_;
    std::string        statusText_ = "не подключён";
    std::string        listenNote_;   // почему не стали держателем (для диагностики)
};

}  // namespace mbpv

// -------------------------------------------- Канал поверх виртуальной сети --
// Снаружи неотличим от MbPlusChannel — настоящей платы: те же caps, тот же
// unitHint, те же purge и reset. Сессия Modbus разницы не видит.
class MbPlusVirtualChannel : public IChannel {
public:
    ~MbPlusVirtualChannel() override { close(); }

    bool openPath(const MbPlusConfig& cfg, Role role, std::string& err);

    const ChannelCaps& caps() const override { return caps_; }
    int  read(uint8_t* buf, int cap, int timeoutMs) override;
    int  write(const uint8_t* buf, int len) override;
    bool alive() const override;
    uint8_t unitHint() const override { return unitId_; }
    void close() override;
    void purge() override;
    bool reset(std::string& err) override;
    const char* peer() const override { return peer_.c_str(); }
    const char* lastError() const override { return err_.c_str(); }
    bool errorIsFatal() const override { return false; }

private:
    std::shared_ptr<mbpv::Net> net_;
    mbpv::InboxPtr inbox_;
    uint32_t       endpointId_ = 0;
    mbpv::PeerId   replyTo_;

    MbPlusConfig cfg_{};
    Role         role_ = ROLE_SLAVE;
    std::string  peer_;
    std::string  err_;
    uint8_t      unitId_ = 1;
    uint8_t      node_ = 0, path_ = 0;
    bool         programPath_ = false;
    bool         claimed_ = false;

    ChannelCaps  caps_{false, false, true, true, uint32_t(kMaxPdu)};
};

}  // namespace mb
