#include "engine.h"

#include <algorithm>
#include <chrono>
#include <cstdio>

namespace mb {

// ============================================================== LinkWorker ===
LinkWorker::LinkWorker(Project& proj, const LinkConfig& cfg)
    : proj_(proj), cfg_(cfg), st_(proj.statsFor(cfg.id)), log_(proj.traffic) {
    shared_.rng ^= uint32_t(cfg.id * 2654435761u) | 1u;
}

LinkWorker::~LinkWorker() { stop(); }

void LinkWorker::sleepMs(uint32_t ms) {
    if (!ms) return;
    const uint64_t end = nowMillis() + ms;
    while (!shouldStop()) {
        const uint64_t now = nowMillis();
        if (now >= end) break;
        const uint64_t left = end - now;
        std::this_thread::sleep_for(std::chrono::milliseconds(left > 20 ? 20 : left));
    }
}

bool LinkWorker::start(std::string& err) {
    if (running_.load()) return true;
    stop_.store(false);
    running_.store(true);
    st_.running.store(true);
    st_.setStatus("Запуск…");

    // Проверяем доступность ресурса синхронно, чтобы сразу вернуть ошибку.
    // Чем именно занят ресурс — порт или слушающий сокет — знает источник.
    if (ChannelSourcePtr probe = makeChannelSource(cfg_)) {
        if (!probe->probe(err)) {
            running_.store(false);
            st_.running.store(false);
            st_.setStatus("Ошибка: " + err);
            return false;
        }
    }

    th_ = std::thread(&LinkWorker::threadMain, this);
    return true;
}

void LinkWorker::stop() {
    if (!running_.load() && !th_.joinable()) return;
    stop_.store(true);
    qCv_.notify_all();
    if (th_.joinable()) th_.join();
    running_.store(false);
    st_.running.store(false);
    st_.connected.store(false);
    st_.clients.store(0);
    st_.setStatus("Остановлен");
}

void LinkWorker::queueWrite(const std::shared_ptr<WriteRequest>& w) {
    {
        std::lock_guard g(qMtx_);
        queue_.push_back(w);
    }
    qCv_.notify_all();
}

void LinkWorker::pokePolls() { qCv_.notify_all(); }

std::shared_ptr<WriteRequest> LinkWorker::takeQueuedWrite() {
    std::lock_guard g(qMtx_);
    if (queue_.empty()) return nullptr;
    auto w = queue_.front();
    queue_.pop_front();
    return w;
}

void LinkWorker::waitForWork(uint64_t waitUs) {
    std::unique_lock lk(qMtx_);
    qCv_.wait_for(lk, std::chrono::microseconds(waitUs ? waitUs : 1000));
}

void LinkWorker::threadMain() {
    proto_ = makeProtocol(cfg_);
    if (ChannelSourcePtr src = makeChannelSource(cfg_)) runChannels(*src);
    else                                                st_.setStatus("Неподдерживаемый тип канала");
    running_.store(false);
    st_.running.store(false);
    st_.connected.store(false);
}

// Каждая линия получает свою сессию протокола: состояние разговора у сессий
// раздельное, а общее для канала (курсоры обхода определений) лежит в shared_.
void LinkWorker::runSession(IChannel& ch) {
    if (!proto_) return;
    SessionContext ctx{proj_, cfg_, st_, log_, *this, shared_};
    if (ProtocolSessionPtr ses = proto_->makeSession(ctx)) ses->run(ch);
}

// ------------------------------------------------- Общий цикл канала связи ---
// Один и тот же цикл обслуживает COM-порт, TCP-клиент и TCP-сервер. Всё, чем
// они отличаются, спрятано за источником: где брать линию, сколько ждать между
// попытками и что писать в строке состояния. Источник, отдающий несколько
// линий сразу (TCP-сервер), обслуживает каждую в отдельном потоке; остальные
// ведут сессию прямо здесь и после её конца берут линию заново.
void LinkWorker::runChannels(IChannelSource& src) {
    std::string err;
    if (!src.open(err)) {
        st_.setStatus("Ошибка: " + err);
        log_.addNote(cfg_.id, DIR_ERR, err.c_str(), TF_LINK_ERROR);
        return;
    }

    const bool multi = src.multi();
    if (multi) {
        const std::string note = src.describe();
        if (!note.empty()) {
            st_.setStatus(note);
            log_.addNote(cfg_.id, DIR_INFO, note.c_str());
        }
        st_.connected.store(true);
    }

    // Каждое соединение обслуживается своим потоком; завершившиеся снимаются
    // по флагу done, чтобы список не рос бесконечно.
    struct Session {
        std::thread th;
        std::shared_ptr<std::atomic<bool>> done;
    };
    std::vector<Session> sessions;

    while (!shouldStop()) {
        SourcePolicy pol = src.policy();
        if (!multi && !pol.pendingNote.empty()) st_.setStatus(pol.pendingNote);

        ChannelSlot slot;
        err.clear();
        // У сервера ожидание короткое: между попытками надо убирать за
        // отработавшими сессиями. Остальные источники ждут столько, сколько
        // нужно на открытие порта или подключение.
        const SourceWait got = src.next(multi ? 200 : 0, slot, err);

        for (size_t i = sessions.size(); i-- > 0;) {
            if (sessions[i].done->load()) {
                if (sessions[i].th.joinable()) sessions[i].th.join();
                sessions.erase(sessions.begin() + ptrdiff_t(i));
            }
        }
        if (shouldStop()) break;
        if (got == SRC_CLOSED) break;
        if (got == SRC_IDLE)   continue;
        if (got == SRC_RETRY) {
            st_.setStatus("Ошибка: " + err);
            log_.addNote(cfg_.id, DIR_ERR, err.c_str(), TF_LINK_ERROR);
            if (pol.failureIsError) st_.errOther.fetch_add(1);
            sleepMs(pol.retryDelayMs);
            continue;
        }
        if (!slot.ch) continue;

        // --- Линия одна из многих: своя сессия в своём потоке
        if (multi) {
            if (clientCount_.load() >= cfg_.net.maxClients) {
                log_.addNote(cfg_.id, DIR_ERR, "Отказ: превышен лимит соединений", TF_IGNORED);
                slot.ch->close();
                continue;
            }
            clientCount_.fetch_add(1);
            st_.clients.store(clientCount_.load());
            if (!slot.openNote.empty())
                log_.addNote(cfg_.id, DIR_INFO, slot.openNote.c_str());

            Session ses;
            ses.done = std::make_shared<std::atomic<bool>>(false);
            auto done      = ses.done;
            auto ch        = slot.ch;
            auto closeNote = slot.closeNote;
            ses.th = std::thread([this, ch, done, closeNote] {
                runSession(*ch);
                if (!closeNote.empty()) log_.addNote(cfg_.id, DIR_INFO, closeNote.c_str());
                ch->close();
                clientCount_.fetch_sub(1);
                st_.clients.store(clientCount_.load());
                done->store(true);
            });
            sessions.push_back(std::move(ses));
            continue;
        }

        // --- Линия единственная: ведём сессию здесь
        st_.connected.store(true);
        if (!slot.openNote.empty()) {
            st_.setStatus(slot.openNote);
            log_.addNote(cfg_.id, DIR_INFO, slot.openNote.c_str());
        }

        runSession(*slot.ch);

        // Линия кончилась. У сервера про это пишет сессия соединения, у
        // одиночной линии писать было некому — а разрыв как раз здесь и
        // виден пользователю.
        if (!slot.closeNote.empty())
            log_.addNote(cfg_.id, DIR_INFO, slot.closeNote.c_str());
        slot.ch->close();
        st_.connected.store(false);
        if (!shouldStop()) {
            pol = src.policy();          // настройки могли измениться за сессию
            if (!pol.afterSessionNote.empty()) st_.setStatus(pol.afterSessionNote);
            sleepMs(pol.afterSessionMs);
        }
    }

    src.close();
    for (auto& s : sessions) if (s.th.joinable()) s.th.join();
    st_.connected.store(false);
    if (multi) st_.clients.store(0);
    st_.setStatus("Остановлен");
}

// ================================================================== Engine ===
Engine::Engine(Project& proj) : proj_(proj) {
    simThread_ = std::thread(&Engine::simLoop, this);
}

Engine::~Engine() {
    stopAll();
    simStop_.store(true);
    if (simThread_.joinable()) simThread_.join();
}

void Engine::simLoop() {
    while (!simStop_.load()) {
        if (simOn_.load()) {
            const uint64_t now = nowMillis();
            std::lock_guard g(proj_.cfgMtx);
            for (auto& d : proj_.devices) {
                if (!d->enabled || d->sims.empty()) continue;
                std::lock_guard dg(d->mtx);
                d->tickSimulation(now);
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
}

bool Engine::startLink(int linkId, std::string& err) {
    std::lock_guard g(mtx_);
    for (size_t i = 0; i < workers_.size(); ++i) {
        if (workers_[i]->linkId() != linkId) continue;
        if (workers_[i]->running()) return true;
        workers_.erase(workers_.begin() + ptrdiff_t(i));   // прежний экземпляр уже завершился
        break;
    }
    LinkConfig* cfg = proj_.findLink(linkId);
    if (!cfg) { err = "Канал не найден"; return false; }
    auto w = std::make_unique<LinkWorker>(proj_, *cfg);
    if (!w->start(err)) return false;
    workers_.push_back(std::move(w));
    return true;
}

void Engine::stopLink(int linkId) {
    std::unique_ptr<LinkWorker> victim;
    {
        std::lock_guard g(mtx_);
        for (size_t i = 0; i < workers_.size(); ++i) {
            if (workers_[i]->linkId() == linkId) {
                victim = std::move(workers_[i]);
                workers_.erase(workers_.begin() + ptrdiff_t(i));
                break;
            }
        }
    }
    if (victim) victim->stop();   // join вне блокировки, иначе возможен взаимоблок
}

bool Engine::linkRunning(int linkId) const {
    std::lock_guard g(mtx_);
    for (const auto& w : workers_) if (w->linkId() == linkId) return w->running();
    return false;
}

void Engine::startAll() {
    std::vector<int> ids;
    {
        std::lock_guard g(proj_.cfgMtx);
        for (const auto& l : proj_.links) if (l.enabled) ids.push_back(l.id);
    }
    std::string err;
    for (int id : ids) startLink(id, err);
}

void Engine::stopAll() {
    std::vector<std::unique_ptr<LinkWorker>> all;
    {
        std::lock_guard g(mtx_);
        all = std::move(workers_);
        workers_.clear();
    }
    for (auto& w : all) if (w) w->stop();
}

bool Engine::anyRunning() const {
    std::lock_guard g(mtx_);
    for (const auto& w : workers_) if (w->running()) return true;
    return false;
}

void Engine::refreshConfig(int linkId) {
    std::lock_guard g(mtx_);
    LinkConfig* cfg = proj_.findLink(linkId);
    if (!cfg) return;
    for (auto& w : workers_) if (w->linkId() == linkId) w->updateConfig(*cfg);
}

bool Engine::queueWrite(int linkId, const std::shared_ptr<WriteRequest>& w) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() == linkId && x->running()) { x->queueWrite(w); return true; }
    }
    return false;
}

bool Engine::pokeLink(int linkId) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() == linkId && x->running()) { x->pokePolls(); return true; }
    }
    return false;
}

