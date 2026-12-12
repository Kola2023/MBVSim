#include "channels.h"

#include "../core/project.h"
#include "mbplus.h"
#include "mbplus_virtual.h"

#include <cstdio>
#include <vector>

namespace mb {

// ================================================================== Каналы ===
int SerialChannel::read(uint8_t* buf, int cap, int timeoutMs) {
    idle_ = false;
    return port_.read(buf, cap, uint32_t(timeoutMs < 0 ? 0 : timeoutMs), &idle_);
}

void TcpChannel::die(const char* why) {
    if (peer_.empty()) peer_ = sock_.peer();
    err_ = why;
    sock_.close();          // alive() станет false — сессия закончится, канал переоткроется
}

int TcpChannel::read(uint8_t* buf, int cap, int timeoutMs) {
    const int n = sock_.recvSome(buf, cap, timeoutMs);
    if (n == -2) return CH_TIMEOUT;               // данных не было, это не беда
    if (n == 0) { die("соединение закрыто другой стороной"); return CH_ERROR; }
    if (n < 0)  { die("обрыв соединения"); return CH_ERROR; }
    return n;
}

int TcpChannel::write(const uint8_t* buf, int len) {
    const int n = sock_.sendAll(buf, len);
    if (n < 0) die("не удалось передать: соединение разорвано");
    return n;
}

int UdpChannel::recvFrom(uint8_t* buf, int cap, int timeoutMs, NetPeer& from) {
    const int n = sock_.recvFrom(buf, cap, timeoutMs, from);
    if (n == -2) return CH_TIMEOUT;
    if (n < 0) {
        err_ = "приём UDP: " + netErrorString(sock_.lastError());
        sock_.close();
        return CH_ERROR;
    }
    return n;
}

int UdpChannel::sendTo(const uint8_t* buf, int len, const NetPeer& to) {
    const int n = sock_.sendTo(buf, len, to);
    // Посылка, не ушедшая одному адресату (нет маршрута, запрещена
    // широковещательная передача), — не повод закрывать порт для остальных.
    if (n < 0) err_ = "передача UDP на " + udpPeerText(to) + ": " + netErrorString(sock_.lastError());
    return n;
}

// ================================================================ Источники ==
namespace {

// -------------------------------------------------------------------- UDP ---
// Порт занимается один раз и держится, пока канал запущен, — как COM-порт.
class UdpSource : public IChannelSource {
public:
    explicit UdpSource(const LinkConfig& cfg) : cfg_(cfg) {}

    bool probe(std::string& err) override {
        UdpSocket s;
        if (!s.bindOn(cfg_.net.host, cfg_.net.port, err)) return false;
        s.close();
        return true;
    }
    bool open(std::string&) override { return true; }
    void close() override {}

    SourcePolicy policy() const override {
        SourcePolicy p;
        p.retryDelayMs   = cfg_.reconnectMs ? cfg_.reconnectMs : 3000;
        p.afterSessionMs = 500;
        p.failureIsError = true;
        return p;
    }

    SourceWait next(int, ChannelSlot& out, std::string& err) override {
        auto ch = std::make_shared<UdpChannel>();
        if (!ch->bindOn(cfg_.net.host, cfg_.net.port, err)) return SRC_RETRY;
        char b[160];
        std::snprintf(b, sizeof(b), "UDP %s:%u", cfg_.net.host.empty() ? "0.0.0.0"
                                                                        : cfg_.net.host.c_str(),
                      unsigned(ch->localPort()));
        ch->setName(b);
        out.ch = ch;
        out.openNote = std::string(b) + " занят";
        out.closeNote = std::string(b) + " освобождён";
        return SRC_CHANNEL;
    }

private:
    const LinkConfig& cfg_;
};

// ---------------------------------------------------------------- COM-порт --
// Канал появляется, как только порт удалось открыть; если не удалось — попытка
// повторяется через паузу, потому что порт бывает временно занят.
class SerialSource : public IChannelSource {
public:
    explicit SerialSource(const LinkConfig& cfg) : cfg_(cfg) {}

