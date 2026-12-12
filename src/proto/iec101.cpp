#include "iec101.h"

#include "../core/datamodel.h"
#include "../core/traffic.h"
#include "iec/collect.h"

#include <cstdio>
#include <cstring>

namespace mb {

namespace {
inline uint64_t msUs(uint32_t ms) { return uint64_t(ms) * 1000ull; }
}  // namespace

// ============================================================== Служебное ====
void Iec101Session::note(const char* text, uint16_t flags) {
    ctx_.log.addNote(ctx_.cfg.id, (flags & TF_LINK_ERROR) ? DIR_ERR : DIR_INFO, text, flags);
}

void Iec101Session::logFrame(uint8_t dir, const uint8_t* p, size_t n,
                             const std::string& text, uint16_t flags) {
    ctx_.log.add(ctx_.cfg.id, dir, ctx_.cfg.mode, ctx_.cfg.role, p, n,
                 uint16_t(flags | TF_IEC), 0, 0, 0, text.c_str());
}

bool Iec101Session::sendFrame(IChannel& ch, const uint8_t* p, int n, const std::string& text) {
    if (n <= 0) return false;
    if (ch.write(p, n) < 0) {
        note("Не удалось передать кадр", TF_LINK_ERROR);
        return false;
    }
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    logFrame(DIR_TX, p, size_t(n), text, 0);
    if (ctx_.cfg.interFrameDelayMs) ctx_.host.sleepMs(ctx_.cfg.interFrameDelayMs);
    return true;
}

bool Iec101Session::sendFixed(IChannel& ch, uint8_t ctrl, const char* what) {
    uint8_t b[8];
    const int n = iec::ft12BuildFixed(ctrl, linkAddr_, addrSize_, b, sizeof(b));
    if (n < 0) return false;
    lastReply_.assign(b, b + n);
    return sendFrame(ch, b, n, what ? what : iec::ft12FuncName(ctrl));
}

bool Iec101Session::sendSingleAck(IChannel& ch) {
    uint8_t b[2];
    const int n = iec::ft12BuildSingle(b, sizeof(b));
    lastReply_.assign(b, b + n);
    return sendFrame(ch, b, n, "E5 — подтверждение");
}

bool Iec101Session::sendVariable(IChannel& ch, uint8_t ctrl, const iec::Asdu& a) {
    uint8_t body[iec::kMaxAsdu];
    std::string err;
    const int len = iec::build(a, aparams_, body, sizeof(body), err);
    if (len < 0) {
        note(("Не удалось собрать ASDU: " + err).c_str(), TF_LEN_ERROR);
        return false;
    }
    uint8_t frame[280];
    const int n = iec::ft12BuildVariable(ctrl, linkAddr_, addrSize_, body, size_t(len),
                                         frame, sizeof(frame));
    if (n < 0) { note("ASDU не влезает в кадр FT1.2", TF_LEN_ERROR); return false; }
    lastReply_.assign(frame, frame + n);

    iec::Ft12Frame hdr;
    hdr.kind = iec::Ft12Frame::K_VARIABLE;
    hdr.ctrl = ctrl;
    hdr.prm  = (ctrl & iec::FT_PRM) != 0;
    hdr.func = uint8_t(ctrl & iec::FT_FUNC);
    hdr.fcb  = hdr.prm && (ctrl & iec::FT_FCB);
    hdr.fcv  = hdr.prm && (ctrl & iec::FT_FCV);
    hdr.acd  = !hdr.prm && (ctrl & iec::FT_ACD);
    hdr.address = linkAddr_;
    return sendFrame(ch, frame, n, iec::ft12Describe(hdr) + ": " + iec::describe(a));
}

// Ждём кадр. Мусор и непрошедшие проверку кадры не рвут связь: на линии это
// обычное дело, и о каждом таком случае мы просто пишем в монитор.
bool Iec101Session::waitFrame(IChannel& ch, iec::Ft12Frame& f, uint32_t timeoutMs) {
    const uint64_t deadline = nowMicros() + msUs(timeoutMs);
    uint8_t buf[512];
    for (;;) {
        std::string n;
        if (asm_.next(f, n)) {
            if (!n.empty()) note(n.c_str(), TF_CRC_ERROR);
            ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);
            const uint8_t* raw = f.asdu;
            logFrame(DIR_RX, f.kind == iec::Ft12Frame::K_VARIABLE ? raw : nullptr,
                     f.kind == iec::Ft12Frame::K_VARIABLE ? f.asduLen : 0,
                     iec::ft12Describe(f), 0);
            return true;
        }
        if (!n.empty()) {
            note(n.c_str(), TF_CRC_ERROR);
            ctx_.stats.errCrc.fetch_add(1);
        }
        if (stop() || !ch.alive()) return false;
        const uint64_t now = nowMicros();
        if (now >= deadline) return false;
        const int left = int((deadline - now) / 1000) + 1;
        const int got = ch.read(buf, int(sizeof(buf)), left > 50 ? 50 : left);
        if (got == CH_CANCEL) return false;
        if (got == CH_ERROR) {
            if (ch.errorIsFatal()) return false;
            continue;
        }
        if (got > 0) asm_.push(buf, size_t(got));
    }
}