bool Engine::mbusScanStart(int linkId, int mode, std::string& err) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId || !x->running()) continue;
        const LinkConfig& c = x->config();
        if (c.protocol != PROTO_MBUS || c.role != ROLE_MASTER) {
            err = "Искать приборы может только канал M-Bus в роли мастера";
            return false;
        }
        MbusScanState& s = x->shared().mbusScan;
        {
            std::lock_guard sg(s.mtx);
            if (s.running || s.request != MBSCAN_NONE) { err = "Поиск уже идёт"; return false; }
            s.request  = mode;
            s.done     = false;
            s.cancel   = false;
            s.found.clear();
            s.progress = "Поиск начинается…";
        }
        x->pokePolls();
        return true;
    }
    err = "Канал не запущен — запустите его и повторите поиск";
    return false;
}

bool Engine::mbusScanCancel(int linkId) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId) continue;
        MbusScanState& s = x->shared().mbusScan;
        std::lock_guard sg(s.mtx);
        s.cancel = true;
        s.request = MBSCAN_NONE;
        return true;
    }
    return false;
}

bool Engine::mbusScanSnapshot(int linkId, MbusScanSnapshot& out) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId) continue;
        MbusScanState& s = x->shared().mbusScan;
        std::lock_guard sg(s.mtx);
        out.running  = s.running || s.request != MBSCAN_NONE;
        out.done     = s.done;
        out.progress = s.progress;
        out.found    = s.found;
        return true;
    }
    return false;
}