    bool probe(std::string& err) override {
        SerialPort p;
        if (!p.open(cfg_.serial, err)) return false;
        p.close();
        return true;
    }
    bool open(std::string&) override { return true; }
    void close() override {}

    SourcePolicy policy() const override {
        SourcePolicy p;
        p.retryDelayMs   = cfg_.reconnectMs ? cfg_.reconnectMs : 2000;
        p.afterSessionMs = 500;
        return p;
    }

    SourceWait next(int, ChannelSlot& out, std::string& err) override {
        auto ch = std::make_shared<SerialChannel>();
        if (!ch->openPort(cfg_.serial, err)) return SRC_RETRY;
        char b[192];
        std::snprintf(b, sizeof(b), "%s открыт: %u бод, %s, %s",
                      cfg_.serial.port.c_str(), unsigned(cfg_.serial.baud),
                      parityName(cfg_.serial.parity), modeName(cfg_.mode));
        out.ch       = ch;
        out.openNote = b;
        return SRC_CHANNEL;
    }

private:
    const LinkConfig& cfg_;
};

// -------------------------------------------------------------- TCP-клиент --
class TcpClientSource : public IChannelSource {
public:
    explicit TcpClientSource(const LinkConfig& cfg) : cfg_(cfg) {}

    bool open(std::string&) override { return true; }
    void close() override {}

    SourcePolicy policy() const override {
        SourcePolicy p;
        p.retryDelayMs   = cfg_.reconnectMs ? cfg_.reconnectMs : 3000;
        p.afterSessionMs = p.retryDelayMs;
        p.failureIsError = true;
        char b[160];
        std::snprintf(b, sizeof(b), "Подключение к %s:%u…",
                      cfg_.net.host.c_str(), unsigned(cfg_.net.port));
        p.pendingNote       = b;
        p.afterSessionNote  = "Соединение закрыто, повтор…";
        return p;
    }

    SourceWait next(int, ChannelSlot& out, std::string& err) override {
        auto ch = std::make_shared<TcpChannel>();
        if (!tcpConnect(ch->socket(), cfg_.net, err)) return SRC_RETRY;
        ch->rememberPeer();
        char b[160];
        std::snprintf(b, sizeof(b), "Соединён с %s (%s)",
                      ch->socket().peer().c_str(), modeName(cfg_.mode));
        out.ch       = ch;
        out.openNote = b;
        return SRC_CHANNEL;
    }

private:
    const LinkConfig& cfg_;
};

// -------------------------------------------------------------- TCP-сервер --
// Единственный источник, выдающий несколько каналов сразу: каждое входящее
// соединение — самостоятельная линия со своей сессией.
class TcpServerSource : public IChannelSource {
public:
    explicit TcpServerSource(const LinkConfig& cfg) : cfg_(cfg) {}

    bool probe(std::string& err) override {
        TcpListener l;
        if (!l.listenOn(cfg_.net, err)) return false;
        l.close();
        return true;
    }

    bool open(std::string& err) override {
        if (!lis_.listenOn(cfg_.net, err)) return false;
        char b[160];
        std::snprintf(b, sizeof(b), "Слушает %s:%u (%s)", cfg_.net.host.c_str(),
                      unsigned(lis_.boundPort()), modeName(cfg_.mode));
        note_ = b;
        return true;
    }
    void close() override { lis_.close(); }

    bool        multi()    const override { return true; }
    std::string describe() const override { return note_; }

