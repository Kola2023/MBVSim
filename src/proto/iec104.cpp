#include "iec104.h"

#include "../core/datamodel.h"
#include "iec/collect.h"
#include "../core/traffic.h"

#include <cstdio>
#include <cstring>

namespace mb {

namespace {
// Счётчики кадров пятнадцатибитные: после 32767 идёт ноль. Отдельная функция
// нужна затем, чтобы это правило лежало в одном месте, а не в шести.
inline uint16_t nextSeq(uint16_t v) { return uint16_t((v + 1) & 0x7FFF); }

// Сколько кадров прошло между двумя счётчиками с учётом переполнения.
inline uint16_t seqDiff(uint16_t a, uint16_t b) { return uint16_t((a - b) & 0x7FFF); }

inline uint64_t secUs(uint32_t s) { return uint64_t(s) * 1000000ull; }
}  // namespace

// ============================================================ Служебное =====
void Iec104Session::note(const char* text, uint16_t flags) {
    ctx_.log.addNote(ctx_.cfg.id, (flags & TF_LINK_ERROR) ? DIR_ERR : DIR_INFO, text, flags);
}

void Iec104Session::logFrame(uint8_t dir, const uint8_t* p, size_t n,
                             const std::string& text, uint16_t flags) {
    ctx_.log.add(ctx_.cfg.id, dir, ctx_.cfg.mode, ctx_.cfg.role, p, n,
                 uint16_t(flags | TF_IEC), 0, 0, 0, text.c_str());
}

bool Iec104Session::sendApdu(IChannel& ch, const uint8_t* p, int n, const char* note_) {
    if (n <= 0) return false;
    if (ch.write(p, n) < 0) {
        note("Не удалось передать кадр", TF_LINK_ERROR);
        return false;
    }
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    lastTxUs_ = nowMicros();
    logFrame(DIR_TX, p, size_t(n), note_ ? note_ : "", 0);
    return true;
}

bool Iec104Session::sendU(IChannel& ch, uint8_t func) {
    uint8_t b[8];
    const int n = iec::buildU(func, b, sizeof(b));
    std::string t = std::string("U ") + iec::ufuncName(func);
    return sendApdu(ch, b, n, t.c_str());
}

bool Iec104Session::sendS(IChannel& ch) {
    uint8_t b[8];
    const int n = iec::buildS(nr_, b, sizeof(b));
    char t[48];
    std::snprintf(t, sizeof(t), "S N(R)=%u", unsigned(nr_));
    if (!sendApdu(ch, b, n, t)) return false;
    lastAckSent_  = nr_;
    unackedRx_    = 0;
    lastAckDueUs_ = 0;
    return true;
}

bool Iec104Session::sendAsdu(IChannel& ch, const iec::Asdu& a) {
    uint8_t body[iec::kMaxAsdu];
    std::string err;
    const int len = iec::build(a, aparams_, body, sizeof(body), err);
    if (len < 0) {
        note(("Не удалось собрать ASDU: " + err).c_str(), TF_LEN_ERROR);
        return false;
    }
    uint8_t apdu[iec::kMaxApdu];
    const int n = iec::buildI(ns_, nr_, body, size_t(len), apdu, sizeof(apdu));
    if (n < 0) { note("ASDU не влезает в кадр", TF_LEN_ERROR); return false; }

    char head[64];
    std::snprintf(head, sizeof(head), "I N(S)=%u N(R)=%u: ", unsigned(ns_), unsigned(nr_));
    if (!sendApdu(ch, apdu, n, (std::string(head) + iec::describe(a)).c_str())) return false;

    // Свой кадр ушёл: номер сдвинулся, а принятое считается подтверждённым —
    // N(R) мы только что отправили внутри этого же кадра.
    ns_ = nextSeq(ns_);
    lastAckSent_ = nr_;
    unackedRx_   = 0;
    lastAckDueUs_ = 0;
    if (!firstUnackedTxUs_) firstUnackedTxUs_ = nowMicros();
    return true;
}

// ============================================================ Устройства ====
SlaveDevice* Iec104Session::deviceFor(uint16_t commonAddress) {
    for (auto& d : ctx_.proj.devices) {
        if (!d->enabled) continue;
        if (d->linkId != -1 && d->linkId != ctx_.cfg.id) continue;
        if (d->iecCommonAddress == commonAddress) return d.get();
    }
    return nullptr;
}

void Iec104Session::replyNegative(IChannel& ch, const iec::Asdu& a, uint8_t cause) {
    iec::Asdu r = a;
    r.cause    = cause;
    r.negative = true;
    // Отказ отдаётся тем же ASDU, что пришёл: так принято стандартом и так
    // удобнее отвечающей стороне — она узнаёт свой запрос.
    sendAsdu(ch, r);
}

// ====================================================== Приём прикладного ===
void Iec104Session::onAsdu(IChannel& ch, const iec::Asdu& a) {
    if (ctx_.cfg.role == ROLE_MASTER) {
        // Пункт управления принимает данные и подтверждения своих команд.
        if (iec::typeIsCommand(a.type)) {
            iec::Asdu next;
            bool haveNext = false;
            if (cmd_.onReply(a, next, haveNext, nowMicros()) && haveNext) sendAsdu(ch, next);
            return;
        }
        if (a.type >= 1 && a.type <= 44) onMonitorData(a);
        return;
    }

    // --- контролируемая станция
    if (a.type == iec::C_IC_NA_1) { onInterrogation(ch, a); return; }

    if (a.type == iec::C_CS_NA_1) {
        // Синхронизация времени. Часы машины мы не трогаем — это дело системы,
        // а не прикладной программы; подтверждаем и пишем в журнал, чтобы было
        // видно, что станция синхронизацию получила.
        iec::Asdu r = a;
        r.cause = iec::COT_ACT_CON;
        if (!a.objects.empty() && a.objects[0].time.valid)
            note(("Синхронизация времени: " + a.objects[0].time.text()).c_str());
        sendAsdu(ch, r);
        return;
    }

    if (a.type == iec::C_TS_NA_1) {
        iec::Asdu r = a;
        r.cause = iec::COT_ACT_CON;
        sendAsdu(ch, r);
        return;
    }

    if (iec::typeIsCommand(a.type)) { onCommand(ch, a); return; }

    // Информация в адрес контролируемой станции не имеет смысла.
    replyNegative(ch, a, iec::COT_UNKNOWN_TYPE);
}

void Iec104Session::onCommand(IChannel& ch, const iec::Asdu& a) {
    SlaveDevice* d = deviceFor(a.commonAddress);
    if (!d) { replyNegative(ch, a, iec::COT_UNKNOWN_CA); return; }
    if (a.objects.empty()) { replyNegative(ch, a, iec::COT_UNKNOWN_IOA); return; }

    const iec::Object& o = a.objects[0];

    bool ok = false;
    std::string err;
    {
        std::lock_guard g(d->mtx);
        IecPoint* p = d->iecPoints.find(o.ioa);
        if (!p) {
            err = "адреса нет в списке точек";
        } else if (o.select) {
            // Выбор перед исполнением: значение не пишем, только подтверждаем.
            // Держать выбор «на будущее» здесь нечем и не нужно — станция
            // маленькая, и честнее подтвердить выбор и ждать исполнения.
            ok = p->acceptCommands;
            if (!ok) err = "точка только для чтения";
        } else {
            ok = iecWriteValue(*d, *p, o.value, err);
        }
    }

    iec::Asdu r = a;
    r.cause    = iec::COT_ACT_CON;
    r.negative = !ok;
    sendAsdu(ch, r);

    if (!ok) {
        char b[192];
        std::snprintf(b, sizeof(b), "Команда на IOA %u отклонена: %s",
                      unsigned(o.ioa), err.c_str());
        note(b, TF_EXCEPTION);
        return;
    }
    if (o.select) return;   // выбор завершения не требует

    // Исполнение завершено. Стандарт разделяет «приняли» и «сделали», и для
    // СКАДА это разные события: по первому она гасит кнопку, по второму
    // считает команду выполненной.
    r.cause    = iec::COT_ACT_TERM;
    r.negative = false;
    sendAsdu(ch, r);

    // И сразу отдаём новое состояние: так СКАДА увидит результат, не дожидаясь
    // опроса. Это же делает настоящий прибор.
    sendSpontaneous(ch);
}

void Iec104Session::onInterrogation(IChannel& ch, const iec::Asdu& a) {
    SlaveDevice* d = deviceFor(a.commonAddress);
    if (!d) { replyNegative(ch, a, iec::COT_UNKNOWN_CA); return; }

    const uint8_t qoi = a.objects.empty() ? uint8_t(20) : a.objects[0].qualifier;

    iec::Asdu con = a;
    con.cause = iec::COT_ACT_CON;
    sendAsdu(ch, con);

    sendInterrogationData(ch, a.commonAddress, qoi);

    iec::Asdu term = a;
    term.cause = iec::COT_ACT_TERM;
    sendAsdu(ch, term);
}

// Отдать всю картину. Что именно отдавать — решает общий сборщик, тот же, что
// у 101: иначе две станции однажды начали бы отдавать разную картину одних и
// тех же точек.
void Iec104Session::sendInterrogationData(IChannel& ch, uint16_t ca, uint8_t qoi) {
    SlaveDevice* d = deviceFor(ca);
    if (!d) return;

    // Группа опроса: 20 — все; 21…36 — группы 1…16.
    const int group = (qoi >= 21 && qoi <= 36) ? (qoi - 20) : 0;
    const uint8_t cot = uint8_t(qoi >= 20 && qoi <= 36 ? qoi : 20);

    std::vector<iec::Asdu> parts;
    iec::collectAll(*d, aparams_, ca, ctx_.cfg.iec.originator, cot, group, parts);
    for (const iec::Asdu& a : parts) {
        if (stop() || !ch.alive()) return;
        if (!sendAsdu(ch, a)) return;
    }
}

// Спорадическая передача: то, что изменилось с прошлого раза. Это главный
// способ передачи в МЭК — опрос здесь исключение, а не правило.
void Iec104Session::sendSpontaneous(IChannel& ch) {
    for (auto& dev : ctx_.proj.devices) {
        if (!dev->enabled) continue;
        if (dev->linkId != -1 && dev->linkId != ctx_.cfg.id) continue;

        std::vector<iec::Asdu> parts;
        iec::collectChanged(*dev, aparams_, dev->iecCommonAddress,
                            ctx_.cfg.iec.originator, parts);
        for (const iec::Asdu& a : parts) {
            if (stop() || !ch.alive()) return;
            if (!sendAsdu(ch, a)) return;
        }
    }
}

// ================================================ Контролирующая станция ====
void Iec104Session::requestInterrogation(IChannel& ch) {
    iec::Asdu a;
    a.type          = iec::C_IC_NA_1;
    a.cause         = iec::COT_ACTIVATION;
    a.originator    = ctx_.cfg.iec.originator;
    a.commonAddress = ctx_.cfg.iec.commonAddress;
    iec::Object o;
    o.ioa       = 0;            // у команды опроса адрес объекта всегда 0
    o.qualifier = 20;           // опросить всё
    a.objects.push_back(o);
    sendAsdu(ch, a);
}

void Iec104Session::sendTimeSync(IChannel& ch) {
    iec::Asdu a;
    a.type          = iec::C_CS_NA_1;
    a.cause         = iec::COT_ACTIVATION;
    a.originator    = ctx_.cfg.iec.originator;
    a.commonAddress = ctx_.cfg.iec.commonAddress;
    iec::Object o;
    o.ioa  = 0;
    o.time = iec::Time56::fromUnixMicros(nowWallMicros());
    a.objects.push_back(o);
    sendAsdu(ch, a);
}

// Принятые данные ложатся в устройство этого канала: для пункта управления
// устройство — это картина удалённой станции. Точки, которых в списке не было,
// добавляются сами: тестовый клиент обязан показывать всё, что прислали, а не
// только то, что заранее описали.
void Iec104Session::onMonitorData(const iec::Asdu& a) {
    SlaveDevice* d = deviceFor(a.commonAddress);
    if (!d) {
        // Общий адрес чужой. Берём первое устройство канала и говорим об этом
        // один раз: молча складывать чужие данные в своё устройство нельзя.
        for (auto& dev : ctx_.proj.devices) {
            if (!dev->enabled) continue;
            if (dev->linkId != -1 && dev->linkId != ctx_.cfg.id) continue;
            d = dev.get();
            break;
        }
        if (!d) return;
        if (!warnedForeignCa_) {
            char b[160];
            std::snprintf(b, sizeof(b), "Данные от станции %u — в списке её нет, "
                                        "кладём в «%s»",
                          unsigned(a.commonAddress), d->name.c_str());
            note(b, TF_IGNORED);
            warnedForeignCa_ = true;
        }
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
        p->value   = o.value;
        p->quality = o.quality;
        p->timeUs  = o.time.valid ? o.time.toUnixMicros() : nowWallMicros();
        p->timeSource = o.time.valid ? TS_DEVICE : TS_LOCAL;
        p->lastSent    = o.value;
        p->lastQuality = o.quality;

        // Если у точки есть привязка, значение попадает и в таблицу: так
        // принятое по 104 видно в обычной таблице регистров, а шлюз наружу по
        // Modbus получается сам собой.
        if (p->bind.enabled) {
            std::string err;
            IecPoint tmp = *p;
            tmp.acceptCommands = true;   // это не команда извне, а приём данных
            iecWriteValue(*d, tmp, o.value, err);
        }
    }
}

// ================================================================ Транспорт ==
void Iec104Session::ackIfNeeded(IChannel& ch, bool force) {
    if (!unackedRx_) return;
    if (force || unackedRx_ >= int(tp_.w)) sendS(ch);
}

bool Iec104Session::supervise(IChannel& ch) {
    const uint64_t now = nowMicros();

    // t1 — ждём подтверждения своих кадров. Не дождались — связь считается
    // потерянной: собеседник либо не слышит, либо не понимает.
    if (firstUnackedTxUs_ && now - firstUnackedTxUs_ > secUs(tp_.t1)) {
        note("Нет подтверждения переданных кадров (t1) — закрываем соединение",
             TF_TIMEOUT | TF_LINK_ERROR);
        return false;
    }
    // Тот же t1 сторожит и наш TESTFR.
    if (testSent_ && now - lastTxUs_ > secUs(tp_.t1)) {
        note("Нет ответа на проверку связи TESTFR (t1)", TF_TIMEOUT | TF_LINK_ERROR);
        return false;
    }
    // t2 — принятое пора подтвердить, даже если кадров меньше w.
    if (lastAckDueUs_ && now >= lastAckDueUs_) ackIfNeeded(ch, true);
    // t3 — линия молчит, проверяем, жива ли она.
    if (!testSent_ && now - lastRxUs_ > secUs(tp_.t3) && now - lastTxUs_ > secUs(tp_.t3)) {
        if (!sendU(ch, iec::U_TESTFR_ACT)) return false;
        testSent_ = true;
    }
    return true;
}

bool Iec104Session::handleApdu(IChannel& ch, const iec::Apdu& ap) {
    lastRxUs_ = nowMicros();
    ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);

