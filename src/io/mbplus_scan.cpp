#include "mbplus_scan.h"

#include "../core/channel.h"
#include "../core/pdu.h"
#include "../core/traffic.h"
#include "mbplus_virtual.h"

#include <cstdio>
#include <cstring>
#include <memory>

namespace mb {

std::string mbPlusRouteString(const std::vector<uint8_t>& route) {
    std::string s;
    for (size_t k = 0; k < route.size(); ++k) {
        if (k) s += '.';
        s += std::to_string(int(route[k]));
    }
    return s;
}

namespace {

// Один канал на пробу — настоящая плата или виртуальная сеть, как в
// makeChannelSource самой программы.
struct ProbeLink {
    std::shared_ptr<MbPlusChannel>        real;
    std::shared_ptr<MbPlusVirtualChannel> virt;
    IChannel* ch = nullptr;

    bool open(const MbPlusConfig& cfg, std::string& err) {
        if (mbPlusIsVirtual(cfg)) {
            virt = std::make_shared<MbPlusVirtualChannel>();
            if (!virt->openPath(cfg, ROLE_MASTER, err)) { virt.reset(); return false; }
            ch = virt.get();
        } else {
            real = std::make_shared<MbPlusChannel>();
            if (!real->openPath(cfg, ROLE_MASTER, err)) { real.reset(); return false; }
            ch = real.get();
        }
        return true;
    }
    void close() {
        if (ch) ch->close();
        ch = nullptr;
        real.reset();
        virt.reset();
    }
};

// 0 — ответ получен, 1 — тайм-аут, 2 — ошибка канала (lastError).
int exchange(IChannel& ch, const PduBuf& pdu, int timeoutMs, uint8_t* resp, int& respLen,
             uint32_t& ms) {
    ch.purge();
    const uint64_t t0 = nowMicros();
    if (ch.write(pdu.data, int(pdu.len)) != int(pdu.len)) return 2;
    const int n = ch.read(resp, int(kMaxPdu), timeoutMs);
    ms = uint32_t((nowMicros() - t0) / 1000);
    if (n == CH_TIMEOUT) return 1;
    if (n <= 0) return 2;
    respLen = n;
    return 0;
}

bool buildRequest(const MbPlusScanOptions& o, PduBuf& pdu) {
    if (o.fc == FC_DIAGNOSTICS) return req::diagnostics(pdu, 0x0000, 0xA5A5);
    if (o.fc == 1 || o.fc == 2 || o.fc == 3 || o.fc == 4)
        return req::read(pdu, o.fc, o.addr, o.count ? o.count : 1);
    return false;
}

}  // namespace

MbPlusScanner::~MbPlusScanner() {
    cancel();
    join();
}

void MbPlusScanner::log(const std::string& s) {
    std::lock_guard g(mtx_);
    st_.log.push_back(s);
}

void MbPlusScanner::setProgress(const std::string& s) {
    std::lock_guard g(mtx_);
    st_.progress = s;
}

void MbPlusScanner::snapshot(Snapshot& out) const {
    std::lock_guard g(mtx_);
    out = st_;
    out.running = running_.load();
}

void MbPlusScanner::cancel() { cancel_.store(true); }

void MbPlusScanner::join() {
    if (thread_.joinable()) thread_.join();
}

bool MbPlusScanner::start(const MbPlusScanOptions& o, std::string& err) {
    if (running_.load()) { err = "Поиск уже идёт"; return false; }
    if (o.from < 1 || o.to > 64 || o.from > o.to) {
        err = "Диапазон адресов узлов — от 1 до 64, начало не больше конца";
        return false;
    }
    if (o.via.size() > 4) { err = "Маршрут до моста — не больше четырёх переходов"; return false; }
    for (uint8_t h : o.via)
        if (h < 1 || h > 64) { err = "Переход маршрута — адрес узла 1…64"; return false; }
    PduBuf pdu;
    if (!buildRequest(o, pdu)) { err = "Для поиска годятся только функции 1, 2, 3, 4 и 8"; return false; }
    if (!mbPlusIsVirtual(o.base) && !mbPlusAvailable()) {
        err = mbPlusUnavailableReason();
        return false;
    }
    join();
    opt_ = o;
    {
        std::lock_guard g(mtx_);
        st_ = Snapshot();
    }
    cancel_.store(false);
    running_.store(true);
    thread_ = std::thread([this] { run(); });
    return true;
}

MbPlusScanner::NetResult MbPlusScanner::scanNet(const std::vector<uint8_t>& prefix,
                                                bool earlyAbort) {
    NetResult res;
    const std::string pre = mbPlusRouteString(prefix);
    char line[160];
    if (!prefix.empty())
        std::snprintf(line, sizeof(line), "[За мостом %s: адреса %d…%d]", pre.c_str(), opt_.from,
                      opt_.to);
    else if (mbPlusIsVirtual(opt_.base))
        std::snprintf(line, sizeof(line), "[Виртуальная сеть: адреса %d…%d]", opt_.from, opt_.to);
    else
        std::snprintf(line, sizeof(line), "[Сеть адаптера %d: адреса %d…%d]", opt_.base.adapter,
                      opt_.from, opt_.to);
    log(line);

    PduBuf pdu;
    buildRequest(opt_, pdu);

    int probes = 0;
    std::string firstErr;
    bool sameErr = true;
    const int total = opt_.to - opt_.from + 1;
    for (int node = opt_.from; node <= opt_.to && !cancel_.load(); ++node) {
        std::vector<uint8_t> route = prefix;
        route.push_back(uint8_t(node));
        const std::string rt = mbPlusRouteString(route);
        std::snprintf(line, sizeof(line), "опрашиваю %s (%d из %d)", rt.c_str(),
                      node - opt_.from + 1, total);
        setProgress(line);

        MbPlusConfig cfg = opt_.base;
        std::memset(cfg.route, 0, sizeof(cfg.route));
        for (size_t k = 0; k < route.size() && k < 5; ++k) cfg.route[k] = route[k];

        ProbeLink link;
        std::string err;
        if (!link.open(cfg, err)) {
            std::snprintf(line, sizeof(line), "узел %-3d путь занять не удалось: %s", node,
                          err.c_str());
            log(line);
            continue;
        }
        uint8_t  resp[kMaxPdu];
        int      respLen = 0;
        uint32_t ms = 0;
        const int rc = exchange(*link.ch, pdu, opt_.timeoutMs, resp, respLen, ms);
        ++probes;
        {
            std::lock_guard g(mtx_);
            ++st_.probes;
        }
        if (rc == 0) {
            const RespInfo r = parseResponse(resp, size_t(respLen), pdu.data, pdu.len);
            MbPlusFound f;
            f.route = route;
            f.ms = ms;
            char what[128];
            if (r.ok) std::snprintf(what, sizeof(what), "ответил за %u мс", unsigned(ms));
            else if (r.exception) {
                f.exception = r.exception;
                std::snprintf(what, sizeof(what), "исключение %u (%s) — узел есть",
                              unsigned(r.exception), excName(r.exception));
            } else
                std::snprintf(what, sizeof(what), "ответил, но ответ не разобран");
            f.answer = what;
            std::snprintf(line, sizeof(line), "узел %-3d %s", node, what);
            log(line);
            {
                std::lock_guard g(mtx_);
                st_.found.push_back(f);
                ++st_.answered;
            }
            res.nodes.push_back(node);
            sameErr = false;
        } else if (rc == 2) {
            const std::string e = link.ch->lastError();
            const bool absent = e.find("не ответил") != std::string::npos ||
                                e.find("нет в сети") != std::string::npos;
            if (!absent) {
                // «Узел не слушает», «сессия закрыта удалённым узлом», «сессия
                // прервана» — такое может сказать только живой узел.
                const bool alive = e.find("не слушает") != std::string::npos ||
                                   e.find("удалённым узлом") != std::string::npos ||
                                   e.find("прервана") != std::string::npos;
                std::snprintf(line, sizeof(line), "узел %-3d %s%s", node, e.c_str(),
                              alive ? " — узел есть" : "");
                log(line);
                if (alive) {
                    MbPlusFound f;
                    f.route = route;
                    f.ms = ms;
                    f.answer = e;
                    {
                        std::lock_guard g(mtx_);
                        st_.found.push_back(f);
                        ++st_.answered;
                    }
                    res.nodes.push_back(node);
                }
            }
            if (firstErr.empty()) firstErr = e;
            else if (e != firstErr) sameErr = false;
        } else {
            sameErr = false;   // тайм-аут: маршрут прошёл, за ним пусто
        }
        link.close();

        if (earlyAbort && probes == 8 && res.nodes.empty() && sameErr && !firstErr.empty()) {
            res.aborted = true;
            res.abortWhy = firstErr;
            std::snprintf(line, sizeof(line),
                          "первые 8 проб — один и тот же отказ «%s»: узел %s маршруты не "
                          "пропускает, дальше не ищем", firstErr.c_str(), pre.c_str());
            log(line);
            break;
        }
    }
    if (!res.aborted) {
        std::snprintf(line, sizeof(line), "откликнулось узлов: %d", int(res.nodes.size()));
        log(line);
    }
    return res;
}

void MbPlusScanner::run() {
    // Сети обходятся в ширину: своя (или за заданным мостом), потом за каждым
    // найденным узлом — пока хватает переходов маршрута. Сеть, где откликнулись
    // только адреса 1…8, как мост не пробуется: это почти наверняка восемь
    // путей слейва хост-адаптера (компьютера с платой).
    std::vector<std::vector<uint8_t>> queue;
    queue.push_back(opt_.via);
    for (size_t qi = 0; qi < queue.size() && !cancel_.load(); ++qi) {
        const std::vector<uint8_t> prefix = queue[qi];
        const NetResult r = scanNet(prefix, !prefix.empty() && opt_.discover);
        if (r.nodes.empty()) continue;

        bool onlyPaths = !prefix.empty();
        for (int n : r.nodes) if (n > 8) onlyPaths = false;

        if (!prefix.empty()) {
            // Узел, за которым нашлась сеть, — мост (или хост-адаптер).
            std::lock_guard g(mtx_);
            for (MbPlusFound& f : st_.found) {
                if (f.route != prefix) continue;
                f.kind = onlyPaths ? MbPlusFound::HOSTPATHS : MbPlusFound::BRIDGE;
                f.behind = r.nodes;
                break;
            }
        }
        if (onlyPaths) {
            log("ВНИМАНИЕ: за " + mbPlusRouteString(prefix) + " откликнулись только адреса 1…8 — "
                "это может быть не сеть за мостом, а восемь путей слейва хост-адаптера");
        }
        if (!opt_.discover || onlyPaths) continue;
        if (int(prefix.size()) >= opt_.maxHops) continue;
        for (int bridge : r.nodes) {
            std::vector<uint8_t> next = prefix;
            next.push_back(uint8_t(bridge));
            if (next.size() <= 5) queue.push_back(next);
        }
    }

    {
        std::lock_guard g(mtx_);
        st_.cancelled = cancel_.load();
        if (st_.cancelled) st_.progress = "Остановлено";
        else if (st_.found.empty()) st_.progress = "Никто не ответил";
        else {
            int bridges = 0;
            for (const MbPlusFound& f : st_.found) if (f.kind == MbPlusFound::BRIDGE) ++bridges;
            char line[96];
            if (bridges)
                std::snprintf(line, sizeof(line), "Готово: узлов %d, из них мостов %d",
                              int(st_.found.size()), bridges);
            else
                std::snprintf(line, sizeof(line), "Готово: узлов %d", int(st_.found.size()));
            st_.progress = line;
        }
    }
    running_.store(false);
}

}  // namespace mb