    SourceWait next(int timeoutMs, ChannelSlot& out, std::string&) override {
        std::vector<sock_t> ws{lis_.handle()};
        std::vector<char>   ready;
        selectRead(ws, ready, timeoutMs);
        if (ready.empty() || !ready[0]) return SRC_IDLE;

        auto ch = std::make_shared<TcpChannel>();
        if (!lis_.acceptNow(ch->socket())) return SRC_IDLE;
        ch->socket().applyOptions(cfg_.net);
        ch->rememberPeer();

        char b[160];
        std::snprintf(b, sizeof(b), "Подключился %s", ch->socket().peer().c_str());
        out.openNote = b;
        std::snprintf(b, sizeof(b), "Отключился %s", ch->socket().peer().c_str());
        out.closeNote = b;
        out.ch        = ch;
        return SRC_CHANNEL;
    }

private:
    const LinkConfig& cfg_;
    TcpListener       lis_;
    std::string       note_;
};

// ------------------------------------------------------------- Modbus Plus --
// Путь Modbus Plus — такой же источник, как COM-порт: занимается один раз и
// живёт, пока канал запущен. Отличие только в том, откуда берётся линия.
class MbPlusSource : public IChannelSource {
public:
    explicit MbPlusSource(const LinkConfig& cfg) : cfg_(cfg) {}

    // Без драйвера канал не запускается — и говорит об этом сразу, а не в
    // журнале через три секунды. Виртуальной сети драйвер не нужен вовсе.
    bool probe(std::string& err) override {
        if (mbPlusIsVirtual(cfg_.mbplus)) return true;
        if (!mbPlusAvailable()) { err = mbPlusUnavailableReason(); return false; }
        return true;
    }
    bool open(std::string&) override { return true; }
    void close() override {}

    SourcePolicy policy() const override {
        SourcePolicy p;
        p.retryDelayMs   = cfg_.reconnectMs ? cfg_.reconnectMs : 3000;
        p.afterSessionMs = p.retryDelayMs;
        p.failureIsError = true;
        p.pendingNote    = "Занимаем путь " + mbPlusPathName(cfg_.mbplus, cfg_.role) + "…";
        p.afterSessionNote = "Путь закрыт, повтор…";
        return p;
    }

    SourceWait next(int, ChannelSlot& out, std::string& err) override {
        // Виртуальная сеть и настоящая плата — две реализации одной среды.
        // Сессия Modbus разницы не видит: у обеих caps.stream == false.
        ChannelPtr ch;
        const char* where = nullptr;
        if (mbPlusIsVirtual(cfg_.mbplus)) {
            auto v = std::make_shared<MbPlusVirtualChannel>();
            if (!v->openPath(cfg_.mbplus, cfg_.role, err)) return SRC_RETRY;
            ch = v;
            where = "виртуальная сеть";
        } else {
            auto r = std::make_shared<MbPlusChannel>();
            if (!r->openPath(cfg_.mbplus, cfg_.role, err)) {
                // Причину отказа NETLIB не сообщает; её знает журнал Windows,
                // куда драйвер пишет своё состояние при загрузке.
                std::string ev;
                if (mbPlusDriverEvent(ev)) err += "; журнал драйвера: " + ev;
                return SRC_RETRY;
            }
            ch = r;
            where = nullptr;
        }

        out.ch = ch;
        if (where) {
            out.openNote = std::string("Путь ") + ch->peer() + " занят (" + where + ")";
        } else {
            out.openNote = std::string("Путь ") + ch->peer() + " занят (адаптер " +
                           std::to_string(cfg_.mbplus.adapter) + ")";
        }
        out.closeNote = std::string("Путь ") + ch->peer() + " освобождён";
        return SRC_CHANNEL;
    }

private:
    const LinkConfig& cfg_;
};

}  // namespace

ChannelSourcePtr makeChannelSource(const LinkConfig& cfg) {
    switch (cfg.kind) {
        case LINK_SERIAL:     return ChannelSourcePtr(new SerialSource(cfg));
        case LINK_TCP_SERVER: return ChannelSourcePtr(new TcpServerSource(cfg));
        case LINK_TCP_CLIENT: return ChannelSourcePtr(new TcpClientSource(cfg));
        case LINK_MBPLUS:     return ChannelSourcePtr(new MbPlusSource(cfg));
        case LINK_UDP:        return ChannelSourcePtr(new UdpSource(cfg));
        default:              return nullptr;
    }
}

}  // namespace mb