SlaveDevice* Iec101Session::deviceFor(uint16_t commonAddress) {
    for (auto& d : ctx_.proj.devices) {
        if (!d->enabled) continue;
        if (d->linkId != -1 && d->linkId != ctx_.cfg.id) continue;
        if (d->iecCommonAddress == commonAddress) return d.get();
    }
    return nullptr;
}

// ================================================= Первичная станция =========
// Сброс канального уровня — первое, что делает пункт управления. Без него
// прибор не знает, с какого FCB начинать, и на первый же запрос ответит
// повтором прошлого ответа.
bool Iec101Session::resetLink(IChannel& ch) {
    const int tries = (ctx_.cfg.retries > 0 ? ctx_.cfg.retries : 0) + 1;
    for (int i = 0; i < tries && !stop() && ch.alive(); ++i) {
        const uint8_t c = iec::ft12CtrlPrimary(iec::PF_RESET_LINK, false, false);
        if (!sendFixed(ch, c, "первичная: сброс канала")) return false;
        iec::Ft12Frame f;
        if (waitFrame(ch, f, ctx_.cfg.responseTimeoutMs)) {
            if (f.kind == iec::Ft12Frame::K_SINGLE ||
                (!f.prm && f.func == iec::SF_ACK)) {
                fcb_ = false;          // следующий кадр с FCV=1 пойдёт с FCB=1
                linkUp_ = true;
                note("Канальный уровень сброшен, связь установлена");
                return true;
            }
        }
        ctx_.stats.errTimeout.fetch_add(1);
    }
    note("Станция не ответила на сброс канала", TF_TIMEOUT | TF_LINK_ERROR);
    linkUp_ = false;
    return false;
}

