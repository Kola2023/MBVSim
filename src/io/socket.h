// Тонкая обёртка над сокетами: Winsock2 в Windows, BSD-сокеты в Linux
// (нужно, чтобы движки можно было прогонять тестами вне Windows).
#pragma once

#include "../core/channel.h"
#include "../core/types.h"

#include <string>
#include <vector>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
using sock_t = SOCKET;
#  define MB_INVALID_SOCK INVALID_SOCKET
#else
#  include <arpa/inet.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <sys/select.h>
#  include <sys/socket.h>
#  include <unistd.h>
using sock_t = int;
#  define MB_INVALID_SOCK (-1)
#endif

namespace mb {

struct NetConfig {
    std::string host          = "0.0.0.0";  // для сервера — интерфейс, для клиента — адрес
    uint16_t    port          = 502;
    int         maxClients    = 32;         // только для сервера
    uint32_t    connectTimeoutMs = 3000;
    bool        keepAlive     = true;
    bool        noDelay       = true;       // отключить алгоритм Нейгла
    bool        reuseAddr     = true;
    uint32_t    idleCloseMs   = 0;          // 0 = не закрывать простаивающие соединения
};

// Инициализация Winsock (в Linux — пустышка). Потокобезопасна, идемпотентна.
bool netStartup(std::string& err);
void netCleanup();
std::string netErrorString(int code);
int         netLastError();

// ------------------------------------------------------------------ Socket --
class Socket {
public:
    Socket() = default;
    explicit Socket(sock_t s) : s_(s) {}
    ~Socket() { close(); }
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;
    Socket(Socket&& o) noexcept : s_(o.s_), peer_(std::move(o.peer_)) { o.s_ = MB_INVALID_SOCK; }
    Socket& operator=(Socket&& o) noexcept {
        if (this != &o) { close(); s_ = o.s_; peer_ = std::move(o.peer_); o.s_ = MB_INVALID_SOCK; }
        return *this;
    }

    bool valid() const { return s_ != MB_INVALID_SOCK; }
    sock_t handle() const { return s_; }
    void close();
    void attach(sock_t s, std::string peer) { close(); s_ = s; peer_ = std::move(peer); }
    const std::string& peer() const { return peer_; }
    void setPeer(std::string p) { peer_ = std::move(p); }

    // Ждать готовности к чтению. >0 — готов, 0 — таймаут, <0 — ошибка.
    int waitReadable(int timeoutMs) const;
    // >0 — принято, 0 — соединение закрыто, -1 — ошибка, -2 — таймаут.
    int recvSome(uint8_t* buf, int cap, int timeoutMs);
    // Отправить всё; возвращает len или -1.
    int sendAll(const uint8_t* buf, int len);

    void applyOptions(const NetConfig& cfg);

private:
    sock_t s_ = MB_INVALID_SOCK;
    std::string peer_;
};

// ---------------------------------------------------------------- Сервер ----
class TcpListener {
public:
    ~TcpListener() { close(); }
    bool listenOn(const NetConfig& cfg, std::string& err);
    void close();
    bool valid() const { return s_.valid(); }
    sock_t handle() const { return s_.handle(); }
    // Принять соединение, если оно есть. false — нет или ошибка.
    bool acceptNow(Socket& out);
    uint16_t boundPort() const { return port_; }

private:
    Socket s_;
    uint16_t port_ = 0;
};

// --------------------------------------------------------------- Клиент -----
// Подключиться с тайм-аутом.
bool tcpConnect(Socket& out, const NetConfig& cfg, std::string& err);

// Ожидание на наборе сокетов. Возвращает число готовых; ready заполняется
// флагами по индексам socks.
int selectRead(const std::vector<sock_t>& socks, std::vector<char>& ready, int timeoutMs);

// Разрешение имени в строку адреса (для журнала).
std::string peerName(sock_t s);

// ------------------------------------------------------------------- UDP ----
// Адрес IPv4 и порт — в порядке узла (ip 0xC0A80001 — это 192.168.0.1).
using UdpPeer = NetPeer;   // core/channel.h
std::string udpPeerText(const UdpPeer& p);
// Только точечная запись адреса: «192.168.0.255». Имена не разрешаются —
// широковещательный адрес именем не бывает, а ошибку лучше показать сразу.
bool parseIpv4(const std::string& s, uint32_t& ip);

// Датаграммный сокет: занимает порт на интерфейсе и принимает от кого угодно.
class UdpSocket {
public:
    ~UdpSocket() { close(); }
    bool bindOn(const std::string& host, uint16_t port, std::string& err);
    void close() { s_.close(); }
    bool valid() const { return s_.valid(); }
    uint16_t boundPort() const { return port_; }
    // >0 — принято, -2 — тайм-аут, -1 — ошибка.
    int recvFrom(uint8_t* buf, int cap, int timeoutMs, UdpPeer& from);
    // len или -1.
    int sendTo(const uint8_t* buf, int len, const UdpPeer& to);
    int lastError() const { return err_; }

private:
    Socket   s_;
    uint16_t port_ = 0;
    int      err_  = 0;
};

}  // namespace mb
