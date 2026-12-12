// Движки обмена. На каждый канал связи создаётся свой рабочий поток. Сам поток
// не знает ни среды, ни протокола: среду ему выдаёт источник каналов
// (channel.h), а разговор ведёт сессия протокола (protocol.h). Его дело —
// связать одно с другим, вести статистику и обслуживать очередь ручных записей.
// Для TCP-сервера на каждое входящее соединение поднимается отдельная сессия.
#pragma once

#include "channel.h"
#include "project.h"
#include "protocol.h"

#include <condition_variable>
#include <deque>
#include <memory>
#include <thread>

namespace mb {

class LinkWorker : public ISessionHost {
public:
    LinkWorker(Project& proj, const LinkConfig& cfg);
    ~LinkWorker() override;

    bool start(std::string& err);
    void stop();
    bool running() const { return running_.load(); }

    int  linkId() const { return cfg_.id; }
    const LinkConfig& config() const { return cfg_; }
    void updateConfig(const LinkConfig& c) { cfg_ = c; }

    void queueWrite(const std::shared_ptr<WriteRequest>& w);
    void pokePolls();                       // разбудить цикл опроса
    LinkSharedState& shared() { return shared_; }

    // --- ISessionHost: то, что сессия протокола просит у рабочего потока
    bool shouldStop() const override { return stop_.load(std::memory_order_relaxed); }
    void sleepMs(uint32_t ms) override;
    std::shared_ptr<WriteRequest> takeQueuedWrite() override;
    void waitForWork(uint64_t waitUs) override;

private:
    void threadMain();
    // Один цикл на все виды связи: берёт у источника очередной канал и ведёт
    // по нему сессию. COM-порт, TCP-клиент и TCP-сервер отличаются только
    // источником, поэтому отдельных циклов на каждый вид больше нет.
    void runChannels(IChannelSource& src);
    void runSession(IChannel& ch);

    Project&    proj_;
    LinkConfig  cfg_;
    LinkStats&  st_;
    TrafficLog& log_;

    std::atomic<bool> stop_{false};
    std::atomic<bool> running_{false};
    std::thread       th_;

    std::mutex              qMtx_;
    std::condition_variable qCv_;
    std::deque<std::shared_ptr<WriteRequest>> queue_;

    ProtocolPtr     proto_;    // протокол канала; сессии создаёт он
    LinkSharedState shared_;   // общее состояние всех сессий канала

    // Сколько клиентских сессий TCP-сервера сейчас живо.
    std::atomic<int> clientCount_{0};
};

// ------------------------------------------------------------------ Engine --
class Engine {
public:
    explicit Engine(Project& proj);
    ~Engine();

    bool startLink(int linkId, std::string& err);
    void stopLink(int linkId);
    bool linkRunning(int linkId) const;

    void startAll();
    void stopAll();
    bool anyRunning() const;

    // Перечитать конфигурацию канала без перезапуска (имя, тайм-ауты и т. п.).
    void refreshConfig(int linkId);

    // Поставить ручную запись в очередь канала. false — канал не запущен.
    bool queueWrite(int linkId, const std::shared_ptr<WriteRequest>& w);

    // Разово отправить определение записи. false — канал не запущен.
    bool triggerWrite(int writeId);

    // Разбудить цикл канала: поставленные флаги выполнятся сразу, а не по
    // истечении сна. false — канал не запущен.
    bool pokeLink(int linkId);

    // Поиск приборов M-Bus на работающем канале мастера. Сам поиск ведёт
    // сессия; здесь — только просьба начать, прервать и снимок хода.
    struct MbusScanSnapshot {
        bool running = false;
        bool done    = false;
        std::string progress;
        std::vector<MbusFound> found;
    };
    bool mbusScanStart(int linkId, int mode, std::string& err);
    bool mbusScanCancel(int linkId);
    bool mbusScanSnapshot(int linkId, MbusScanSnapshot& out);

    // Поиск приборов BACnet (Who-Is в диапазоне номеров) — так же.
    struct BacScanSnapshot {
        bool running = false;
        bool done    = false;
        std::string progress;
        std::vector<BacFound> found;
    };
    bool bacScanStart(int linkId, uint32_t low, uint32_t high, std::string& err);
    bool bacScanCancel(int linkId);
    bool bacScanSnapshot(int linkId, BacScanSnapshot& out);

    // Поиск приборов EtherNet/IP (ListIdentity по UDP) — так же. target —
    // адрес или широковещательный; пусто — взять из настроек канала.
    struct EipScanSnapshot {
        bool running = false;
        bool done    = false;
        std::string progress;
        std::vector<EipFound> found;
    };
    bool eipScanStart(int linkId, const std::string& target, std::string& err);
    bool eipScanCancel(int linkId);
    bool eipScanSnapshot(int linkId, EipScanSnapshot& out);

    // Команда из окна мастера. Возвращает номер команды, 0 — не поставлена
    // (err объясняет). Итог — commandStatus(): сессия отчитывается сама.
    int  queueCommand(int linkId, const ProtoCommand& c, std::string& err);
    bool commandStatus(int linkId, int id, ProtoCommand& out);

    void setSimulationEnabled(bool on) { simOn_.store(on); }
    bool simulationEnabled() const { return simOn_.load(); }

private:
    void simLoop();

    Project& proj_;
    std::vector<std::unique_ptr<LinkWorker>> workers_;
    mutable std::mutex mtx_;

    std::thread       simThread_;
    std::atomic<bool> simStop_{false};
    std::atomic<bool> simOn_{true};
};

}  // namespace mb