bool Engine::bacScanStart(int linkId, uint32_t low, uint32_t high, std::string& err) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId || !x->running()) continue;
        const LinkConfig& c = x->config();
        if (c.protocol != PROTO_BACNET || c.role != ROLE_MASTER) {
            err = "Искать приборы может только канал BACnet/IP в роли мастера";
            return false;
        }
        BacScanState& s = x->shared().bacScan;
        {
            std::lock_guard sg(s.mtx);
            if (s.running || s.request) { err = "Поиск уже идёт"; return false; }
            s.request  = true;
            s.low      = low;
            s.high     = high;
            s.done     = false;
            s.cancel   = false;
            s.found.clear();
            s.progress = "Поиск начинается…";
        }
        x->pokePolls();
        return true;
    }
    err = "Канал не запущен — запустите его и повторите поиск";
    return false;
}

bool Engine::bacScanCancel(int linkId) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId) continue;
        BacScanState& s = x->shared().bacScan;
        std::lock_guard sg(s.mtx);
        s.cancel = true;
        s.request = false;
        return true;
    }
    return false;
}

bool Engine::bacScanSnapshot(int linkId, BacScanSnapshot& out) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId) continue;
        BacScanState& s = x->shared().bacScan;
        std::lock_guard sg(s.mtx);
        out.running  = s.running || s.request;
        out.done     = s.done;
        out.progress = s.progress;
        out.found    = s.found;
        return true;
    }
    return false;
}