    switch (ap.format) {
        case iec::AP_U: {
            logFrame(DIR_RX, nullptr, 0, std::string("U ") + iec::ufuncName(ap.ufunc), 0);
            switch (ap.ufunc) {
                case iec::U_STARTDT_ACT:
                    if (!sendU(ch, iec::U_STARTDT_CON)) return false;
                    dataTransfer_ = true;
                    note("Передача данных разрешена (STARTDT)");
                    break;
                case iec::U_STARTDT_CON:
                    dataTransfer_ = true;
                    note("Передача данных разрешена (STARTDT con)");
                    // Пункт управления сразу просит полную картину.
                    if (ctx_.cfg.role == ROLE_MASTER) {
                        requestInterrogation(ch);
                        nextInterrogationUs_ = ctx_.cfg.iec.interrogationMs
                            ? nowMicros() + uint64_t(ctx_.cfg.iec.interrogationMs) * 1000ull : 0;
                    }
                    break;
                case iec::U_STOPDT_ACT:
                    dataTransfer_ = false;
                    if (!sendU(ch, iec::U_STOPDT_CON)) return false;
                    note("Передача данных остановлена (STOPDT)");
                    break;
                case iec::U_STOPDT_CON:
                    dataTransfer_ = false;
                    break;
                case iec::U_TESTFR_ACT:
                    if (!sendU(ch, iec::U_TESTFR_CON)) return false;
                    break;
                case iec::U_TESTFR_CON:
                    testSent_ = false;
                    break;
                default:
                    note("U-кадр не опознан", TF_LEN_ERROR);
                    break;
            }
            return true;
        }

        case iec::AP_S: {
            logFrame(DIR_RX, nullptr, 0, iec::describeApci(ap), 0);
            lastAckedByPeer_ = ap.recvSeq;
            if (ap.recvSeq == ns_) firstUnackedTxUs_ = 0;
            return true;
        }

        default: break;
    }

