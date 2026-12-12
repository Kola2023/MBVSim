#include "socket.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>

#ifndef _WIN32
#  include <cerrno>
#  include <fcntl.h>
#  include <netdb.h>
#endif

namespace mb {

// ------------------------------------------------------------ инициализация -
#ifdef _WIN32
static std::once_flag g_wsaOnce;
static bool           g_wsaOk = false;
static std::string    g_wsaErr;
#endif

bool netStartup(std::string& err) {
#ifdef _WIN32
    std::call_once(g_wsaOnce, [] {
        WSADATA d;
        const int rc = WSAStartup(MAKEWORD(2, 2), &d);
        g_wsaOk = (rc == 0);
        if (!g_wsaOk) g_wsaErr = "WSAStartup: " + netErrorString(rc);
    });
    if (!g_wsaOk) err = g_wsaErr;
    return g_wsaOk;
#else
    (void)err;
    return true;
#endif
}

void netCleanup() {
#ifdef _WIN32
    if (g_wsaOk) WSACleanup();
    g_wsaOk = false;
#endif
}

int netLastError() {
#ifdef _WIN32
    return WSAGetLastError();
#else
    return errno;
#endif
}

std::string netErrorString(int code) {
#ifdef _WIN32
    switch (code) {
        case WSAECONNREFUSED: return "соединение отклонено (порт закрыт)";
        case WSAETIMEDOUT:    return "тайм-аут соединения";
        case WSAEHOSTUNREACH: return "узел недоступен";
        case WSAENETUNREACH:  return "сеть недоступна";
        case WSAEADDRINUSE:   return "адрес уже используется (порт занят)";
        case WSAEADDRNOTAVAIL:return "адрес недоступен на этом узле";
        case WSAECONNRESET:   return "соединение сброшено узлом";
        case WSAECONNABORTED: return "соединение прервано";
        case WSAEACCES:       return "доступ запрещён";
        default: break;
    }
    char* msg = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, DWORD(code), MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPSTR)&msg, 0, nullptr);
    std::string s;
    if (n && msg) {
        s.assign(msg, n);
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    } else {
        char b[48];
        std::snprintf(b, sizeof(b), "ошибка сокета %d", code);
        s = b;
    }
    if (msg) LocalFree(msg);
    return s;
#else
    return std::strerror(code);
#endif
}

static void closeSock(sock_t s) {
#ifdef _WIN32
    closesocket(s);
#else
    ::close(s);
#endif
}

static bool setNonBlocking(sock_t s, bool on) {
#ifdef _WIN32
    u_long v = on ? 1 : 0;
    return ioctlsocket(s, FIONBIO, &v) == 0;
#else
    int f = fcntl(s, F_GETFL, 0);
    if (f < 0) return false;
    f = on ? (f | O_NONBLOCK) : (f & ~O_NONBLOCK);
    return fcntl(s, F_SETFL, f) == 0;
#endif
}

std::string peerName(sock_t s) {
    sockaddr_in a{};
#ifdef _WIN32
    int len = sizeof(a);
#else
    socklen_t len = sizeof(a);
#endif
    if (getpeername(s, (sockaddr*)&a, &len) != 0) return "?";
    char ip[64] = {0};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    char b[96];
    std::snprintf(b, sizeof(b), "%s:%u", ip, unsigned(ntohs(a.sin_port)));
    return b;
}

// --------------------------------------------------------------------- UDP --
std::string udpPeerText(const UdpPeer& p) {
    char b[48];
    std::snprintf(b, sizeof(b), "%u.%u.%u.%u:%u", unsigned(p.ip >> 24), unsigned((p.ip >> 16) & 0xFF),
                  unsigned((p.ip >> 8) & 0xFF), unsigned(p.ip & 0xFF), unsigned(p.port));
    return b;
}

bool parseIpv4(const std::string& s, uint32_t& ip) {
    unsigned a[4];
    char tail = 0;
    if (std::sscanf(s.c_str(), "%u.%u.%u.%u%c", &a[0], &a[1], &a[2], &a[3], &tail) != 4) return false;
    for (unsigned x : a)
        if (x > 255) return false;
    ip = (a[0] << 24) | (a[1] << 16) | (a[2] << 8) | a[3];
    return true;
}