bool Engine::eipScanStart(int linkId, const std::string& target, std::string& err) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId || !x->running()) continue;
        const LinkConfig& c = x->config();
        if (c.protocol != PROTO_EIP || c.role != ROLE_MASTER) {
            err = "Искать приборы может только канал EtherNet/IP в роли мастера";
            return false;
        }
        EipScanState& s = x->shared().eipScan;
        {
            std::lock_guard sg(s.mtx);
            if (s.running || s.request) { err = "Поиск уже идёт"; return false; }
            s.request  = true;
            s.target   = target;
            s.done     = false;
            s.cancel   = false;
            s.found.clear();
            s.progress = "Поиск начинается…";
        }
        x->pokePolls();
        return true;
    }
    err = "Канал не запущен — запустите его и повторите поиск";
    return false;
}

bool Engine::eipScanCancel(int linkId) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId) continue;
        EipScanState& s = x->shared().eipScan;
        std::lock_guard sg(s.mtx);
        s.cancel = true;
        s.request = false;
        return true;
    }
    return false;
}

bool Engine::eipScanSnapshot(int linkId, EipScanSnapshot& out) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId) continue;
        EipScanState& s = x->shared().eipScan;
        std::lock_guard sg(s.mtx);
        out.running  = s.running || s.request;
        out.done     = s.done;
        out.progress = s.progress;
        out.found    = s.found;
        return true;
    }
    return false;
}

int Engine::queueCommand(int linkId, const ProtoCommand& c, std::string& err) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId || !x->running()) continue;
        if (x->config().role != ROLE_MASTER) {
            err = "Команды посылает только канал в роли мастера";
            return 0;
        }
        if (!proj_.statsFor(linkId).connected.load()) {
            err = "Канал запущен, но связи пока нет — команду послать некому";
            return 0;
        }
        ProtoCommandQueue& q = x->shared().cmds;
        int id = 0;
        {
            std::lock_guard qg(q.mtx);
            if (q.pending.size() >= 32) { err = "В очереди уже 32 команды — дождитесь их"; return 0; }
            ProtoCommand cc = c;
            cc.id = id = q.nextId++;
            cc.state = PCS_QUEUED;
            cc.result = "в очереди";
            q.pending.push_back(cc);
        }
        x->pokePolls();
        return id;
    }
    err = "Канал не запущен — запустите его и повторите";
    return 0;
}

bool Engine::commandStatus(int linkId, int id, ProtoCommand& out) {
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() != linkId) continue;
        ProtoCommandQueue& q = x->shared().cmds;
        std::lock_guard qg(q.mtx);
        for (const ProtoCommand& c : q.pending)
            if (c.id == id) { out = c; return true; }
        for (const ProtoCommand& c : q.recent)
            if (c.id == id) { out = c; return true; }
        return false;
    }
    return false;
}

bool Engine::triggerWrite(int writeId) {
    int linkId = 0;
    {
        std::lock_guard g(proj_.cfgMtx);
        const int idx = proj_.writeIndexById(writeId);
        if (idx < 0 || size_t(idx) >= proj_.writeStates.size()) return false;
        linkId = proj_.writes[size_t(idx)].linkId;
        proj_.writeStates[size_t(idx)]->trigger.store(true);
    }
    std::lock_guard g(mtx_);
    for (auto& x : workers_) {
        if (x->linkId() == linkId && x->running()) { x->pokePolls(); return true; }
    }
    return false;
}

}  // namespace mb
