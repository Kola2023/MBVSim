#include "mbplus_virtual.h"

#include <chrono>
#include <thread>
#include <cstdio>
#include <cstring>

namespace mb {
namespace mbpv {

// ======================================================= формат сообщений ===
// Свой маленький протокол поверх TCP. Заголовок фиксированный, порядок байт —
// младший вперёд: сеть соединяет одинаковые программы, и договариваться тут
// не с кем, зато читать дамп удобнее.
//
//   'M','B','P','S' | версия(1) | тип(1) | длина(2) | тело
namespace {

constexpr uint8_t kMagic[4] = {'M', 'B', 'P', 'S'};
constexpr uint8_t kVersion  = 1;
constexpr size_t  kHeader   = 8;
constexpr size_t  kMaxBody  = 1024;

enum : uint8_t {
    T_HELLO_REQ = 1,   // —
    T_HELLO_ACK = 2,   // u32 connId
    T_CLAIM_REQ = 3,   // u32 endpoint, u8 node, u8 kind, u8 path
    T_CLAIM_ACK = 4,   // u32 endpoint, u8 ok, u8 len, текст причины
    T_RELEASE   = 5,   // u8 node, u8 kind, u8 path
    T_SEND      = 6,   // u8 node,u8 kind,u8 path, u32 from, u16 len, данные
    T_DELIVER   = 7,   // u32 srcConn,u32 srcEp,u32 dstEp, u16 len, данные
    T_REPLY     = 8,   // u32 dstConn,u32 dstEp,u32 srcEp, u16 len, данные
    T_NOROUTE   = 9,   // u32 endpoint — никто не отозвался
};

void putU16(std::vector<uint8_t>& v, uint16_t x) {
    v.push_back(uint8_t(x)); v.push_back(uint8_t(x >> 8));
}
void putU32(std::vector<uint8_t>& v, uint32_t x) {
    for (int i = 0; i < 4; ++i) v.push_back(uint8_t(x >> (8 * i)));
}
uint16_t getU16(const uint8_t* p) { return uint16_t(p[0] | (p[1] << 8)); }
uint32_t getU32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}

std::vector<uint8_t> frame(uint8_t type, const std::vector<uint8_t>& body) {
    std::vector<uint8_t> f;
    f.reserve(kHeader + body.size());
    f.insert(f.end(), kMagic, kMagic + 4);
    f.push_back(kVersion);
    f.push_back(type);
    putU16(f, uint16_t(body.size()));
    f.insert(f.end(), body.begin(), body.end());
    return f;
}

// Достать из накопленного очередное сообщение. false — данных пока мало.
bool nextFrame(std::vector<uint8_t>& buf, uint8_t& type, std::vector<uint8_t>& body,
               bool& broken) {
    broken = false;
    for (;;) {
        if (buf.size() < kHeader) return false;
        if (std::memcmp(buf.data(), kMagic, 4) != 0 || buf[4] != kVersion) {
            broken = true;      // чужие байты в потоке — связь дальше бессмысленна
            return false;
        }
        const uint16_t len = getU16(buf.data() + 6);
        if (len > kMaxBody) { broken = true; return false; }
        if (buf.size() < kHeader + len) return false;
        type = buf[5];
        body.assign(buf.begin() + kHeader, buf.begin() + kHeader + len);
        buf.erase(buf.begin(), buf.begin() + kHeader + len);
        return true;
    }
}

bool sendFrame(Socket& s, std::mutex& m, uint8_t type, const std::vector<uint8_t>& body) {
    const std::vector<uint8_t> f = frame(type, body);
    std::lock_guard g(m);
    if (!s.valid()) return false;
    return s.sendAll(f.data(), int(f.size())) >= 0;
}

}  // namespace

// ================================================================== Inbox ===
void Inbox::deliver(const uint8_t* data, int len, PeerId from) {
    if (len < 0) len = 0;
    std::lock_guard g(mtx_);
    if (!open_) return;
    Msg m;
    m.data.assign(data, data + len);
    m.from = from;
    inbox_.push_back(std::move(m));
    cv_.notify_one();
}

int Inbox::take(uint8_t* buf, int cap, int timeoutMs) {
    std::unique_lock lk(mtx_);
    if (!open_) return -1;
    if (inbox_.empty()) {
        if (timeoutMs < 0) timeoutMs = 0;
        cv_.wait_for(lk, std::chrono::milliseconds(timeoutMs),
                     [this] { return !inbox_.empty() || !open_; });
    }
    if (!open_) return -1;
    if (inbox_.empty()) return 0;

    Msg m = std::move(inbox_.front());
    inbox_.pop_front();
    lastFrom_ = m.from;

    int n = int(m.data.size());
    if (n > cap) n = cap;
    if (n > 0) std::memcpy(buf, m.data.data(), size_t(n));
    return n;
}

PeerId Inbox::lastFrom() {
    std::lock_guard g(mtx_);
    return lastFrom_;
}

void Inbox::drain() {
    std::lock_guard g(mtx_);
    inbox_.clear();
}

void Inbox::close() {
    std::lock_guard g(mtx_);
    open_ = false;
    inbox_.clear();
    cv_.notify_all();
}

bool Inbox::alive() const {
    std::lock_guard g(mtx_);
    return open_;
}

// ================================================================ Net ===
namespace {

// Держатель сети: раздаёт сообщения между подключившимися. Живёт в том же
// процессе, что и один из участников, но для всех выглядит одинаково.
struct Conn {
    std::shared_ptr<Socket> sock;
    std::mutex              sendMtx;
    uint32_t                id = 0;
    std::vector<uint8_t>    buf;
};

std::mutex g_netsMtx;
std::map<NetAddr, std::weak_ptr<Net>> g_nets;

}  // namespace

std::shared_ptr<Net> Net::get(const NetAddr& addr) {
    std::lock_guard g(g_netsMtx);
    auto it = g_nets.find(addr);
    if (it != g_nets.end()) {
        if (auto s = it->second.lock()) return s;
        g_nets.erase(it);
    }
    std::shared_ptr<Net> s(new Net(addr));
    s->start();
    g_nets[addr] = s;
    return s;
}

Net::Net(const NetAddr& addr) : addr_(addr) {}

Net::~Net() { stop(); }

std::string Net::status() const {
    std::lock_guard g(statusMtx_);
    return statusText_;
}

void Net::start() {
    // Пробуем стать держателем. Не вышло — значит сеть уже кто-то держит, и
    // мы просто подключаемся. Гонка здесь безобидна: проигравший становится
    // обычным участником.
    NetConfig n;
    n.host = addr_.host;
    n.port = addr_.port;
    n.reuseAddr = false;   // занято — значит занято, перехватывать не надо
    std::string err;
    if (!lis_.listenOn(n, err)) {
        // Порт занят. Но кем: живым держателем или «хвостом» нашей же прошлой
        // сети — соединениями в TIME_WAIT, которые система держит ещё около
        // минуты после закрытия? Во втором случае держателя нет, и, не заняв
        // порт, мы минуту стучались бы в пустоту. Проверяем подключением: если
        // никто не отвечает, порт свободен по существу, и занять его поверх
        // TIME_WAIT можно спокойно — перехватить при этом некого.
        NetConfig probe = n;
        probe.connectTimeoutMs = 500;
        Socket s;
        std::string perr;
        if (!tcpConnect(s, probe, perr)) {
            n.reuseAddr = true;
            std::string err2;
            if (!lis_.listenOn(n, err2))
                listenNote_ = " (порт не занять: " + err + "; повторно: " + err2 +
                              "; проба: " + perr + ")";
        } else {
            listenNote_ = " (порт держит другая программа: " + err + ")";
        }
        s.close();
    }
    if (lis_.valid()) {
        hosting_ = true;
        hub_ = std::thread([this] { hubLoop(); });
    }
    client_ = std::thread([this] { clientLoop(); });
}

void Net::stop() {
    stopping_ = true;
    // Сначала дожидаемся потоков, потом закрываем сокеты. Оба потока ждут
    // данные не дольше 200 мс и на каждом круге смотрят stopping_, так что
    // ожидание короткое. Прежний порядок — закрыть сокет, в который другой
    // поток в эту секунду читает, — гонка: поток мог работать с уже закрытым
    // описателем, а система могла успеть выдать его номер новому сокету.
    if (client_.joinable()) client_.join();
    if (hub_.joinable()) hub_.join();
    {
        std::lock_guard g(sendMtx_);
        sock_.close();
    }
    lis_.close();

    std::lock_guard g(epMtx_);
    for (auto& kv : endpoints_)
        if (kv.second) kv.second->close();
    endpoints_.clear();
}

// -------------------------------------------------------- держатель сети --
void Net::hubLoop() {
    std::vector<std::shared_ptr<Conn>> conns;
    std::map<uint32_t, std::shared_ptr<Conn>> byId;
    // Кто какой путь занял: ключ — узел, вид, номер.
    std::map<uint32_t, std::pair<uint32_t, uint32_t>> owners;  // key → (conn, endpoint)
    uint32_t nextConn = 1;

    auto key = [](uint8_t node, uint8_t kind, uint8_t path) {
        return (uint32_t(node) << 16) | (uint32_t(kind) << 8) | uint32_t(path);
    };

    while (!stopping_.load()) {
        std::vector<sock_t> ws;
        ws.push_back(lis_.handle());
        for (const auto& c : conns) ws.push_back(c->sock->handle());
        std::vector<char> ready;
        selectRead(ws, ready, 200);
        if (stopping_.load()) break;
        if (ready.empty()) continue;

        // Новое подключение.
        if (ready[0]) {
            auto s = std::make_shared<Socket>();
            if (lis_.acceptNow(*s)) {
                NetConfig n;
                n.noDelay = true;
                s->applyOptions(n);
                auto c = std::make_shared<Conn>();
                c->sock = s;
                c->id = nextConn++;
                conns.push_back(c);
                byId[c->id] = c;
            }
        }

        // Данные от участников.
        for (size_t i = 0; i < conns.size();) {
            const size_t ri = i + 1;
            bool drop = false;
            if (ri < ready.size() && ready[ri]) {
                uint8_t rx[2048];
                const int n = conns[i]->sock->recvSome(rx, int(sizeof(rx)), 0);
                if (n == 0 || n == -1) {
                    drop = true;
                } else if (n > 0) {
                    auto& c = conns[i];
                    c->buf.insert(c->buf.end(), rx, rx + n);
                    uint8_t type = 0;
                    std::vector<uint8_t> body;
                    bool broken = false;
                    while (nextFrame(c->buf, type, body, broken)) {
                        const uint8_t* p = body.data();
                        const size_t   m = body.size();
                        if (type == T_HELLO_REQ) {
                            std::vector<uint8_t> b;
                            putU32(b, c->id);
                            sendFrame(*c->sock, c->sendMtx, T_HELLO_ACK, b);
                        } else if (type == T_CLAIM_REQ && m >= 7) {
                            const uint32_t ep = getU32(p);
                            const uint32_t k = key(p[4], p[5], p[6]);
                            std::vector<uint8_t> b;
                            putU32(b, ep);
                            // Сравниваем и соединение, и точку внутри него.
                            // Только по соединению было бы мало: два канала
                            // одной программы идут по одному соединению, и
                            // второй занимал бы уже занятый путь. Повторное
                            // занятие тем же каналом (после переподключения)
                            // при этом остаётся разрешённым.
                            auto it = owners.find(k);
                            if (it != owners.end() &&
                                (it->second.first != c->id || it->second.second != ep)) {
                                char why[128];
                                std::snprintf(why, sizeof(why),
                                              "Путь %s №%u узла %u уже занят в сети",
                                              p[5] ? "программы" : "данных",
                                              unsigned(p[6]), unsigned(p[4]));
                                b.push_back(0);
                                const uint8_t len = uint8_t(std::strlen(why));
                                b.push_back(len);
                                b.insert(b.end(), why, why + len);
                            } else {
                                owners[k] = {c->id, ep};
                                b.push_back(1);
                                b.push_back(0);
                            }
                            sendFrame(*c->sock, c->sendMtx, T_CLAIM_ACK, b);
                        } else if (type == T_RELEASE && m >= 3) {
                            const uint32_t k = key(p[0], p[1], p[2]);
                            auto it = owners.find(k);
                            if (it != owners.end() && it->second.first == c->id)
                                owners.erase(it);
                        } else if (type == T_SEND && m >= 9) {
                            const uint32_t k = key(p[0], p[1], p[2]);
                            const uint32_t from = getU32(p + 3);
                            const uint16_t len = getU16(p + 7);
                            if (m >= 9 + size_t(len)) {
                                auto it = owners.find(k);
                                auto oc = (it != owners.end()) ? byId.find(it->second.first)
                                                               : byId.end();
                                if (it != owners.end() && oc != byId.end()) {
                                    std::vector<uint8_t> b;
                                    putU32(b, c->id);
                                    putU32(b, from);
                                    putU32(b, it->second.second);
                                    putU16(b, len);
                                    b.insert(b.end(), p + 9, p + 9 + len);
                                    sendFrame(*oc->second->sock, oc->second->sendMtx,
                                              T_DELIVER, b);
                                } else {
                                    std::vector<uint8_t> b;
                                    putU32(b, from);
                                    sendFrame(*c->sock, c->sendMtx, T_NOROUTE, b);
                                }
                            }
                        } else if (type == T_REPLY && m >= 14) {
                            const uint32_t dstConn = getU32(p);
                            const uint32_t dstEp   = getU32(p + 4);
                            const uint32_t srcEp   = getU32(p + 8);
                            const uint16_t len     = getU16(p + 12);
                            auto oc = byId.find(dstConn);
                            if (oc != byId.end() && m >= 14 + size_t(len)) {
                                std::vector<uint8_t> b;
                                putU32(b, c->id);
                                putU32(b, srcEp);
                                putU32(b, dstEp);
                                putU16(b, len);
                                b.insert(b.end(), p + 14, p + 14 + len);
                                sendFrame(*oc->second->sock, oc->second->sendMtx, T_DELIVER, b);
                            }
                        }
                    }
                    if (broken) drop = true;
                }
            }

            if (drop) {
                // Участник ушёл — освобождаем всё, что он занимал. Иначе путь
                // остался бы «занят» до перезапуска держателя.
                const uint32_t id = conns[i]->id;
                for (auto it = owners.begin(); it != owners.end();)
                    if (it->second.first == id) it = owners.erase(it); else ++it;
                byId.erase(id);
                conns.erase(conns.begin() + long(i));
            } else {
                ++i;
            }
        }
    }
}

// --------------------------------------------------------- наша сторона -----
bool Net::clientConnect(std::string& err) {
    NetConfig n;
    // Держатель мог связаться с 0.0.0.0 — подключаться туда нельзя, идём на себя.
    n.host = (addr_.host == "0.0.0.0" || addr_.host.empty()) ? "127.0.0.1" : addr_.host;
    n.port = addr_.port;
    n.noDelay = true;
    n.connectTimeoutMs = 1500;

    Socket s;
    if (!tcpConnect(s, n, err)) return false;
    {
        std::lock_guard g(sendMtx_);
        sock_ = std::move(s);
    }
    return sendFrame(sock_, sendMtx_, T_HELLO_REQ, {});
}

void Net::clientLoop() {
    std::vector<uint8_t> buf;
    while (!stopping_.load()) {
        // Проверяем именно сокет, а не признак рукопожатия: connected_ поднимается
        // только по ответу держателя, и если ждать его здесь, поток будет
        // переподключаться снова и снова, так и не прочитав этот ответ.
        bool haveSock = false;
        {
            std::lock_guard g(sendMtx_);
            haveSock = sock_.valid();
        }
        if (!haveSock) {
            std::string err;
            if (!clientConnect(err)) {
                {
                    std::lock_guard g(statusMtx_);
                    statusText_ = "сеть " + addr_.text() + " недоступна: " + err;
                }
                for (int i = 0; i < 20 && !stopping_.load(); ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                continue;
            }
            buf.clear();
        }

        uint8_t rx[2048];
        const int n = sock_.recvSome(rx, int(sizeof(rx)), 200);
        if (n == 0 || n == -1) {
            connected_ = false;
            {
                std::lock_guard g(sendMtx_);
                sock_.close();
            }
            {
                std::lock_guard g(statusMtx_);
                statusText_ = "связь с сетью " + addr_.text() + " потеряна, повтор…";
            }
            // Ждущего занятия пути надо разбудить, иначе он повиснет до тайм-аута.
            {
                std::lock_guard g(claimMtx_);
                if (claimWaiting_) {
                    claimDone_ = true;
                    claimOk_ = false;
                    claimErr_ = "связь с сетью потеряна";
                    claimCv_.notify_all();
                }
            }
            continue;
        }
        if (n > 0) buf.insert(buf.end(), rx, rx + n);

        uint8_t type = 0;
        std::vector<uint8_t> body;
        bool broken = false;
        while (nextFrame(buf, type, body, broken))
            handleFrame(type, body.data(), body.size());
        if (broken) {
            connected_ = false;
            std::lock_guard g(sendMtx_);
            sock_.close();
        }
    }
}

void Net::handleFrame(uint8_t type, const uint8_t* p, size_t n) {
    if (type == T_HELLO_ACK && n >= 4) {
        connId_ = getU32(p);
        connected_ = true;
        {
            std::lock_guard g(statusMtx_);
            statusText_ = "сеть " + addr_.text() +
                          (hosting_.load() ? " (держим здесь)" : " (подключены)");
        }
        reclaimAll();
        return;
    }
    if (type == T_CLAIM_ACK && n >= 6) {
        const uint32_t ep = getU32(p);
        std::lock_guard g(claimMtx_);
        if (claimWaiting_ == ep) {
            claimOk_ = p[4] != 0;
            const uint8_t len = p[5];
            claimErr_.assign(reinterpret_cast<const char*>(p + 6),
                             (n >= 6u + len) ? len : 0);
            claimDone_ = true;
            claimCv_.notify_all();
        }
        return;
    }
    if (type == T_DELIVER && n >= 14) {
        const PeerId from{getU32(p), getU32(p + 4)};
        const uint32_t dstEp = getU32(p + 8);
        const uint16_t len = getU16(p + 12);
        if (n < 14u + len) return;
        InboxPtr box;
        {
            std::lock_guard g(epMtx_);
            auto it = endpoints_.find(dstEp);
            if (it != endpoints_.end()) box = it->second;
        }
        if (box) box->deliver(p + 14, len, from);
        return;
    }
    // T_NOROUTE намеренно ничего не делает: для мастера «никто не отозвался» —
    // это тайм-аут, ровно как в живой сети. Отдельной ошибкой это не считаем,
    // иначе поведение разошлось бы с настоящим адаптером.
}

bool Net::clientSend(uint8_t type, const std::vector<uint8_t>& payload) {
    if (!connected_.load()) return false;
    return sendFrame(sock_, sendMtx_, type, payload);
}

void Net::reclaimAll() {
    // После переподключения все наши пути надо занять заново: держатель мог
    // смениться и о нас не знать.
    std::vector<Claim> copy;
    {
        std::lock_guard g(epMtx_);
        copy = claims_;
    }
    for (const Claim& c : copy) {
        std::vector<uint8_t> b;
        putU32(b, c.endpointId);
        b.push_back(c.node);
        b.push_back(c.kind);
        b.push_back(c.path);
        clientSend(T_CLAIM_REQ, b);
    }
}

InboxPtr Net::makeMaster(uint32_t& endpointId) {
    auto box = std::make_shared<Inbox>();
    endpointId = nextEndpoint_.fetch_add(1);
    std::lock_guard g(epMtx_);
    endpoints_[endpointId] = box;
    return box;
}

void Net::dropEndpoint(uint32_t endpointId) {
    std::lock_guard g(epMtx_);
    auto it = endpoints_.find(endpointId);
    if (it != endpoints_.end()) {
        if (it->second) it->second->close();
        endpoints_.erase(it);
    }
}

InboxPtr Net::claimSlave(uint8_t node, bool programPath, uint8_t path,
                             uint32_t& endpointId, std::string& err) {
    // Дожидаемся связи: без неё занимать нечего.
    for (int i = 0; i < 30 && !connected_.load() && !stopping_.load(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!connected_.load()) {
        err = "Сеть " + addr_.text() + " недоступна: " + status() + listenNote_;
        return nullptr;
    }

    auto box = std::make_shared<Inbox>();
    const uint32_t ep = nextEndpoint_.fetch_add(1);
    {
        std::lock_guard g(epMtx_);
        endpoints_[ep] = box;
    }

    {
        std::lock_guard g(claimMtx_);
        claimWaiting_ = ep;
        claimDone_ = false;
        claimOk_ = false;
        claimErr_.clear();
    }

    std::vector<uint8_t> b;
    putU32(b, ep);
    b.push_back(node);
    b.push_back(uint8_t(programPath ? 1 : 0));
    b.push_back(path);
    if (!clientSend(T_CLAIM_REQ, b)) {
        dropEndpoint(ep);
        err = "Не удалось обратиться к сети";
        return nullptr;
    }

    bool ok = false;
    {
        std::unique_lock lk(claimMtx_);
        claimCv_.wait_for(lk, std::chrono::seconds(3), [this] { return claimDone_; });
        ok = claimDone_ && claimOk_;
        if (!ok) err = claimErr_.empty() ? "Сеть не ответила на занятие пути" : claimErr_;
        claimWaiting_ = 0;
    }
    if (!ok) {
        dropEndpoint(ep);
        return nullptr;
    }

    {
        std::lock_guard g(epMtx_);
        claims_.push_back(Claim{node, uint8_t(programPath ? 1 : 0), path, ep});
    }
    endpointId = ep;
    return box;
}

void Net::releaseSlave(uint32_t endpointId, uint8_t node, bool programPath, uint8_t path) {
    {
        std::lock_guard g(epMtx_);
        for (auto it = claims_.begin(); it != claims_.end(); ++it)
            if (it->endpointId == endpointId) { claims_.erase(it); break; }
    }
    std::vector<uint8_t> b;
    b.push_back(node);
    b.push_back(uint8_t(programPath ? 1 : 0));
    b.push_back(path);
    clientSend(T_RELEASE, b);
    dropEndpoint(endpointId);
}

bool Net::sendTo(uint8_t node, bool programPath, uint8_t path, uint32_t fromEndpoint,
                     const uint8_t* data, int len, std::string& err) {
    if (!connected_.load()) { err = "Сеть " + addr_.text() + " недоступна"; return false; }
    if (len < 0 || size_t(len) > kMaxBody - 16) { err = "Сообщение слишком велико"; return false; }
    std::vector<uint8_t> b;
    b.push_back(node);
    b.push_back(uint8_t(programPath ? 1 : 0));
    b.push_back(path);
    putU32(b, fromEndpoint);
    putU16(b, uint16_t(len));
    b.insert(b.end(), data, data + len);
    if (!clientSend(T_SEND, b)) { err = "Не удалось отправить в сеть"; return false; }
    err.clear();
    return true;
}

bool Net::replyTo(PeerId to, uint32_t fromEndpoint, const uint8_t* data, int len,
                      std::string& err) {
    if (!connected_.load()) { err = "Сеть недоступна"; return false; }
    if (!to.valid()) { err = "Отвечать некому: запроса не было"; return false; }
    if (len < 0 || size_t(len) > kMaxBody - 16) { err = "Сообщение слишком велико"; return false; }
    std::vector<uint8_t> b;
    putU32(b, to.conn);
    putU32(b, to.endpoint);
    putU32(b, fromEndpoint);
    putU16(b, uint16_t(len));
    b.insert(b.end(), data, data + len);
    if (!clientSend(T_REPLY, b)) { err = "Не удалось отправить ответ"; return false; }
    err.clear();
    return true;
}

}  // namespace mbpv

// ================================================ MbPlusVirtualChannel ======
bool MbPlusVirtualChannel::openPath(const MbPlusConfig& cfg, Role role, std::string& err) {
    close();

    cfg_ = cfg;
    role_ = role;
    unitId_ = cfg.unitId;
    programPath_ = cfg.programPath;
    err_.clear();

    mbpv::NetAddr a;
    a.host = cfg.netHost.empty() ? "127.0.0.1" : cfg.netHost;
    a.port = cfg.netPort ? cfg.netPort : uint16_t(5010);
    net_ = mbpv::Net::get(a);

    if (role == ROLE_SLAVE) {
        node_ = cfg.virtualNode;
        path_ = cfg.slavePath;
        if (!node_ || node_ > 64) { err = "Свой узел — адрес от 1 до 64"; return false; }
        if (!mbPlusSlavePathValid(int(path_))) { err = "Путь слейва — номер от 1 до 8"; return false; }

        inbox_ = net_->claimSlave(node_, programPath_, path_, endpointId_, err);
        if (!inbox_) return false;
        claimed_ = true;

        char b[160];
        std::snprintf(b, sizeof(b), "%s.%u.0.0.0.0 узел %u (сеть %s)",
                      programPath_ ? "PS" : "DS", unsigned(path_), unsigned(node_),
                      a.text().c_str());
        peer_ = b;
        return true;
    }

    // Мостов в виртуальной сети нет, и делать вид, что есть, нельзя: маршрут
    // длиннее двух чисел молча ушёл бы к соседнему узлу своей же сети, а
    // пользователь искал бы причину в настройках прибора. Лучше отказать сразу.
    if (cfg.route[2] || cfg.route[3] || cfg.route[4]) {
        err = "Мостов в виртуальной сети нет: маршрут «" + mbPlusRouteText(cfg.route) +
              "» пройти некуда. Здесь работают «<узел>» и «<узел>.<путь>».";
        net_.reset();
        return false;
    }

    // Мастеру достаточно ящика для ответов: его никто не ищет. Но открытым
    // канал объявляем только когда сеть доступна — иначе первые запросы уйдут
    // в никуда и пользователь увидит тайм-ауты вместо внятной причины.
    for (int i = 0; i < 30 && !net_->connected(); ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    if (!net_->connected()) {
        err = "Сеть " + a.text() + " недоступна: " + net_->status();
        net_.reset();
        return false;
    }
    inbox_ = net_->makeMaster(endpointId_);
    char b[160];
    std::snprintf(b, sizeof(b), "%s.%s (сеть %s)", programPath_ ? "PM" : "DM",
                  mbPlusRouteText(cfg_.route).c_str(), a.text().c_str());
    peer_ = b;
    return true;
}

void MbPlusVirtualChannel::close() {
    if (net_ && endpointId_) {
        if (claimed_) net_->releaseSlave(endpointId_, node_, programPath_, path_);
        else          net_->dropEndpoint(endpointId_);
    }
    claimed_ = false;
    endpointId_ = 0;
    inbox_.reset();
    net_.reset();
    replyTo_ = {};
}

void MbPlusVirtualChannel::purge() {
    if (inbox_) inbox_->drain();
}

// Сбросить разговор, но не саму сеть.
//
// Раньше здесь было честное close() + openPath(), и это оказалось ошибкой:
// close() отпускал последнюю ссылку на сеть, сеть разбиралась вместе с
// потоками и сокетом, а openPath поднимал всё заново — секунды на каждый
// тайм-аут. Мастер от этого уходил в вечное переподключение и не отвечал вовсе.
//
// На самом деле от сброса нужно одно: чтобы опоздавший ответ никому не
// достался. Для этого хватает новой точки: старый номер больше не существует, и
// держатель сети просто выбросит адресованное ему.
bool MbPlusVirtualChannel::reset(std::string& err) {
    if (!net_ || !inbox_) {
        const MbPlusConfig cfg = cfg_;
        const Role role = role_;
        close();
        return openPath(cfg, role, err);
    }

    if (role_ == ROLE_MASTER) {
        net_->dropEndpoint(endpointId_);
        inbox_ = net_->makeMaster(endpointId_);
        err.clear();
        return true;
    }

    // Слейв держит ещё и путь — его надо занять заново, чтобы держатель знал
    // новый номер точки.
    net_->releaseSlave(endpointId_, node_, programPath_, path_);
    claimed_ = false;
    inbox_ = net_->claimSlave(node_, programPath_, path_, endpointId_, err);
    if (!inbox_) return false;
    claimed_ = true;
    replyTo_ = {};
    err.clear();
    return true;
}

bool MbPlusVirtualChannel::alive() const {
    // Разрыв связи с сетью — не потеря канала: он восстановится сам, а
    // мастер тем временем получит тайм-ауты. Так же ведёт себя живая сеть, где
    // узел может замолчать и вернуться.
    return inbox_ && inbox_->alive();
}

int MbPlusVirtualChannel::read(uint8_t* buf, int cap, int timeoutMs) {
    if (!inbox_ || cap <= 0) return CH_ERROR;
    const int n = inbox_->take(buf, cap, timeoutMs);
    if (n < 0) return CH_ERROR;
    if (n == 0) return CH_TIMEOUT;
    if (role_ == ROLE_SLAVE) replyTo_ = inbox_->lastFrom();
    return n;
}

int MbPlusVirtualChannel::write(const uint8_t* buf, int len) {
    if (!net_ || !inbox_ || len <= 0) return -1;

    std::string err;
    if (role_ == ROLE_SLAVE) {
        if (!net_->replyTo(replyTo_, endpointId_, buf, len, err)) { err_ = err; return -1; }
        return len;
    }

    // Маршрут разрешается на каждой посылке, и
    // «никого нет» — не ошибка передачи, а будущий тайм-аут.
    if (!net_->sendTo(cfg_.route[0], programPath_,
                      cfg_.route[1] ? cfg_.route[1] : uint8_t(1),
                      endpointId_, buf, len, err)) {
        err_ = err;
        return len;          // запрос «ушёл в эфир» — мастер получит тайм-аут
    }
    err_.clear();
    return len;
}

}  // namespace mb