bool UdpSocket::bindOn(const std::string& host, uint16_t port, std::string& err) {
    close();
    if (!netStartup(err)) return false;
    sock_t s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == MB_INVALID_SOCK) {
        err = "socket: " + netErrorString(netLastError());
        return false;
    }
    s_.attach(s, "");
    int one = 1;
    // Широковещательная передача нужна BACnet: Who-Is и I-Am идут всем.
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&one, sizeof(one));
#ifdef _WIN32
    // Без этого Windows после ICMP «порт недоступен» в ответ на нашу же
    // посылку возвращает из recvfrom ошибку WSAECONNRESET, будто сокет умер.
#  ifndef SIO_UDP_CONNRESET
#    define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#  endif
    BOOL off = FALSE;
    DWORD ret = 0;
    WSAIoctl(s, SIO_UDP_CONNRESET, &off, sizeof(off), nullptr, 0, &ret, nullptr, nullptr);
#endif
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    uint32_t ip = 0;
    if (host.empty() || host == "0.0.0.0") {
        a.sin_addr.s_addr = htonl(INADDR_ANY);
    } else if (parseIpv4(host, ip)) {
        a.sin_addr.s_addr = htonl(ip);
    } else {
        err = "адрес интерфейса «" + host + "» — нужен вида 192.168.0.10 или 0.0.0.0";
        close();
        return false;
    }
    if (::bind(s, (sockaddr*)&a, sizeof(a)) != 0) {
        char b[64];
        std::snprintf(b, sizeof(b), "UDP-порт %u: ", unsigned(port));
        err = b + netErrorString(netLastError());
        close();
        return false;
    }
    sockaddr_in got{};
#ifdef _WIN32
    int len = sizeof(got);
#else
    socklen_t len = sizeof(got);
#endif
    port_ = port;
    if (getsockname(s, (sockaddr*)&got, &len) == 0) port_ = ntohs(got.sin_port);
    return true;
}

int UdpSocket::recvFrom(uint8_t* buf, int cap, int timeoutMs, UdpPeer& from) {
    if (!s_.valid()) return -1;
    if (timeoutMs >= 0) {
        const int w = s_.waitReadable(timeoutMs);
        if (w == 0) return -2;
        if (w < 0) { err_ = netLastError(); return -1; }
    }
    sockaddr_in a{};
#ifdef _WIN32
    int len = sizeof(a);
#else
    socklen_t len = sizeof(a);
#endif
    const int n = ::recvfrom(s_.handle(), (char*)buf, cap, 0, (sockaddr*)&a, &len);
    if (n < 0) {
        const int e = netLastError();
#ifdef _WIN32
        // Слишком длинная датаграмма или отголосок ICMP — не смерть сокета.
        if (e == WSAEWOULDBLOCK || e == WSAEMSGSIZE || e == WSAECONNRESET) return -2;
#else
        if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR || e == ECONNREFUSED) return -2;
#endif
        err_ = e;
        return -1;
    }
    from.ip = ntohl(a.sin_addr.s_addr);
    from.port = ntohs(a.sin_port);
    return n;
}

int UdpSocket::sendTo(const uint8_t* buf, int len, const UdpPeer& to) {
    if (!s_.valid()) return -1;
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(to.port);
    a.sin_addr.s_addr = htonl(to.ip);
    const int n = ::sendto(s_.handle(), (const char*)buf, len, 0, (sockaddr*)&a, sizeof(a));
    if (n < 0) { err_ = netLastError(); return -1; }
    return n;
}

// ------------------------------------------------------------------ Socket --
void Socket::close() {
    if (s_ != MB_INVALID_SOCK) { closeSock(s_); s_ = MB_INVALID_SOCK; }
}

void Socket::applyOptions(const NetConfig& cfg) {
    if (!valid()) return;
    int one = 1;
    if (cfg.noDelay)
        setsockopt(s_, IPPROTO_TCP, TCP_NODELAY, (const char*)&one, sizeof(one));
    if (cfg.keepAlive)
        setsockopt(s_, SOL_SOCKET, SO_KEEPALIVE, (const char*)&one, sizeof(one));
}

int Socket::waitReadable(int timeoutMs) const {
    if (!valid()) return -1;
    fd_set rf;
    FD_ZERO(&rf);
    FD_SET(s_, &rf);
    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
#ifdef _WIN32
    return select(0, &rf, nullptr, nullptr, timeoutMs < 0 ? nullptr : &tv);
#else
    return select(int(s_) + 1, &rf, nullptr, nullptr, timeoutMs < 0 ? nullptr : &tv);
#endif
}

