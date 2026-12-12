// Протокол Modbus: RTU, ASCII и Modbus TCP. Режимы отличаются только
// обрамлением кадра, которым занимается FrameAssembler, поэтому сессия одна на
// все три, а режим берётся из настроек канала.
#pragma once

#include "../core/project.h"
#include "../core/protocol.h"

namespace mb {

class ModbusSession : public IProtocolSession {
public:
    explicit ModbusSession(const SessionContext& ctx) : ctx_(ctx) {}

    void run(IChannel& ch) override;

private:
    // --- Роль slave: отвечаем от имени эмулируемых устройств
    void slaveLoop(IChannel& ch);
    // Канал сообщений (Modbus Plus): кадр уже собран драйвером, обрамления нет.
    void slaveMessageLoop(IChannel& ch);
    void handleFrame(IChannel& ch, const Frame& f);

    // --- Роль master: выполняем определения опроса и записи
    void masterLoop(IChannel& ch);
    // Один обмен «запрос — ответ». true — ответ получен (возможно, исключение).
    bool transact(IChannel& ch, uint8_t unit, const PduBuf& pdu,
                  uint8_t* respPdu, uint16_t& respLen, uint32_t& rttUs,
                  std::string& err, uint8_t& exc);
    // То же по каналу сообщений: без обрамления и без досборки потока.
    bool transactMessage(IChannel& ch, uint8_t unit, const PduBuf& pdu,
                         uint8_t* respPdu, uint16_t& respLen, uint32_t& rttUs,
                         std::string& err, uint8_t& exc);

    static bool buildPollPdu(const PollDef& p, PduBuf& out);
    static bool buildWritePdu(const WriteRequest& w, PduBuf& out);
    static void applyPollResult(PollState& ps, const PollDef& p, const uint8_t* pdu,
                                uint16_t len, const PduBuf& reqPdu, uint32_t rttUs);
    // Определение записи -> разовый запрос; сюда же переносится маска и FC23.
    static void writeDefToRequest(const WriteDef& d, WriteRequest& out);
    // Следующее назревшее определение записи на этом канале.
    bool takeDueWrite(WriteDef& out, std::shared_ptr<WriteState>& state, uint64_t& waitUs);
    // Пометить опросы канала как потерявшие связь — при закрытии линии.
    void markPollsDisconnected();
    // Поставить однократные определения («общий опрос») в очередь: при
    // подключении канала их надо выполнить один раз.
    void queueInterrogation();

    // --- Журнал событий
    void noteMasterWriteEvent(int deviceId, const WriteMark& m, uint16_t value);
    void noteLinkEvent(bool up, const char* why);
    // Причина конца сессии и её объявление в мониторе и журнале событий.
    std::string closeReason(IChannel& s) const;
    void        noteLinkClosed(IChannel& s);
    // Изменения значений после удачного опроса — только если определение
    // помечено «следить за изменениями».
    void noteValueChanges(const PollDef& p, const PollState& ps,
                          const std::vector<uint16_t>& oldRegs,
                          const std::vector<uint8_t>& oldBits);

    // Чем закончился последний неудавшийся transact: от этого зависит и
    // качество значения («нет ответа» — не то же, что «испорченный кадр»), и
    // то, в какой счётчик попадёт отказ.
    enum FailKind { FAIL_NONE = 0, FAIL_TIMEOUT, FAIL_FRAME, FAIL_LINK };
    FailKind failKind_ = FAIL_NONE;
    // Последний запрос ушёл широковещательно: ответа не было и не будет.
    bool     broadcastSent_ = false;
    // Подтверждение записи должно повторять запрос: чужой или искажённый
    // ответ с верной контрольной суммой — не «записано».
    bool writeAcknowledged(const PduBuf& reqPdu, const uint8_t* resp, uint16_t respLen,
                           std::string& why) const;

    bool     stop() const { return ctx_.host.shouldStop(); }
    void     sleepMs(uint32_t ms) { ctx_.host.sleepMs(ms); }
    uint32_t rnd();

    SessionContext ctx_;
};

class ModbusProtocol : public IProtocol {
public:
    const char* name() const override { return "Modbus"; }
    ProtocolSessionPtr makeSession(const SessionContext& ctx) override {
        return ProtocolSessionPtr(new ModbusSession(ctx));
    }
};

// Фабрика makeProtocol объявлена в core/protocol.h, а сделана в modbus.cpp:
// это единственное место, знающее, на каком протоколе говорит канал.

}  // namespace mb