    // --- I-кадр
    if (ap.sendSeq != nr_) {
        // Пропуск в нумерации означает потерю кадра, а восстанавливать её
        // нечем: переспросить в этом протоколе нельзя.
        char b[160];
        std::snprintf(b, sizeof(b), "Разрыв нумерации: ждали N(S)=%u, пришло %u",
                      unsigned(nr_), unsigned(ap.sendSeq));
        note(b, TF_LEN_ERROR | TF_LINK_ERROR);
        return false;
    }
    nr_ = nextSeq(nr_);
    ++unackedRx_;
    if (!lastAckDueUs_) lastAckDueUs_ = nowMicros() + secUs(tp_.t2);

    lastAckedByPeer_ = ap.recvSeq;
    if (ap.recvSeq == ns_) firstUnackedTxUs_ = 0;

    iec::Asdu a;
    std::string err;
    const bool ok = iec::parse(ap.asdu, ap.asduLen, aparams_, a, err);

    char head[64];
    std::snprintf(head, sizeof(head), "I N(S)=%u N(R)=%u: ", unsigned(ap.sendSeq),
                  unsigned(ap.recvSeq));
    logFrame(DIR_RX, ap.asdu, ap.asduLen,
             std::string(head) + (ok ? iec::describe(a) : ("не разобрано: " + err)),
             uint16_t(ok ? 0 : TF_LEN_ERROR));