int Socket::recvSome(uint8_t* buf, int cap, int timeoutMs) {
    if (!valid()) return -1;
    if (timeoutMs >= 0) {
        const int w = waitReadable(timeoutMs);
        if (w == 0) return -2;
        if (w < 0) return -1;
    }
    const int n = ::recv(s_, (char*)buf, cap, 0);
    if (n == 0) return 0;
    if (n < 0) {
        const int e = netLastError();
#ifdef _WIN32
        if (e == WSAEWOULDBLOCK) return -2;
#else
        if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR) return -2;
#endif
        return -1;
    }
    return n;
}

int Socket::sendAll(const uint8_t* buf, int len) {
    if (!valid()) return -1;
#ifdef MSG_NOSIGNAL
    const int sendFlags = MSG_NOSIGNAL;   // не получать SIGPIPE на закрытом сокете
#else
    const int sendFlags = 0;
#endif
    int off = 0;
    while (off < len) {
        const int n = ::send(s_, (const char*)buf + off, len - off, sendFlags);
        if (n <= 0) {
            const int e = netLastError();
#ifdef _WIN32
            if (e == WSAEWOULDBLOCK) continue;
#else
            if (e == EAGAIN || e == EWOULDBLOCK || e == EINTR) continue;
#endif
            return -1;
        }
        off += n;
    }
    return len;
}

// ---------------------------------------------------------------- Listener --
bool TcpListener::listenOn(const NetConfig& cfg, std::string& err) {
    close();
    if (!netStartup(err)) return false;

    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == MB_INVALID_SOCK) {
        err = "socket(): " + netErrorString(netLastError());
        return false;
    }
    {
        int one = 1;
#ifdef _WIN32
        // На Windows SO_REUSEADDR позволяет сесть на порт поверх ЖИВОГО
        // слушателя — чужого или своего, — и запросы делятся непредсказуемо.
        // Поэтому без явного разрешения — SO_EXCLUSIVEADDRUSE: занято, значит
        // занято.
        if (cfg.reuseAddr) setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
        else               setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char*)&one, sizeof(one));
#else
        // На Linux SO_REUSEADDR живого слушателя не перехватывает — он лишь
        // снимает конфликт с «хвостами» прошлого слушателя (TIME_WAIT), и
        // без него порт после перезапуска занят ещё минуту. Причём системе
        // нужно, чтобы флаг стоял и у тех прошлых сокетов, — так что ставим
        // всегда.
        (void)cfg.reuseAddr;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&one, sizeof(one));
#endif
    }
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(cfg.port);
    if (cfg.host.empty() || cfg.host == "0.0.0.0" || cfg.host == "*")
        a.sin_addr.s_addr = INADDR_ANY;
    else if (inet_pton(AF_INET, cfg.host.c_str(), &a.sin_addr) != 1) {
        err = "Неверный IP-адрес интерфейса: " + cfg.host;
        closeSock(s);
        return false;
    }
    if (bind(s, (sockaddr*)&a, sizeof(a)) != 0) {
        char b[32];
        std::snprintf(b, sizeof(b), "%u", unsigned(cfg.port));
        err = std::string("Порт ") + b + ": " + netErrorString(netLastError());
        closeSock(s);
        return false;
    }
    if (listen(s, 16) != 0) {
        err = "listen(): " + netErrorString(netLastError());
        closeSock(s);
        return false;
    }
    setNonBlocking(s, true);
    s_.attach(s, "listener");
    port_ = cfg.port;
    if (cfg.port == 0) {
#ifdef _WIN32
        int len = sizeof(a);
#else
        socklen_t len = sizeof(a);
#endif
        if (getsockname(s, (sockaddr*)&a, &len) == 0) port_ = ntohs(a.sin_port);
    }
    return true;
}

void TcpListener::close() { s_.close(); }

bool TcpListener::acceptNow(Socket& out) {
    if (!s_.valid()) return false;
    sockaddr_in a{};
#ifdef _WIN32
    int len = sizeof(a);
#else
    socklen_t len = sizeof(a);
#endif
    sock_t c = accept(s_.handle(), (sockaddr*)&a, &len);
    if (c == MB_INVALID_SOCK) return false;
    setNonBlocking(c, true);
    char ip[64] = {0};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    char nb[96];
    std::snprintf(nb, sizeof(nb), "%s:%u", ip, unsigned(ntohs(a.sin_port)));
    out.attach(c, nb);
    return true;
}