// Запрос класса 1 или 2. gotData — пришли данные, acd — у станции есть ещё
// события класса 1.
bool Iec101Session::requestClass(IChannel& ch, uint8_t func, bool& gotData, bool& acd) {
    gotData = false;
    acd = false;
    const int tries = (ctx_.cfg.retries > 0 ? ctx_.cfg.retries : 0) + 1;
    for (int i = 0; i < tries && !stop() && ch.alive(); ++i) {
        fcb_ = !fcb_;
        const uint8_t c = iec::ft12CtrlPrimary(func, fcb_, true);
        if (!sendFixed(ch, c, func == iec::PF_REQ_CLASS1 ? "первичная: запрос класса 1"
                                                         : "первичная: запрос класса 2"))
            return false;

        iec::Ft12Frame f;
        if (!waitFrame(ch, f, ctx_.cfg.responseTimeoutMs)) {
            ctx_.stats.errTimeout.fetch_add(1);
            // Повтор идёт с ТЕМ ЖЕ FCB: иначе станция примет повтор за новый
            // запрос и отдаст следующую порцию, потеряв предыдущую.
            fcb_ = !fcb_;
            continue;
        }
        acd = f.acd;
        if (f.kind == iec::Ft12Frame::K_VARIABLE && f.func == iec::SF_USER_DATA) {
            iec::Asdu a;
            std::string err;
            if (iec::parse(f.asdu, f.asduLen, aparams_, a, err)) {
                if (iec::typeIsCommand(a.type)) {
                    bool h = false;
                    iec::Asdu next;
                    if (cmd_.onReply(a, next, h, nowMicros()) && h) {
                        cmdFollow_ = next;
                        haveFollow_ = true;
                    }
                } else {
                    onMonitorData(a);
                }
                gotData = true;
            } else {
                note(("ASDU не разобран: " + err).c_str(), TF_LEN_ERROR);
                ctx_.stats.errOther.fetch_add(1);
            }
        }
        return true;
    }
    linkUp_ = false;
    return false;
}

bool Iec101Session::sendUserData(IChannel& ch, const iec::Asdu& a) {
    const int tries = (ctx_.cfg.retries > 0 ? ctx_.cfg.retries : 0) + 1;
    for (int i = 0; i < tries && !stop() && ch.alive(); ++i) {
        fcb_ = !fcb_;
        const uint8_t c = iec::ft12CtrlPrimary(iec::PF_USER_DATA_CONF, fcb_, true);
        if (!sendVariable(ch, c, a)) return false;
        iec::Ft12Frame f;
        if (waitFrame(ch, f, ctx_.cfg.responseTimeoutMs)) {
            if (f.kind == iec::Ft12Frame::K_SINGLE || (!f.prm && f.func == iec::SF_ACK))
                return true;
            if (!f.prm && f.func == iec::SF_NACK) {
                note("Станция отказала: занята", TF_EXCEPTION);
                return false;
            }
        }
        ctx_.stats.errTimeout.fetch_add(1);
        fcb_ = !fcb_;      // повтор с тем же FCB
    }
    linkUp_ = false;
    return false;
}

void Iec101Session::requestInterrogation(IChannel& ch) {
    iec::Asdu a;
    a.type          = iec::C_IC_NA_1;
    a.cause         = iec::COT_ACTIVATION;
    a.originator    = ctx_.cfg.iec.originator;
    a.commonAddress = ctx_.cfg.iec.commonAddress;
    iec::Object o;
    o.ioa       = 0;
    o.qualifier = 20;          // опросить всё
    a.objects.push_back(o);
    if (sendUserData(ch, a)) note("Запрошен общий опрос");
}

void Iec101Session::onMonitorData(const iec::Asdu& a) {
    if (a.type > 44) return;          // подтверждения команд данными не являются
    SlaveDevice* d = deviceFor(a.commonAddress);
    if (!d) {
        for (auto& dev : ctx_.proj.devices) {
            if (!dev->enabled) continue;
            if (dev->linkId != -1 && dev->linkId != ctx_.cfg.id) continue;
            d = dev.get();
            break;
        }
        if (!d) return;
    }

    std::lock_guard g(d->mtx);
    for (const iec::Object& o : a.objects) {
        IecPoint* p = d->iecPoints.find(o.ioa);
        if (!p) {
            IecPoint np;
            np.ioa  = o.ioa;
            np.type = a.type;
            d->iecPoints.set(np);
            p = d->iecPoints.find(o.ioa);
            ++d->defineSeq;
        }
        if (!p) continue;
        p->value      = o.value;
        p->quality    = o.quality;
        p->timeUs     = o.time.valid ? o.time.toUnixMicros() : nowWallMicros();
        p->timeSource = o.time.valid ? TS_DEVICE : TS_LOCAL;
        p->lastSent   = o.value;
        p->lastQuality = o.quality;
        if (p->bind.enabled) {
            std::string err;
            IecPoint tmp = *p;
            tmp.acceptCommands = true;      // это приём данных, а не команда извне
            iecWriteValue(*d, tmp, o.value, err);
        }
    }
}