    if (!ok) {
        // Непонятый ASDU связь не рвёт: стандарт для этого и завёл причины
        // «неизвестный тип» и «неизвестная причина».
        ctx_.stats.errOther.fetch_add(1);
        return true;
    }

    onAsdu(ch, a);
    ackIfNeeded(ch, false);
    return true;
}

// ==================================================================== Цикл ===
void Iec104Session::run(IChannel& ch) {
    tp_ = ctx_.cfg.iec.t104;
    const std::string bad = tp_.check();
    if (!bad.empty()) {
        note(("Параметры 104 несогласованы: " + bad + " — взяты значения по умолчанию").c_str(),
             TF_LINK_ERROR);
        tp_ = iec::T104Params{};
    }

    ns_ = nr_ = 0;
    lastAckedByPeer_ = lastAckSent_ = 0;
    unackedRx_ = 0;
    dataTransfer_ = false;
    startSent_ = testSent_ = false;
    firstUnackedTxUs_ = lastAckDueUs_ = 0;
    lastTxUs_ = lastRxUs_ = nowMicros();
    nextScanUs_ = 0;
    asm_.reset();

    // Связь кончилась — всё, что не успели послать, честно отказом: иначе окно
    // команды ждало бы подтверждения вечно.
    struct AbortOnExit {
        iec::CommandRunner& r;
        bool on;
        ~AbortOnExit() { if (on) r.abort("связь прервалась — команда не доставлена"); }
    } abortOnExit{cmd_, ctx_.cfg.role == ROLE_MASTER};

    // Пункт управления начинает разговор: без STARTDT станция не отдаст ничего.
    if (ctx_.cfg.role == ROLE_MASTER) {
        if (!sendU(ch, iec::U_STARTDT_ACT)) return;
        startSent_ = true;
    }

    uint8_t buf[1024];
    while (!stop() && ch.alive()) {
        const int n = ch.read(buf, int(sizeof(buf)), 100);
        if (n == CH_CANCEL) break;
        if (n == CH_ERROR) {
            if (ch.errorIsFatal()) break;
        } else if (n > 0) {
            asm_.push(buf, size_t(n));
            for (;;) {
                iec::Apdu ap;
                bool broken = false;
                if (!asm_.next(ap, broken)) {
                    if (broken) {
                        note("Мусор в потоке вместо кадра — закрываем соединение",
                             TF_LEN_ERROR | TF_LINK_ERROR);
                        return;
                    }
                    break;
                }
                if (!handleApdu(ch, ap)) return;
                if (stop() || !ch.alive()) return;
            }
        }

        if (!supervise(ch)) return;

        const uint64_t now = nowMicros();
        if (dataTransfer_) {
            if (ctx_.cfg.role == ROLE_SLAVE) {
                // Изменения ищем не чаще, чем задано: обход всех точек стоит
                // денег, а спорадическая передача не обязана быть мгновенной.
                if (now >= nextScanUs_) {
                    nextScanUs_ = now + 200000;   // 200 мс
                    sendSpontaneous(ch);
                }
            } else {
                if (nextInterrogationUs_ && now >= nextInterrogationUs_) {
                    requestInterrogation(ch);
                    nextInterrogationUs_ = now + uint64_t(ctx_.cfg.iec.interrogationMs) * 1000ull;
                }
                // Команда из окна — если окно передачи позволяет и прошлая
                // команда закончена.
                if (!cmd_.busy() && seqDiff(ns_, lastAckedByPeer_) < tp_.k) {
                    iec::Asdu ca;
                    if (cmd_.next(ca, ctx_.cfg.iec.originator, now)) sendAsdu(ch, ca);
                }
                if (cmd_.tick(now))
                    note("Команда осталась без подтверждения станции", TF_TIMEOUT);
                if (ctx_.cfg.iec.timeSync) {
                    if (!nextTimeSyncUs_) {
                        sendTimeSync(ch);
                        nextTimeSyncUs_ = now + uint64_t(ctx_.cfg.iec.timeSyncMs) * 1000ull;
                    } else if (now >= nextTimeSyncUs_) {
                        sendTimeSync(ch);
                        nextTimeSyncUs_ = now + uint64_t(ctx_.cfg.iec.timeSyncMs) * 1000ull;
                    }
                }
            }
        }

        // Окно передачи кончилось — ждём подтверждения, а не шлём дальше.
        if (seqDiff(ns_, lastAckedByPeer_) >= tp_.k && firstUnackedTxUs_)
            ctx_.host.sleepMs(10);
    }
}

}  // namespace mb