// ----------------------------------------------------------------- Клиент ---
bool tcpConnect(Socket& out, const NetConfig& cfg, std::string& err) {
    if (!netStartup(err)) return false;

    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(cfg.port);
    if (inet_pton(AF_INET, cfg.host.c_str(), &a.sin_addr) != 1) {
        // Не числовой адрес — пробуем разрешить имя.
        addrinfo hints{}, *res = nullptr;
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        char portStr[16];
        std::snprintf(portStr, sizeof(portStr), "%u", unsigned(cfg.port));
        if (getaddrinfo(cfg.host.c_str(), portStr, &hints, &res) != 0 || !res) {
            err = "Не удалось разрешить адрес: " + cfg.host;
            if (res) freeaddrinfo(res);
            return false;
        }
        std::memcpy(&a, res->ai_addr, sizeof(a));
        freeaddrinfo(res);
    }

    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == MB_INVALID_SOCK) {
        err = "socket(): " + netErrorString(netLastError());
        return false;
    }
    setNonBlocking(s, true);
    int rc = connect(s, (sockaddr*)&a, sizeof(a));
    if (rc != 0) {
        const int e = netLastError();
#ifdef _WIN32
        const bool pending = (e == WSAEWOULDBLOCK || e == WSAEINPROGRESS);
#else
        const bool pending = (e == EINPROGRESS || e == EWOULDBLOCK);
#endif
        if (!pending) {
            err = cfg.host + ": " + netErrorString(e);
            closeSock(s);
            return false;
        }
        fd_set wf, ef;
        FD_ZERO(&wf); FD_SET(s, &wf);
        FD_ZERO(&ef); FD_SET(s, &ef);
        timeval tv{};
        tv.tv_sec = long(cfg.connectTimeoutMs / 1000);
        tv.tv_usec = long((cfg.connectTimeoutMs % 1000) * 1000);
#ifdef _WIN32
        const int n = select(0, nullptr, &wf, &ef, &tv);
#else
        const int n = select(int(s) + 1, nullptr, &wf, &ef, &tv);
#endif
        if (n <= 0) {
            err = cfg.host + ": тайм-аут подключения";
            closeSock(s);
            return false;
        }
        int soErr = 0;
#ifdef _WIN32
        int slen = sizeof(soErr);
#else
        socklen_t slen = sizeof(soErr);
#endif
        getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&soErr, &slen);
        if (soErr != 0) {
            err = cfg.host + ": " + netErrorString(soErr);
            closeSock(s);
            return false;
        }
    }
    char ip[64] = {0};
    inet_ntop(AF_INET, &a.sin_addr, ip, sizeof(ip));
    char nb[96];
    std::snprintf(nb, sizeof(nb), "%s:%u", ip, unsigned(cfg.port));
    out.attach(s, nb);
    out.applyOptions(cfg);
    return true;
}

int selectRead(const std::vector<sock_t>& socks, std::vector<char>& ready, int timeoutMs) {
    ready.assign(socks.size(), 0);
    if (socks.empty()) return 0;
    fd_set rf;
    FD_ZERO(&rf);
    sock_t maxFd = 0;
    int added = 0;
    for (sock_t s : socks) {
        if (s == MB_INVALID_SOCK) continue;
#ifndef _WIN32
        if (int(s) >= FD_SETSIZE) continue;
#endif
        FD_SET(s, &rf);
        if (s > maxFd) maxFd = s;
        ++added;
    }
    if (!added) return 0;
    timeval tv{};
    tv.tv_sec = timeoutMs / 1000;
    tv.tv_usec = (timeoutMs % 1000) * 1000;
#ifdef _WIN32
    const int n = select(0, &rf, nullptr, nullptr, timeoutMs < 0 ? nullptr : &tv);
#else
    const int n = select(int(maxFd) + 1, &rf, nullptr, nullptr, timeoutMs < 0 ? nullptr : &tv);
#endif
    if (n <= 0) return n;
    for (size_t i = 0; i < socks.size(); ++i)
        if (socks[i] != MB_INVALID_SOCK && FD_ISSET(socks[i], &rf)) ready[i] = 1;
    return n;
}

}  // namespace mb