void Iec101Session::primaryLoop(IChannel& ch) {
    nextGiUs_ = 0;
    while (!stop() && ch.alive()) {
        if (!linkUp_) {
            if (!resetLink(ch)) {
                // Пауза перед новой попыткой — чтобы не забивать линию.
                ctx_.host.sleepMs(ctx_.cfg.reconnectMs ? ctx_.cfg.reconnectMs : 3000);
                continue;
            }
            requestInterrogation(ch);
            nextGiUs_ = ctx_.cfg.iec.interrogationMs
                            ? nowMicros() + msUs(ctx_.cfg.iec.interrogationMs) : 0;
        }

        const uint64_t now = nowMicros();
        if (nextGiUs_ && now >= nextGiUs_) {
            requestInterrogation(ch);
            nextGiUs_ = now + msUs(ctx_.cfg.iec.interrogationMs);
            continue;
        }

        bool gotData = false, acd = false;
        if (!requestClass(ch, iec::PF_REQ_CLASS2, gotData, acd)) continue;

        // Пока станция говорит «у меня есть события» — забираем класс 1.
        int guard = 64;      // на случай прибора, который держит ACD всегда
        while (acd && guard-- > 0 && !stop() && ch.alive()) {
            bool d1 = false;
            if (!requestClass(ch, iec::PF_REQ_CLASS1, d1, acd)) break;
            if (!d1) break;
        }

        // Команда из окна: исполнение после выбора — первым, новая — если
        // прошлая закончена.
        if (haveFollow_) {
            haveFollow_ = false;
            sendUserData(ch, cmdFollow_);
            continue;                  // сразу спросить подтверждение
        }
        if (!cmd_.busy()) {
            iec::Asdu ca;
            if (cmd_.next(ca, ctx_.cfg.iec.originator, nowMicros())) {
                sendUserData(ch, ca);
                continue;
            }
        }
        if (cmd_.tick(nowMicros()))
            note("Команда осталась без подтверждения станции", TF_TIMEOUT);

        // Пока ждём подтверждения команды, спрашиваем чаще: ответ придёт
        // классом 1, и незачем ждать его целую паузу опроса.
        const uint32_t pause = cmd_.busy() ? 100u
                               : (ctx_.cfg.iec.class2PollMs ? ctx_.cfg.iec.class2PollMs : 1000);
        ctx_.host.sleepMs(pause);
    }
}

