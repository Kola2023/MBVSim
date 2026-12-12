// Протокол МЭК 60870-5-104 — обе роли на одной сессии.
//
// Роли в этом протоколе называются иначе, чем в Modbus, и разница не в словах:
//   * контролируемая станция (у нас роль Slave) — прибор. Она НЕ отвечает на
//     опрос: она сама шлёт изменения, как только они случились, а по общему
//     опросу отдаёт разом всю картину;
//   * контролирующая станция (роль Master) — пункт управления. Она подключается,
//     разрешает передачу, время от времени просит общий опрос и принимает то,
//     что ей шлют.
//
// Поэтому здесь нет ни определений опроса, ни таблицы регистров: данные —
// список точек устройства (`core/iecpoint.h`), а что кому отдавать, решает
// общий адрес ASDU и адрес объекта.
//
// Слои: `iec/asdu.*` — что сказано, `iec/apci.*` — как доставлено, этот файл —
// кто кого и когда спрашивает.
#pragma once

#include "../core/protocol.h"
#include "../core/project.h"
#include "iec/apci.h"
#include "iec/asdu.h"
#include "iec/command.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mb {

class Iec104Session : public IProtocolSession {
public:
    explicit Iec104Session(const SessionContext& ctx) : ctx_(ctx) {}
    void run(IChannel& ch) override;

private:
    // --- общий транспорт
    bool sendApdu(IChannel& ch, const uint8_t* p, int n, const char* note);
    bool sendU(IChannel& ch, uint8_t func);
    bool sendS(IChannel& ch);
    bool sendAsdu(IChannel& ch, const iec::Asdu& a);
    bool handleApdu(IChannel& ch, const iec::Apdu& ap);
    void ackIfNeeded(IChannel& ch, bool force);
    bool supervise(IChannel& ch);       // t1/t2/t3; false — связь пора рвать

    // --- разбор прикладного уровня
    void onAsdu(IChannel& ch, const iec::Asdu& a);
    void onCommand(IChannel& ch, const iec::Asdu& a);
    void onInterrogation(IChannel& ch, const iec::Asdu& a);
    void onMonitorData(const iec::Asdu& a);      // только у контролирующей станции

    // --- работа контролируемой станции
    void sendSpontaneous(IChannel& ch);
    void sendInterrogationData(IChannel& ch, uint16_t ca, uint8_t qoi);
    // --- работа контролирующей станции
    void requestInterrogation(IChannel& ch);
    void sendTimeSync(IChannel& ch);

    // Устройство, отвечающее за этот общий адрес. nullptr — такого нет.
    SlaveDevice* deviceFor(uint16_t commonAddress);
    // Ответ отказом с нужной причиной: тип неизвестен, адрес не тот и т. п.
    void replyNegative(IChannel& ch, const iec::Asdu& a, uint8_t cause);

    bool stop() const { return ctx_.host.shouldStop(); }
    void note(const char* text, uint16_t flags = 0);
    void logFrame(uint8_t dir, const uint8_t* p, size_t n, const std::string& text,
                  uint16_t flags);

    SessionContext ctx_;
    // Команды из окна пункта управления — одна за раз, с подтверждением.
    iec::CommandRunner cmd_{ctx_.shared.cmds};

    iec::ApduAssembler asm_;
    iec::Params        aparams_ = iec::Params::forT104();
    iec::T104Params    tp_;

    // Счётчики кадров. Пятнадцать бит: после 32767 идёт ноль.
    uint16_t ns_ = 0;          // сколько I-кадров передали
    uint16_t nr_ = 0;          // сколько I-кадров приняли
    uint16_t lastAckedByPeer_ = 0;   // N(R), пришедший от собеседника
    uint16_t lastAckSent_     = 0;   // какой N(R) мы подтвердили последним
    int      unackedRx_       = 0;   // принято с прошлого подтверждения

    bool     dataTransfer_ = false;  // прошёл ли STARTDT
    bool     startSent_    = false;
    bool     testSent_     = false;

    uint64_t lastTxUs_   = 0;
    uint64_t lastRxUs_   = 0;
    uint64_t firstUnackedTxUs_ = 0;  // 0 — неподтверждённых нет
    uint64_t lastAckDueUs_ = 0;      // когда пора послать S-кадр
    uint64_t nextInterrogationUs_ = 0;
    uint64_t nextTimeSyncUs_ = 0;
    uint64_t nextScanUs_ = 0;        // следующий обход точек на изменения
    bool     warnedForeignCa_ = false;
};

class Iec104Protocol : public IProtocol {
public:
    const char* name() const override { return "МЭК 60870-5-104"; }
    ProtocolSessionPtr makeSession(const SessionContext& ctx) override {
        return ProtocolSessionPtr(new Iec104Session(ctx));
    }
};

}  // namespace mb
