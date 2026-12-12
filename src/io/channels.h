// Каналы связи поверх конкретных сред: COM-порт и TCP-сокет, — и источники,
// которые эти каналы выдают. Здесь и только здесь программа знает, какому виду
// канала (LinkKind) какая среда соответствует: точка выбора одна — фабрика
// makeChannelSource.
#pragma once

#include "../core/channel.h"
#include "serialport.h"
#include "socket.h"

namespace mb {

struct LinkConfig;   // project.h

// --------------------------------------------------------------- COM-порт ---
// Канал владеет портом: порт закрывается вместе с каналом, поэтому «забытых»
// открытых портов после разрыва сессии не остаётся.
class SerialChannel : public IChannel {
public:
    bool openPort(const SerialConfig& cfg, std::string& err) { return port_.open(cfg, err); }

    const ChannelCaps& caps() const override { return caps_; }
    int  read(uint8_t* buf, int cap, int timeoutMs) override;
    bool idleAfterRead() const override { return idle_; }
    int  write(const uint8_t* buf, int len) override { return port_.write(buf, len); }
    bool alive() const override { return port_.isOpen(); }
    void close() override { port_.close(); }
    void purge() override { port_.purge(); }
    const char* peer() const override { return port_.config().port.c_str(); }
    const char* lastError() const override { return port_.lastError().c_str(); }
    bool errorIsFatal() const override { return false; }

    SerialPort& port() { return port_; }

private:
    SerialPort  port_;
    bool        idle_ = false;
    // Линия RS-485: паузу видно, абонентов много, передача полудуплексная.
    ChannelCaps caps_{true, true, true, true, uint32_t(kMaxAduAscii)};
};

// ------------------------------------------------------------- TCP-сокет ----
class TcpChannel : public IChannel {
public:
    const ChannelCaps& caps() const override { return caps_; }
    int  read(uint8_t* buf, int cap, int timeoutMs) override;
    int  write(const uint8_t* buf, int len) override;
    bool alive() const override { return sock_.valid(); }
    void close() override { sock_.close(); }
    const char* peer() const override { return peer_.empty() ? sock_.peer().c_str()
                                                             : peer_.c_str(); }
    const char* lastError() const override { return err_.c_str(); }

    Socket& socket() { return sock_; }
    // Запоминаем, с кем говорили: после закрытия сокета имя уже не спросишь, а
    // в журнале «связь с кем потеряна» — это главное слово в строке.
    void rememberPeer() { peer_ = sock_.peer(); }

private:
    // Разрыв — не просто ошибка чтения: пока сокет считается живым, сессия
    // будет бесконечно спрашивать в закрытое соединение и молчать об этом.
    // Поэтому канал закрывается сам и объясняет причину.
    void die(const char* why);

    Socket      sock_;
    std::string peer_;
    std::string err_;
    // Сокет паузы на линии не показывает и абонент на нём ровно один.
    ChannelCaps caps_{true, false, false, false, uint32_t(kMaxAduTcp)};
};

// ------------------------------------------------------------ UDP-сокет -----
// Одна датаграмма — одно сообщение. read() отдаёт очередную датаграмму от кого
// угодно и запоминает отправителя, write() отвечает ему же; протоколу, которому
// адреса важны, канал отдаёт их через IDatagramChannel.
class UdpChannel : public IChannel, public IDatagramChannel {
public:
    bool bindOn(const std::string& host, uint16_t port, std::string& err) {
        return sock_.bindOn(host, port, err);
    }

    const ChannelCaps& caps() const override { return caps_; }
    int  read(uint8_t* buf, int cap, int timeoutMs) override {
        return recvFrom(buf, cap, timeoutMs, last_);
    }
    int  write(const uint8_t* buf, int len) override { return sendTo(buf, len, last_); }
    bool alive() const override { return sock_.valid(); }
    void close() override { sock_.close(); }
    const char* peer() const override { return name_.c_str(); }
    const char* lastError() const override { return err_.c_str(); }

    int recvFrom(uint8_t* buf, int cap, int timeoutMs, NetPeer& from) override;
    int sendTo(const uint8_t* buf, int len, const NetPeer& to) override;
    uint16_t localPort() const override { return sock_.boundPort(); }

    void setName(std::string n) { name_ = std::move(n); }

private:
    UdpSocket   sock_;
    NetPeer     last_;
    std::string name_;
    std::string err_;
    // Датаграммы с готовыми границами, абонентов сколько угодно.
    ChannelCaps caps_{false, false, true, false, 1500};
};

// Фабрика makeChannelSource объявлена в core/channel.h, а сделана в
// channels.cpp: ядро пользуется средами, ничего о них не зная.

}  // namespace mb