// ================================================= Вторичная станция =========
void Iec101Session::onAsdu(const iec::Asdu& a) {
    SlaveDevice* d = deviceFor(a.commonAddress);

    auto reply = [&](uint8_t cause, bool negative) {
        iec::Asdu r = a;
        r.cause    = cause;
        r.negative = negative;
        class1_.push_back(r);
    };

    if (!d) { reply(iec::COT_UNKNOWN_CA, true); return; }

    if (a.type == iec::C_IC_NA_1) {
        const uint8_t qoi = a.objects.empty() ? uint8_t(20) : a.objects[0].qualifier;
        const int group = (qoi >= 21 && qoi <= 36) ? (qoi - 20) : 0;
        const uint8_t cot = uint8_t(qoi >= 20 && qoi <= 36 ? qoi : 20);
        reply(iec::COT_ACT_CON, false);
        iec::collectAll(*d, aparams_, a.commonAddress, ctx_.cfg.iec.originator,
                        cot, group, class1_);
        reply(iec::COT_ACT_TERM, false);
        return;
    }

    if (a.type == iec::C_CS_NA_1) {
        if (!a.objects.empty() && a.objects[0].time.valid)
            note(("Синхронизация времени: " + a.objects[0].time.text()).c_str());
        reply(iec::COT_ACT_CON, false);
        return;
    }

    if (iec::typeIsCommand(a.type)) {
        if (a.objects.empty()) { reply(iec::COT_UNKNOWN_IOA, true); return; }
        const iec::Object& o = a.objects[0];
        bool ok = false;
        std::string err;
        {
            std::lock_guard g(d->mtx);
            IecPoint* p = d->iecPoints.find(o.ioa);
            if (!p)            err = "адреса нет в списке точек";
            else if (o.select) { ok = p->acceptCommands; if (!ok) err = "точка только для чтения"; }
            else               ok = iecWriteValue(*d, *p, o.value, err);
        }
        reply(iec::COT_ACT_CON, !ok);
        if (!ok) {
            char b[192];
            std::snprintf(b, sizeof(b), "Команда на IOA %u отклонена: %s",
                          unsigned(o.ioa), err.c_str());
            note(b, TF_EXCEPTION);
            return;
        }
        if (!o.select) reply(iec::COT_ACT_TERM, false);
        pumpSpontaneous();    // новое состояние — сразу в очередь событий
        return;
    }

    reply(iec::COT_UNKNOWN_TYPE, true);
}

void Iec101Session::pumpSpontaneous() {
    for (auto& dev : ctx_.proj.devices) {
        if (!dev->enabled) continue;
        if (dev->linkId != -1 && dev->linkId != ctx_.cfg.id) continue;
        iec::collectChanged(*dev, aparams_, dev->iecCommonAddress,
                            ctx_.cfg.iec.originator, class1_);
    }
}

void Iec101Session::onPrimaryFrame(IChannel& ch, const iec::Ft12Frame& f) {
    // Чужой адрес — не наше дело. Линия разделяемая, и на ней живут другие
    // приборы; отвечать за них нельзя.
    if (addrSize_ > 0 && f.address != linkAddr_) {
        ctx_.stats.ignored.fetch_add(1);
        return;
    }

    // Повтор запроса: тот же FCB. Стандарт требует повторить прошлый ответ, а
    // не выдать следующую порцию, — иначе при потере ответа данные пропадают.
    if (f.fcv && fcbValid_ && f.fcb == expectFcb_ && !lastReply_.empty()) {
        note("Повтор запроса — повторяем прошлый ответ", TF_RETRY);
        sendFrame(ch, lastReply_.data(), int(lastReply_.size()), "повтор ответа");
        return;
    }
    if (f.fcv) { expectFcb_ = f.fcb; fcbValid_ = true; }

    const bool acd = haveClass1();

    switch (f.func) {
        case iec::PF_RESET_LINK:
        case iec::PF_RESET_USER:
            fcbValid_ = false;
            lastReply_.clear();
            sendFixed(ch, iec::ft12CtrlSecondary(iec::SF_ACK, acd, false),
                      "вторичная: подтверждение сброса");
            return;

        case iec::PF_TEST_LINK:
            sendFixed(ch, iec::ft12CtrlSecondary(iec::SF_ACK, acd, false),
                      "вторичная: подтверждение");
            return;

        case iec::PF_REQ_STATUS:
            sendFixed(ch, iec::ft12CtrlSecondary(iec::SF_STATUS, acd, false),
                      "вторичная: состояние канала");
            return;

        case iec::PF_USER_DATA_CONF:
        case iec::PF_USER_DATA_NOCONF: {
            if (f.kind == iec::Ft12Frame::K_VARIABLE) {
                iec::Asdu a;
                std::string err;
                if (iec::parse(f.asdu, f.asduLen, aparams_, a, err)) onAsdu(a);
                else {
                    note(("ASDU не разобран: " + err).c_str(), TF_LEN_ERROR);
                    ctx_.stats.errOther.fetch_add(1);
                }
            }
            if (f.func == iec::PF_USER_DATA_CONF)
                sendFixed(ch, iec::ft12CtrlSecondary(iec::SF_ACK, haveClass1(), false),
                          "вторичная: подтверждение");
            return;
        }

        case iec::PF_REQ_CLASS1: {
            if (class1_.empty()) {
                sendFixed(ch, iec::ft12CtrlSecondary(iec::SF_NO_DATA, false, false),
                          "вторичная: событий нет");
                return;
            }
            const iec::Asdu a = class1_.front();
            class1_.erase(class1_.begin());
            sendVariable(ch, iec::ft12CtrlSecondary(iec::SF_USER_DATA, haveClass1(), false), a);
            return;
        }

        case iec::PF_REQ_CLASS2: {
            if (!class2_.empty()) {
                const iec::Asdu a = class2_.front();
                class2_.erase(class2_.begin());
                sendVariable(ch, iec::ft12CtrlSecondary(iec::SF_USER_DATA, haveClass1(), false), a);
                return;
            }
            // Класса 2 нет. Отвечаем «данных нет», но поднимаем ACD, если есть
            // события: так пункт управления узнает, что пора спросить класс 1.
            sendFixed(ch, iec::ft12CtrlSecondary(iec::SF_NO_DATA, acd, false),
                      acd ? "вторичная: класса 2 нет, есть события"
                          : "вторичная: данных нет");
            return;
        }

        default:
            sendFixed(ch, iec::ft12CtrlSecondary(iec::SF_LINK_NO_FUNC, acd, false),
                      "вторичная: функция не реализована");
            return;
    }
}

