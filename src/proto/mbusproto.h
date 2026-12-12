// Протокол M-Bus (EN 13757-2/-3) — обе роли.
//
// Линия M-Bus — это всегда опрос: мастер спрашивает, прибор отвечает, сам
// прибор не говорит никогда. Отсюда и устройство сессии:
//
//   * Slave — эмуляция приборов учёта. Каждое устройство канала — прибор со
//     своим первичным адресом (Unit ID) и вторичным (заводской номер,
//     изготовитель, версия, среда). Отвечает на SND_NKE, REQ_UD2, REQ_UD1,
//     SND_UD с выбором по вторичному адресу (CI 52h), отправкой данных
//     (CI 51h) и сбросом (CI 50h). Длинный список записей режется на несколько
//     телеграмм с DIF 1Fh в конце — как у настоящих счётчиков.
//   * Master — опрос приборов: по первичному адресу или с выбором по
//     вторичному, с чтением всех телеграмм подряд, и поиск приборов на линии
//     (перебором вторичных адресов с подстановочными знаками или первичных).
//
// Кадры — FT1.2 с однооктетным адресом, их собирает и разбирает `iec/ft12.*`.
#pragma once

#include "../core/protocol.h"
#include "../core/project.h"
#include "iec/ft12.h"
#include "mbus/mbuscodec.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace mb {

class SlaveDevice;

class MbusSession : public IProtocolSession {
public:
    explicit MbusSession(const SessionContext& ctx) : ctx_(ctx) {}
    void run(IChannel& ch) override;

private:
    // Что сессия помнит о каждом приборе.
    struct DevState {
        // Slave
        bool     fcbValid = false;       // был ли REQ_UD2 после сброса
        bool     lastFcb  = false;
        size_t   part     = 0;           // какую телеграмму отдали последней
        bool     lastMore = false;       // была ли у неё отметка «будет ещё»
        uint8_t  access   = 0;
        bool     selected = false;       // выбран по вторичному адресу
        std::vector<uint8_t> lastSndUd;  // содержимое последней SND_UD — для повтора
        // Master
        bool     inited = false;
        bool     fcb    = false;
    };

    // --- общее
    bool sendRaw(IChannel& ch, const uint8_t* p, int n, const std::string& text);
    bool sendAck(IChannel& ch);
    bool sendShort(IChannel& ch, uint8_t c, uint8_t a, const std::string& text);
    bool sendLong(IChannel& ch, uint8_t c, uint8_t a, const std::vector<uint8_t>& ciData,
                  const std::string& text);
    // Ждать кадр. garbage — пришло что-то, что кадром не стало (столкновение
    // ответов на шине выглядит именно так).
    bool waitFrame(IChannel& ch, iec::Ft12Frame& f, uint32_t timeoutMs, bool* garbage = nullptr);
    void logFrame(uint8_t dir, const uint8_t* p, size_t n, const std::string& text,
                  uint16_t flags);
    void note(const std::string& text, uint16_t flags = 0);
    bool stop() const { return ctx_.host.shouldStop(); }
    std::vector<SlaveDevice*> linkDevices();
    DevState& state(const SlaveDevice& d);
    std::string frameText(const iec::Ft12Frame& f);

    // --- Slave
    void slaveLoop(IChannel& ch);
    void onMasterFrame(IChannel& ch, const iec::Ft12Frame& f);
    std::vector<SlaveDevice*> addressed(uint8_t a);
    void sendCollision(IChannel& ch);
    bool respond(IChannel& ch, SlaveDevice& d, bool repeat);
    void applyData(SlaveDevice& d, const uint8_t* p, size_t n);
    // Разбить записи прибора на телеграммы: в каждой — сколько влезает.
    bool buildParts(SlaveDevice& d, std::vector<std::vector<uint8_t>>& parts,
                    std::string& err);

    // --- Master
    void masterLoop(IChannel& ch);
    bool readDevice(IChannel& ch, SlaveDevice& d);
    // 0 — никто не ответил, 1 — ответ E5, 2 — столкновение.
    int  select(IChannel& ch, const mbus::Selection& s);
    // REQ_UD2 до конца всех телеграмм; out — все телеграммы подряд.
    int  requestData(IChannel& ch, uint8_t addr, DevState& st,
                     std::vector<mbus::Telegram>& out, std::string& why);
    bool snd_nke(IChannel& ch, uint8_t addr, bool& garbage);
    void store(SlaveDevice& d, const std::vector<mbus::Telegram>& ts);
    void markStale(SlaveDevice& d);
    void runScan(IChannel& ch, int mode);
    void scanSecondary(IChannel& ch, std::string mask, int pos, int depth);
    void scanPrimary(IChannel& ch);
    void scanProgress(const std::string& text);
    void scanFound(const MbusFound& f);
    bool scanCancelled();
    // Команды из окна мастера: запись значения, смена адреса, сбросы.
    bool haveCommands();
    void serviceCommands(IChannel& ch);
    void runCommand(IChannel& ch, const ProtoCommand& c);

    SessionContext ctx_;
    iec::Ft12Assembler asm_;
    std::map<int, DevState> st_;
    std::vector<uint8_t> lastReply_;    // что ушло последним — для монитора
    DevState masterBus_;                // FCB для обращений к адресу 253
    uint8_t  lastRspAddr_ = 0;          // поле A последнего RSP_UD
};

class MbusProtocol : public IProtocol {
public:
    const char* name() const override { return "M-Bus"; }
    ProtocolSessionPtr makeSession(const SessionContext& ctx) override {
        return ProtocolSessionPtr(new MbusSession(ctx));
    }
};

}  // namespace mb
