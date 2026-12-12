// Протокол МЭК 60870-5-101 — обе роли, небалансная передача.
//
// Тот же прикладной уровень, что у 104 (те же ASDU, те же точки), но доставка
// совсем другая, и разница определяет всё поведение:
//
//   * у 104 есть соединение TCP, и станция шлёт изменения, когда захочет;
//   * у 101 линия последовательная и разделяемая. Говорить без спроса нельзя:
//     первичная станция (пункт управления) опрашивает, вторичная (прибор)
//     отвечает. Спорадические данные прибор копит у себя и отдаёт, когда его
//     спросят, — для этого и заведены два класса данных:
//         класс 1 — события: то, что изменилось;
//         класс 2 — циклические значения, текущая картина.
//     Прибор сообщает «у меня есть класс 1» битом ACD в любом своём ответе, и
//     пункт управления тут же запрашивает класс 1.
//
// Балансная передача (обе стороны первичные, двухпроводная выделенная линия)
// здесь НЕ реализована — только небалансная, которой пользуются почти везде.
// Сказать об этом прямо честнее, чем сделать наполовину.
#pragma once

#include "../core/protocol.h"
#include "../core/project.h"
#include "iec/asdu.h"
#include "iec/ft12.h"
#include "iec/command.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mb {

class Iec101Session : public IProtocolSession {
public:
    explicit Iec101Session(const SessionContext& ctx) : ctx_(ctx) {}
    void run(IChannel& ch) override;

private:
    // --- общее
    bool sendFrame(IChannel& ch, const uint8_t* p, int n, const std::string& note);
    bool sendFixed(IChannel& ch, uint8_t ctrl, const char* what);
    bool sendVariable(IChannel& ch, uint8_t ctrl, const iec::Asdu& a);
    bool sendSingleAck(IChannel& ch);
    // Ждать кадр не дольше времени ответа канала. false — не дождались.
    bool waitFrame(IChannel& ch, iec::Ft12Frame& f, uint32_t timeoutMs);
    void logFrame(uint8_t dir, const uint8_t* p, size_t n, const std::string& text,
                  uint16_t flags);
    void note(const char* text, uint16_t flags = 0);
    bool stop() const { return ctx_.host.shouldStop(); }

    // --- первичная станция (роль Master)
    void primaryLoop(IChannel& ch);
    bool resetLink(IChannel& ch);
    bool requestClass(IChannel& ch, uint8_t func, bool& gotData, bool& acd);
    bool sendUserData(IChannel& ch, const iec::Asdu& a);
    void requestInterrogation(IChannel& ch);

    // --- вторичная станция (роль Slave)
    void secondaryLoop(IChannel& ch);
    void onPrimaryFrame(IChannel& ch, const iec::Ft12Frame& f);
    void onAsdu(const iec::Asdu& a);          // разбирает и кладёт ответы в класс 1
    void pumpSpontaneous();                   // изменения точек — в класс 1
    bool haveClass1() const { return !class1_.empty(); }

    SlaveDevice* deviceFor(uint16_t commonAddress);
    void onMonitorData(const iec::Asdu& a);   // принятое пунктом управления

    SessionContext ctx_;
    // Команды из окна пункта управления и исполнение после подтверждённого
    // выбора — его посылаем уже в цикле, а не посреди запроса класса.
    iec::CommandRunner cmd_{ctx_.shared.cmds};
    iec::Asdu          cmdFollow_;
    bool               haveFollow_ = false;

    iec::Ft12Assembler asm_;
    iec::Params        aparams_;
    uint16_t           linkAddr_ = 1;
    int                addrSize_ = 1;

    // --- первичная
    bool     fcb_ = false;          // чередуется перед каждой посылкой с FCV=1
    bool     linkUp_ = false;
    uint64_t nextClass2Us_ = 0;
    uint64_t nextGiUs_ = 0;

    // --- вторичная
    bool     expectFcb_ = false;    // какой FCB ждём следующим
    bool     fcbValid_  = false;    // был ли уже кадр после сброса канала
    std::vector<uint8_t> lastReply_;   // что ответили в прошлый раз — для повтора
    std::vector<iec::Asdu> class1_;    // события, ждущие запроса
    std::vector<iec::Asdu> class2_;    // циклические значения
    uint64_t nextScanUs_ = 0;
};

class Iec101Protocol : public IProtocol {
public:
    const char* name() const override { return "МЭК 60870-5-101"; }
    ProtocolSessionPtr makeSession(const SessionContext& ctx) override {
        return ProtocolSessionPtr(new Iec101Session(ctx));
    }
};

}  // namespace mb