void Iec101Session::secondaryLoop(IChannel& ch) {
    while (!stop() && ch.alive()) {
        // Копим события: их спросят, когда спросят. Обход не чаще, чем нужно, —
        // список точек может быть длинным.
        const uint64_t now = nowMicros();
        if (now >= nextScanUs_) {
            nextScanUs_ = now + 200000;      // 200 мс
            pumpSpontaneous();
            // Очередь не должна расти бесконечно, если пункт управления молчит:
            // прибор с переполненной очередью обязан сказать об этом битом DFC,
            // а пока просто не копим лишнего.
            if (class1_.size() > 512) {
                class1_.erase(class1_.begin(), class1_.begin() + 256);
                note("Очередь событий переполнена, старые события отброшены",
                     TF_IGNORED);
            }
        }

        iec::Ft12Frame f;
        if (!waitFrame(ch, f, 200)) continue;
        if (f.kind == iec::Ft12Frame::K_SINGLE) continue;   // не к нам
        if (!f.prm) continue;                               // говорит другая вторичная
        onPrimaryFrame(ch, f);
    }
}

// ==================================================================== Цикл ===
void Iec101Session::run(IChannel& ch) {
    aparams_.cotSize = ctx_.cfg.iec.cotSize;
    aparams_.caSize  = ctx_.cfg.iec.caSize;
    aparams_.ioaSize = ctx_.cfg.iec.ioaSize;
    if (!aparams_.valid()) {
        note("Размеры полей ASDU заданы неверно — взяты 2/2/3, как у 104", TF_LINK_ERROR);
        aparams_ = iec::Params::forT104();
    }
    linkAddr_ = ctx_.cfg.iec.linkAddress;
    addrSize_ = ctx_.cfg.iec.linkAddrSize;
    if (addrSize_ < 0 || addrSize_ > 2) addrSize_ = 1;
    asm_.setAddressSize(addrSize_);
    asm_.reset();

    fcb_ = false;
    linkUp_ = false;
    expectFcb_ = false;
    fcbValid_ = false;
    lastReply_.clear();
    class1_.clear();
    class2_.clear();
    nextScanUs_ = 0;

    if (ctx_.cfg.role == ROLE_MASTER) {
        primaryLoop(ch);
        cmd_.abort("связь прервалась — команда не доставлена");
    } else {
        secondaryLoop(ch);
    }
}

}  // namespace mb
