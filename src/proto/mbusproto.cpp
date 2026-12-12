#include "mbusproto.h"

#include "../core/datamodel.h"
#include "../core/traffic.h"

#include <cstdio>
#include <cstring>

namespace mb {

namespace {
inline uint64_t msUs(uint32_t ms) { return uint64_t(ms) * 1000ull; }

// Максимум пользовательских данных после CI: L ≤ 255 = C + A + CI + … ,
// значит на заголовок и записи остаётся 252, на записи — 240, и один октет
// из них бережём под DIF 1Fh «будет ещё».
constexpr size_t kMaxRecordBytes = 255 - 3 - mbus::kHeaderLen - 1;

std::string cName(uint8_t c) {
    char b[48];
    if (c & 0x40) {
        switch (c & 0x0F) {
            case 0x0: return "SND_NKE";
            case 0x3: std::snprintf(b, sizeof(b), "SND_UD FCB=%d", (c & 0x20) ? 1 : 0); return b;
            case 0xB: std::snprintf(b, sizeof(b), "REQ_UD2 FCB=%d", (c & 0x20) ? 1 : 0); return b;
            case 0xA: std::snprintf(b, sizeof(b), "REQ_UD1 FCB=%d", (c & 0x20) ? 1 : 0); return b;
            default: break;
        }
    } else if ((c & 0x0F) == 0x8) {
        return "RSP_UD";
    }
    std::snprintf(b, sizeof(b), "C=%02Xh", c);
    return b;
}
}  // namespace

// ============================================================== Служебное ====
void MbusSession::note(const std::string& text, uint16_t flags) {
    ctx_.log.addNote(ctx_.cfg.id, (flags & TF_LINK_ERROR) ? DIR_ERR : DIR_INFO, text.c_str(),
                     flags);
}

void MbusSession::logFrame(uint8_t dir, const uint8_t* p, size_t n, const std::string& text,
                           uint16_t flags) {
    ctx_.log.add(ctx_.cfg.id, dir, ctx_.cfg.mode, ctx_.cfg.role, p, n,
                 uint16_t(flags | TF_IEC), 0, 0, 0, text.c_str());
}

bool MbusSession::sendRaw(IChannel& ch, const uint8_t* p, int n, const std::string& text) {
    if (n <= 0) return false;
    if (ch.write(p, n) < 0) {
        note("Не удалось передать кадр", TF_LINK_ERROR);
        return false;
    }
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    lastReply_.assign(p, p + n);
    logFrame(DIR_TX, p, size_t(n), text, 0);
    return true;
}

bool MbusSession::sendAck(IChannel& ch) {
    uint8_t b[2];
    const int n = iec::ft12BuildSingle(b, sizeof(b));
    return sendRaw(ch, b, n, "E5 — подтверждение");
}

bool MbusSession::sendShort(IChannel& ch, uint8_t c, uint8_t a, const std::string& text) {
    uint8_t b[8];
    const int n = iec::ft12BuildFixed(c, a, 1, b, sizeof(b));
    return sendRaw(ch, b, n, text.empty() ? cName(c) : text);
}

bool MbusSession::sendLong(IChannel& ch, uint8_t c, uint8_t a,
                           const std::vector<uint8_t>& ciData, const std::string& text) {
    uint8_t frame[270];
    const int n = iec::ft12BuildVariable(c, a, 1, ciData.data(), ciData.size(), frame,
                                         sizeof(frame));
    if (n < 0) { note("Телеграмма не влезает в кадр", TF_LEN_ERROR); return false; }
    return sendRaw(ch, frame, n, text);
}

std::string MbusSession::frameText(const iec::Ft12Frame& f) {
    char b[64];
    if (f.kind == iec::Ft12Frame::K_SINGLE) return "E5 — подтверждение";
    std::snprintf(b, sizeof(b), "%s, адрес %u", cName(f.ctrl).c_str(), unsigned(f.address));
    std::string s = b;
    if (f.kind != iec::Ft12Frame::K_VARIABLE || f.asduLen == 0) return s;

    const uint8_t ci = f.asdu[0];
    const uint8_t* p = f.asdu + 1;
    const size_t n = f.asduLen - 1;
    if (!f.prm) {
        mbus::Telegram t;
        std::string err;
        if (mbus::parseResponse(ci, p, n, t, err)) return s + ": " + mbus::telegramText(t);
        return s + ": " + err;
    }
    std::snprintf(b, sizeof(b), ", CI %02Xh — %s", ci, mbus::ciName(ci));
    s += b;
    if (ci == mbus::CI_SELECT) {
        mbus::Selection sel;
        if (mbus::parseSelection(p, n, sel)) {
            s += ": № " + mbus::selectionMask(sel);
            s += sel.man == 0xFFFF ? ", любой изготовитель" : ", " + mbus::manDecode(sel.man);
        }
    } else if (ci == mbus::CI_DATA_SEND) {
        std::vector<mbus::Record> recs;
        std::vector<uint8_t> mfr;
        bool more = false;
        std::string err;
        if (mbus::parseRecords(p, n, recs, more, mfr, err)) {
            for (size_t i = 0; i < recs.size() && i < 4; ++i)
                s += (i ? "; " : ": ") + mbus::recordName(recs[i]) + " = " +
                     mbus::recordValueText(recs[i]);
        } else {
            s += ": " + err;
        }
    }
    return s;
}

bool MbusSession::waitFrame(IChannel& ch, iec::Ft12Frame& f, uint32_t timeoutMs,
                            bool* garbage) {
    if (garbage) *garbage = false;
    const uint64_t deadline = nowMicros() + msUs(timeoutMs);
    uint8_t buf[512];
    for (;;) {
        std::string n;
        if (asm_.next(f, n)) {
            if (!n.empty()) {
                note(n, TF_CRC_ERROR);
                if (garbage) *garbage = true;
            }
            ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);
            logFrame(DIR_RX, f.kind == iec::Ft12Frame::K_VARIABLE ? f.asdu : nullptr,
                     f.kind == iec::Ft12Frame::K_VARIABLE ? f.asduLen : 0, frameText(f), 0);
            return true;
        }
        if (!n.empty()) {
            note(n, TF_CRC_ERROR);
            ctx_.stats.errCrc.fetch_add(1);
            if (garbage) *garbage = true;
        }
        if (stop() || !ch.alive()) return false;
        const uint64_t now = nowMicros();
        if (now >= deadline) {
            // Мусор, так и не ставший кадром, выбрасываем: иначе он испортил
            // бы и следующий ответ.
            if (asm_.pending()) {
                if (garbage) *garbage = true;
                asm_.reset();
            }
            return false;
        }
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

std::vector<SlaveDevice*> MbusSession::linkDevices() {
    std::vector<SlaveDevice*> out;
    for (auto& d : ctx_.proj.devices) {
        if (!d->enabled) continue;
        if (d->linkId != -1 && d->linkId != ctx_.cfg.id) continue;
        out.push_back(d.get());
    }
    return out;
}

MbusSession::DevState& MbusSession::state(const SlaveDevice& d) { return st_[d.id]; }

// ================================================================= Slave =====
std::vector<SlaveDevice*> MbusSession::addressed(uint8_t a) {
    std::vector<SlaveDevice*> out;
    for (SlaveDevice* d : linkDevices()) {
        if (a == mbus::ADDR_BCAST || a == mbus::ADDR_BCAST_REPLY) out.push_back(d);
        else if (a == mbus::ADDR_NETWORK) { if (state(*d).selected) out.push_back(d); }
        else if (d->unitId == a) out.push_back(d);
    }
    return out;
}

// Два прибора ответили разом. На настоящей шине их токи складываются, и
// мастер получает не кадр, а мешанину — её и отдаём. Байты выбраны так, чтобы
// ни один не был началом кадра: сборщик мастера честно выбросит их как мусор.
void MbusSession::sendCollision(IChannel& ch) {
    static const uint8_t junk[] = {0xFF, 0x00, 0xFE, 0x01, 0xFF};
    sendRaw(ch, junk, int(sizeof(junk)), "Столкновение: ответили несколько приборов разом");
}

bool MbusSession::buildParts(SlaveDevice& d, std::vector<std::vector<uint8_t>>& parts,
                             std::string& err) {
    parts.clear();
    parts.emplace_back();
    std::lock_guard g(d.mtx);
    for (size_t i = 0; i < d.mbusRecords.size(); ++i) {
        const MbusRecord& r = d.mbusRecords.at(i);
        mbus::Record w;
        std::vector<uint8_t> bytes;
        std::string e;
        if (!mbusToWire(d, r, w, e) || !mbus::encodeRecord(w, bytes, e)) {
            char b[64];
            std::snprintf(b, sizeof(b), "запись %u пропущена: ", unsigned(i + 1));
            if (!err.empty()) err += "; ";
            err += b + e;
            continue;
        }
        if (bytes.size() > kMaxRecordBytes) {
            if (!err.empty()) err += "; ";
            err += "запись длиннее телеграммы";
            continue;
        }
        if (parts.back().size() + bytes.size() > kMaxRecordBytes) parts.emplace_back();
        parts.back().insert(parts.back().end(), bytes.begin(), bytes.end());
    }
    return true;
}

bool MbusSession::respond(IChannel& ch, SlaveDevice& d, bool repeat) {
    DevState& st = state(d);
    std::vector<std::vector<uint8_t>> parts;
    std::string err;
    buildParts(d, parts, err);
    if (!err.empty()) note("Ответ прибора " + std::to_string(d.unitId) + ": " + err, TF_LEN_ERROR);

    // Повтор — тот же FCB, что в прошлый раз: мастер не получил ответ. Отдаём
    // ту же телеграмму (ту же часть и тот же номер доступа), но со свежими
    // значениями: мастер, который FCB не переключает вовсе, иначе видел бы
    // замёрзшие показания.
    size_t part = st.part;
    if (!repeat) {
        part = st.lastMore ? st.part + 1 : 0;
        ++st.access;
    }
    if (part >= parts.size()) part = 0;
    const bool more = part + 1 < parts.size();

    mbus::Header h;
    {
        std::lock_guard g(d.mtx);
        h.id      = d.mbus.id;
        h.man     = mbus::manEncode(d.mbus.man);
        h.version = d.mbus.version;
        h.medium  = d.mbus.medium;
        h.status  = d.mbus.status;
    }
    h.access = st.access;

    std::vector<uint8_t> data;
    data.push_back(mbus::CI_RSP_VARIABLE);
    uint8_t hb[mbus::kHeaderLen];
    mbus::buildHeader(h, hb);
    data.insert(data.end(), hb, hb + mbus::kHeaderLen);
    data.insert(data.end(), parts[part].begin(), parts[part].end());
    if (more) data.push_back(mbus::DIF_MORE_FOLLOWS);

    mbus::Telegram t;
    std::string perr;
    std::string text = "RSP_UD, адрес " + std::to_string(d.unitId);
    if (repeat) text += " (повтор)";
    if (parts.size() > 1) {
        char b[48];
        std::snprintf(b, sizeof(b), ", телеграмма %u из %u", unsigned(part + 1),
                      unsigned(parts.size()));
        text += b;
    }
    if (mbus::parseResponse(data[0], data.data() + 1, data.size() - 1, t, perr))
        text += ": " + mbus::telegramText(t);

    st.part = part;
    st.lastMore = more;
    {
        std::lock_guard g(d.mtx);
        ++d.txFrames;
        d.lastActivityMs = nowMillis();
    }
    return sendLong(ch, mbus::C_RSP_UD, d.unitId, data, text);
}

void MbusSession::applyData(SlaveDevice& d, const uint8_t* p, size_t n) {
    std::vector<mbus::Record> recs;
    std::vector<uint8_t> mfr;
    bool more = false;
    std::string err;
    if (!mbus::parseRecords(p, n, recs, more, mfr, err)) {
        note("Данные SND_UD не разобраны: " + err, TF_LEN_ERROR);
        return;
    }
    std::lock_guard g(d.mtx);
    std::vector<mbus::Record> seen;
    for (const mbus::Record& w : recs) {
        // Смена первичного адреса — самая частая команда при наладке.
        if (w.vif == mbus::VIF_BUS_ADDRESS && w.kind == mbus::Record::V_NUMBER) {
            const int na = int(w.number);
            if (na >= 0 && na <= mbus::ADDR_MAX_PRIMARY) {
                note("Первичный адрес прибора изменён: " + std::to_string(d.unitId) + " → " +
                     std::to_string(na));
                d.unitId = uint8_t(na);
                ++d.defineSeq;
            } else {
                note("Первичный адрес " + std::to_string(na) + " недопустим — не изменён",
                     TF_EXCEPTION);
            }
            continue;
        }
        size_t nth = 0;
        for (const mbus::Record& s : seen)
            if (mbus::sameKey(s, w)) ++nth;
        seen.push_back(w);

        const int idx = d.mbusRecords.findKey(w, nth);
        const std::string name = mbus::recordName(w);
        if (idx < 0) {
            note("SND_UD: записи «" + name + "» у прибора нет — пропущена", TF_EXCEPTION);
            continue;
        }
        MbusRecord& r = d.mbusRecords.at(size_t(idx));
        double v = 0;
        if (w.kind == mbus::Record::V_NUMBER) {
            v = mbus::recordValue(w);
        } else if (w.kind == mbus::Record::V_DATE || w.kind == mbus::Record::V_DATETIME) {
            v = double(mbus::dateTimeToUnix(w.time));
        } else if (w.kind == mbus::Record::V_TEXT) {
            if (!r.acceptWrite) { note("SND_UD: «" + name + "» только для чтения", TF_EXCEPTION); continue; }
            r.text = w.text;
            note("SND_UD: записано «" + name + "» = " + mbus::recordValueText(w));
            continue;
        } else {
            note("SND_UD: у записи «" + name + "» нет значения — пропущена", TF_EXCEPTION);
            continue;
        }
        std::string e;
        if (mbusWriteValue(d, r, v, false, e))
            note("SND_UD: записано «" + name + "» = " + mbus::recordValueText(w));
        else
            note("SND_UD: «" + name + "» — " + e, TF_EXCEPTION);
    }
}

void MbusSession::onMasterFrame(IChannel& ch, const iec::Ft12Frame& f) {
    const uint8_t a = uint8_t(f.address);
    const bool silent = (a == mbus::ADDR_BCAST);   // широковещательно без ответа

    // Выбор по вторичному адресу касается всех приборов канала сразу:
    // подходящие становятся выбранными, остальные — нет.
    if (f.func == 0x3 && f.kind == iec::Ft12Frame::K_VARIABLE && f.asduLen >= 1 &&
        f.asdu[0] == mbus::CI_SELECT) {
        mbus::Selection s;
        if (!mbus::parseSelection(f.asdu + 1, f.asduLen - 1, s)) {
            note("Выбор по вторичному адресу: короткий кадр", TF_LEN_ERROR);
            return;
        }
        int matched = 0;
        for (SlaveDevice* d : linkDevices()) {
            bool m;
            {
                std::lock_guard g(d->mtx);
                m = mbus::selectionMatches(s, d->mbus.id, mbus::manEncode(d->mbus.man),
                                           d->mbus.version, d->mbus.medium);
            }
            DevState& st = state(*d);
            if (m && !st.selected) { st.fcbValid = false; st.lastMore = false; }
            st.selected = m;
            if (m) ++matched;
        }
        if (a != mbus::ADDR_NETWORK) {
            note("Выбор пришёл не на адрес 253 — выполнен, но так делать не принято", TF_IGNORED);
        }
        if (!matched) return;                       // молчим: нас не выбрали
        if (matched > 1)
            note("Под выбор подошли " + std::to_string(matched) +
                 " прибора — следующий ответ будет столкновением");
        if (!silent) sendAck(ch);                   // E5 от всех одинаковы — не столкновение
        return;
    }

    std::vector<SlaveDevice*> devs = addressed(a);
    if (devs.empty()) {
        ctx_.stats.ignored.fetch_add(1, std::memory_order_relaxed);
        return;
    }
    for (SlaveDevice* d : devs) {
        std::lock_guard g(d->mtx);
        ++d->rxFrames;
        d->lastActivityMs = nowMillis();
    }

    switch (f.func) {
        case 0x0: {     // SND_NKE
            for (SlaveDevice* d : devs) {
                DevState& st = state(*d);
                st.fcbValid = false;
                st.lastMore = false;
                st.part = 0;
                if (a == mbus::ADDR_NETWORK) st.selected = false;
            }
            if (!silent) sendAck(ch);
            return;
        }
        case 0x3: {     // SND_UD
            if (f.kind != iec::Ft12Frame::K_VARIABLE || f.asduLen < 1) return;
            const uint8_t ci = f.asdu[0];
            // Бит FCB у прибора один на все посылки с FCV — и на SND_UD, и на
            // REQ_UD2. Не учесть его здесь — и следующий REQ_UD2 прибор принял
            // бы за повтор. А повтор самой SND_UD — это потерянное E5: данные
            // уже применены, второй раз их применять нельзя, только подтвердить.
            //
            // Повтором считаем только ту же посылку целиком: многие мастера
            // (и простые библиотеки) шлют SND_UD всегда с одним и тем же FCB,
            // и по одному биту вторая команда подряд потерялась бы молча.
            bool repeat = false;
            if (devs.size() == 1 && f.fcv) {
                DevState& st = state(*devs[0]);
                const std::vector<uint8_t> body(f.asdu, f.asdu + f.asduLen);
                repeat = st.fcbValid && f.fcb == st.lastFcb && body == st.lastSndUd;
                st.lastFcb = f.fcb;
                st.fcbValid = true;
                st.lastSndUd = body;
            }
            if (repeat) {
                note("Повтор SND_UD — данные уже применены, только подтверждаем", TF_RETRY);
                if (!silent) sendAck(ch);
                return;
            }
            if (ci == mbus::CI_APP_RESET) {
                for (SlaveDevice* d : devs) { state(*d).part = 0; state(*d).lastMore = false; }
                if (!silent) sendAck(ch);
                return;
            }
            if (ci == mbus::CI_DATA_SEND) {
                for (SlaveDevice* d : devs) applyData(*d, f.asdu + 1, f.asduLen - 1);
                if (!silent) sendAck(ch);
                return;
            }
            char b[128];
            if (mbus::ciBaud(ci))
                std::snprintf(b, sizeof(b),
                              "Смена скорости на %u бод не поддержана — не отвечаем, "
                              "чтобы мастер не перешёл на неё один",
                              unsigned(mbus::ciBaud(ci)));
            else
                std::snprintf(b, sizeof(b), "CI %02Xh (%s) не поддержан — не отвечаем", ci,
                              mbus::ciName(ci));
            note(b, TF_EXCEPTION);
            return;
        }
        case 0xB: {     // REQ_UD2
            if (silent) return;
            if (devs.size() > 1) { sendCollision(ch); return; }
            SlaveDevice& d = *devs[0];
            DevState& st = state(d);
            const bool repeat = f.fcv && st.fcbValid && f.fcb == st.lastFcb;
            if (f.fcv) { st.lastFcb = f.fcb; st.fcbValid = true; }
            respond(ch, d, repeat);
            return;
        }
        case 0xA: {     // REQ_UD1 — тревог у эмулируемого прибора нет
            if (!silent) sendAck(ch);
            return;
        }
        default: {
            char b[80];
            std::snprintf(b, sizeof(b), "Функция %s не поддержана", cName(f.ctrl).c_str());
            note(b, TF_EXCEPTION);
            return;
        }
    }
}

void MbusSession::slaveLoop(IChannel& ch) {
    while (!stop() && ch.alive()) {
        iec::Ft12Frame f;
        if (!waitFrame(ch, f, 200)) continue;
        if (f.kind == iec::Ft12Frame::K_SINGLE) continue;   // E5 соседнего прибора
        if (!f.prm) continue;                               // ответ другого прибора
        onMasterFrame(ch, f);
    }
}

// ================================================================ Master =====
bool MbusSession::snd_nke(IChannel& ch, uint8_t addr, bool& garbage) {
    garbage = false;
    if (!sendShort(ch, mbus::C_SND_NKE, addr, "SND_NKE, адрес " + std::to_string(addr)))
        return false;
    iec::Ft12Frame f;
    if (!waitFrame(ch, f, ctx_.cfg.responseTimeoutMs, &garbage)) return false;
    return f.kind == iec::Ft12Frame::K_SINGLE && !garbage;
}

int MbusSession::select(IChannel& ch, const mbus::Selection& s) {
    std::vector<uint8_t> data(1 + mbus::kSelectionLen);
    data[0] = mbus::CI_SELECT;
    mbus::buildSelection(s, data.data() + 1);
    const int tries = (ctx_.cfg.retries > 0 ? ctx_.cfg.retries : 0) + 1;
    for (int i = 0; i < tries && !stop() && ch.alive(); ++i) {
        masterBus_.fcb = !masterBus_.fcb;
        const uint8_t c = uint8_t(mbus::C_SND_UD | (masterBus_.fcb ? mbus::C_FCB : 0));
        std::string text = "SND_UD, адрес 253: выбор № " + mbus::selectionMask(s);
        if (!sendLong(ch, c, mbus::ADDR_NETWORK, data, text)) return 0;
        iec::Ft12Frame f;
        bool garbage = false;
        if (waitFrame(ch, f, ctx_.cfg.responseTimeoutMs, &garbage)) {
            if (garbage || f.kind != iec::Ft12Frame::K_SINGLE) return 2;
            return 1;
        }
        if (garbage) return 2;
        masterBus_.fcb = !masterBus_.fcb;     // повтор — с тем же FCB
    }
    return 0;
}

int MbusSession::requestData(IChannel& ch, uint8_t addr, DevState& st,
                             std::vector<mbus::Telegram>& out, std::string& why) {
    why.clear();
    const int tries = (ctx_.cfg.retries > 0 ? ctx_.cfg.retries : 0) + 1;
    for (int part = 0; part < 32; ++part) {
        st.fcb = !st.fcb;
        bool got = false, collided = false;
        for (int i = 0; i < tries && !stop() && ch.alive(); ++i) {
            const uint8_t c = uint8_t(mbus::C_REQ_UD2 | (st.fcb ? mbus::C_FCB : 0));
            if (!sendShort(ch, c, addr, cName(c) + ", адрес " + std::to_string(addr)))
                return 0;
            const uint64_t t0 = nowMicros();
            iec::Ft12Frame f;
            bool garbage = false;
            if (!waitFrame(ch, f, ctx_.cfg.responseTimeoutMs, &garbage)) {
                ctx_.stats.errTimeout.fetch_add(1);
                if (garbage) { collided = true; why = "ответ испорчен — похоже на столкновение"; }
                else why = "прибор не ответил";
                continue;                           // повтор с тем же FCB
            }
            ctx_.stats.lastRoundTripUs.store(uint32_t(nowMicros() - t0));
            if (garbage) { collided = true; why = "ответ испорчен — похоже на столкновение"; continue; }
            if (f.kind != iec::Ft12Frame::K_VARIABLE || f.prm || f.func != 0x8 || !f.asduLen) {
                why = "вместо RSP_UD пришло " + frameText(f);
                ctx_.stats.errOther.fetch_add(1);
                return 0;
            }
            mbus::Telegram t;
            std::string err;
            if (!mbus::parseResponse(f.asdu[0], f.asdu + 1, f.asduLen - 1, t, err)) {
                why = "ответ не разобран: " + err;
                ctx_.stats.errOther.fetch_add(1);
                return 0;
            }
            lastRspAddr_ = uint8_t(f.address);
            out.push_back(std::move(t));
            got = true;
            break;
        }
        if (!got) {
            st.fcb = !st.fcb;
            return collided ? 2 : 0;
        }
        if (!out.back().moreFollows) return 1;
    }
    note("Прибор прислал больше 32 телеграмм подряд — чтение остановлено", TF_LEN_ERROR);
    return 1;
}

void MbusSession::store(SlaveDevice& d, const std::vector<mbus::Telegram>& ts) {
    std::lock_guard g(d.mtx);
    for (MbusRecord& r : d.mbusRecords.all()) r.fresh = false;
    if (!ts.empty()) {
        d.mbus.last = ts[0].header;
        d.mbus.lastValid = true;
    }
    const uint64_t now = nowWallMicros();
    std::vector<mbus::Record> seen;
    for (const mbus::Telegram& t : ts) {
        for (const mbus::Record& w : t.records) {
            size_t nth = 0;
            for (const mbus::Record& s : seen)
                if (mbus::sameKey(s, w)) ++nth;
            seen.push_back(w);

            int idx = d.mbusRecords.findKey(w, nth);
            if (idx < 0) {
                // Мастер показывает всё, что прислал прибор, а не только то,
                // что описали заранее, — как и у МЭК.
                d.mbusRecords.add(mbusShapeFromWire(w));
                idx = int(d.mbusRecords.size()) - 1;
                ++d.defineSeq;
            }
            MbusRecord& r = d.mbusRecords.at(size_t(idx));
            r.lastWire = w;
            r.haveWire = true;
            r.timeUs   = now;
            r.fresh    = true;
            if (w.kind == mbus::Record::V_NUMBER) {
                const double v = mbus::recordValue(w);
                std::string e;
                if (r.bind.enabled) mbusWriteValue(d, r, v, true, e);
                r.value = v;
            } else if (w.kind == mbus::Record::V_DATE || w.kind == mbus::Record::V_DATETIME) {
                r.value = double(mbus::dateTimeToUnix(w.time));
            } else if (w.kind == mbus::Record::V_TEXT) {
                r.text = w.text;
            }
        }
    }
    ++d.rxFrames;
    d.lastActivityMs = nowMillis();
}

void MbusSession::markStale(SlaveDevice& d) {
    std::lock_guard g(d.mtx);
    for (MbusRecord& r : d.mbusRecords.all()) r.fresh = false;
    ++d.errFrames;
}

bool MbusSession::readDevice(IChannel& ch, SlaveDevice& d) {
    DevState& st = state(d);
    bool secondary;
    mbus::Selection sel;
    uint8_t primary;
    {
        std::lock_guard g(d.mtx);
        secondary = d.mbus.secondary;
        primary = d.unitId;
        sel = mbus::selectionExact(d.mbus.id,
                                   mbus::manValid(d.mbus.man) ? mbus::manEncode(d.mbus.man)
                                                              : uint16_t(0xFFFF),
                                   d.mbus.version, d.mbus.medium);
    }
    char who[64];
    if (secondary) std::snprintf(who, sizeof(who), "прибор № %08u", unsigned(d.mbus.id));
    else           std::snprintf(who, sizeof(who), "прибор с адресом %u", unsigned(primary));

    uint8_t addr = primary;
    if (secondary) {
        const int r = select(ch, sel);
        if (r != 1) {
            note(std::string(who) + (r == 2 ? ": под этот вторичный адрес подходят несколько приборов"
                                             : ": не ответил на выбор по вторичному адресу"),
                 TF_TIMEOUT);
            markStale(d);
            return false;
        }
        addr = mbus::ADDR_NETWORK;
        st.fcb = false;          // выбор начинает разговор заново
    } else if (ctx_.cfg.mbus.initOnStart && !st.inited) {
        bool garbage = false;
        snd_nke(ch, addr, garbage);
        st.inited = true;
        st.fcb = false;          // первый REQ_UD2 после сброса — с FCB = 1
    }

    std::vector<mbus::Telegram> ts;
    std::string why;
    const int r = requestData(ch, addr, st, ts, why);
    if (r == 1) {
        store(d, ts);
        return true;
    }
    note(std::string(who) + ": " + why, TF_TIMEOUT);
    markStale(d);
    return false;
}

bool MbusSession::scanCancelled() {
    std::lock_guard g(ctx_.shared.mbusScan.mtx);
    return ctx_.shared.mbusScan.cancel;
}

void MbusSession::scanProgress(const std::string& text) {
    std::lock_guard g(ctx_.shared.mbusScan.mtx);
    ctx_.shared.mbusScan.progress = text;
}

void MbusSession::scanFound(const MbusFound& f) {
    {
        std::lock_guard g(ctx_.shared.mbusScan.mtx);
        for (const MbusFound& x : ctx_.shared.mbusScan.found)
            if (x.id == f.id && x.man == f.man && x.version == f.version &&
                x.medium == f.medium && x.primary == f.primary)
                return;
        ctx_.shared.mbusScan.found.push_back(f);
    }
    char b[160];
    std::snprintf(b, sizeof(b), "Найден прибор: № %08u, %s, в.%u, %s, первичный адрес %u",
                  unsigned(f.id), mbus::manDecode(f.man).c_str(), unsigned(f.version),
                  mbus::mediumName(f.medium), unsigned(f.primary));
    note(b);
}

void MbusSession::scanSecondary(IChannel& ch, std::string mask, int pos, int depth) {
    if (pos > 7 || depth > 8) return;
    for (char digit = '0'; digit <= '9'; ++digit) {
        if (stop() || !ch.alive() || scanCancelled()) return;
        std::string m = mask;
        m[size_t(pos)] = digit;
        scanProgress("Поиск по вторичному адресу: " + m);
        mbus::Selection s;
        mbus::selectionFromMask(m, s);
        const int r = select(ch, s);
        if (r == 0) continue;
        int q = 2;
        std::vector<mbus::Telegram> ts;
        if (r == 1) {
            DevState tmp;
            std::string why;
            q = requestData(ch, mbus::ADDR_NETWORK, tmp, ts, why);
        }
        if (q == 1 && !ts.empty()) {
            MbusFound f;
            f.id = ts[0].header.id;
            f.man = ts[0].header.man;
            f.version = ts[0].header.version;
            f.medium = ts[0].header.medium;
            f.bySecondary = true;
            // Первичный адрес — из поля A ответа; его запомнил сборщик.
            f.primary = lastRspAddr_;
            scanFound(f);
            continue;
        }
        if (q == 2) {
            if (pos < 7) scanSecondary(ch, m, pos + 1, depth + 1);
            else note("Несколько приборов с номером " + m +
                      " — различаются изготовителем, версией или средой");
        }
    }
}

void MbusSession::scanPrimary(IChannel& ch) {
    for (int a = 0; a <= mbus::ADDR_MAX_PRIMARY; ++a) {
        if (stop() || !ch.alive() || scanCancelled()) return;
        scanProgress("Поиск по первичному адресу: " + std::to_string(a) + " из 250");
        bool garbage = false;
        const bool ack = snd_nke(ch, uint8_t(a), garbage);
        if (garbage) {
            note("На адресе " + std::to_string(a) + " ответили несколько приборов разом");
            continue;
        }
        if (!ack) continue;
        DevState tmp;
        std::vector<mbus::Telegram> ts;
        std::string why;
        const int q = requestData(ch, uint8_t(a), tmp, ts, why);
        if (q == 1 && !ts.empty()) {
            MbusFound f;
            f.primary = uint8_t(a);
            f.id = ts[0].header.id;
            f.man = ts[0].header.man;
            f.version = ts[0].header.version;
            f.medium = ts[0].header.medium;
            scanFound(f);
        } else if (q == 2) {
            note("На адресе " + std::to_string(a) + " несколько приборов: ответы сталкиваются");
        }
    }
}

void MbusSession::runScan(IChannel& ch, int mode) {
    {
        std::lock_guard g(ctx_.shared.mbusScan.mtx);
        ctx_.shared.mbusScan.running = true;
        ctx_.shared.mbusScan.done = false;
        ctx_.shared.mbusScan.cancel = false;
        ctx_.shared.mbusScan.found.clear();
    }
    note(mode == MBSCAN_PRIMARY ? "Поиск приборов по первичным адресам 0…250"
                                : "Поиск приборов по вторичным адресам");
    if (mode == MBSCAN_PRIMARY) {
        scanPrimary(ch);
    } else {
        scanSecondary(ch, "FFFFFFFF", 0, 0);
        bool garbage = false;
        snd_nke(ch, mbus::ADDR_NETWORK, garbage);   // снять выбор со всех
    }
    size_t n = 0;
    bool cancelled = false;
    {
        std::lock_guard g(ctx_.shared.mbusScan.mtx);
        n = ctx_.shared.mbusScan.found.size();
        cancelled = ctx_.shared.mbusScan.cancel;
        ctx_.shared.mbusScan.running = false;
        ctx_.shared.mbusScan.done = true;
        ctx_.shared.mbusScan.progress = (cancelled ? "Поиск прерван, найдено: " : "Поиск завершён, найдено: ") +
                                        std::to_string(n);
    }
    note((cancelled ? "Поиск прерван, найдено приборов: " : "Поиск завершён, найдено приборов: ") +
         std::to_string(n));
    // После поиска все приборы канала начинают заново.
    for (auto& kv : st_) kv.second.inited = false;
}

// ============================================================ Команды =======
bool MbusSession::haveCommands() {
    std::lock_guard g(ctx_.shared.cmds.mtx);
    return !ctx_.shared.cmds.pending.empty();
}

void MbusSession::serviceCommands(IChannel& ch) {
    ProtoCommand c;
    while (!stop() && ch.alive() && ctx_.shared.cmds.take(c)) runCommand(ch, c);
}

void MbusSession::runCommand(IChannel& ch, const ProtoCommand& c) {
    ProtoCommandQueue& q = ctx_.shared.cmds;
    SlaveDevice* d = nullptr;
    for (SlaveDevice* x : linkDevices())
        if (x->id == c.deviceId) d = x;
    if (!d) { q.report(c.id, PCS_FAILED, "прибора нет на этом канале"); return; }

    DevState& st = state(*d);
    bool secondary;
    mbus::Selection sel;
    uint8_t primary;
    MbusRecord rec;
    bool haveRec = false;
    {
        std::lock_guard g(d->mtx);
        secondary = d->mbus.secondary;
        primary = d->unitId;
        sel = mbus::selectionExact(d->mbus.id,
                                   mbus::manValid(d->mbus.man) ? mbus::manEncode(d->mbus.man)
                                                               : uint16_t(0xFFFF),
                                   d->mbus.version, d->mbus.medium);
        if (c.record < d->mbusRecords.size()) {
            rec = d->mbusRecords.at(c.record);
            haveRec = true;
        }
    }

    // Что посылаем — собираем до того, как занимать линию: ошибку в значении
    // лучше сказать сразу, а не после выбора прибора.
    std::vector<uint8_t> data;
    std::string what;
    switch (c.kind) {
        case PCMD_MBUS_RESET:
            what = "сброс (SND_NKE)";
            break;
        case PCMD_MBUS_APP_RESET:
            data = {mbus::CI_APP_RESET};
            what = "сброс прикладного уровня";
            break;
        case PCMD_MBUS_SET_ADDRESS:
            if (c.newAddress > mbus::ADDR_MAX_PRIMARY) {
                q.report(c.id, PCS_FAILED, "первичный адрес — от 0 до 250");
                return;
            }
            data = {mbus::CI_DATA_SEND, 0x01, mbus::VIF_BUS_ADDRESS, c.newAddress};
            what = "смена адреса на " + std::to_string(c.newAddress);
            break;
        case PCMD_MBUS_WRITE: {
            if (!haveRec) { q.report(c.id, PCS_FAILED, "такой записи у прибора нет"); return; }
            if ((rec.dataCode & 0x0F) == mbus::DC_VARIABLE) {
                q.report(c.id, PCS_FAILED, "строку послать нельзя — только число или дату");
                return;
            }
            MbusRecord tmp = rec;
            tmp.bind.enabled = false;
            tmp.value = c.value;
            mbus::Record w;
            std::string err;
            std::vector<uint8_t> bytes;
            if (!mbusToWire(*d, tmp, w, err) || !mbus::encodeRecord(w, bytes, err)) {
                q.report(c.id, PCS_FAILED, "значение не кодируется: " + err);
                return;
            }
            data.push_back(mbus::CI_DATA_SEND);
            data.insert(data.end(), bytes.begin(), bytes.end());
            what = mbus::recordName(w) + " = " + mbus::recordValueText(w);
            break;
        }
        default:
            q.report(c.id, PCS_FAILED, "это не команда M-Bus");
            return;
    }

    uint8_t addr = primary;
    if (secondary) {
        const int r = select(ch, sel);
        if (r != 1) {
            q.report(c.id, PCS_FAILED, r == 2 ? "под вторичный адрес подходят несколько приборов"
                                              : "прибор не ответил на выбор");
            return;
        }
        addr = mbus::ADDR_NETWORK;
    }

    bool ok = false;
    if (c.kind == PCMD_MBUS_RESET) {
        bool garbage = false;
        ok = snd_nke(ch, addr, garbage);
        st.fcb = false;              // после сброса счёт FCB начинается заново
        st.inited = true;
    } else {
        const int tries = (ctx_.cfg.retries > 0 ? ctx_.cfg.retries : 0) + 1;
        st.fcb = !st.fcb;
        for (int i = 0; i < tries && !ok && !stop() && ch.alive(); ++i) {
            const uint8_t cc = uint8_t(mbus::C_SND_UD | (st.fcb ? mbus::C_FCB : 0));
            if (!sendLong(ch, cc, addr, data, "SND_UD, адрес " + std::to_string(addr) + ": " + what))
                break;
            iec::Ft12Frame f;
            bool garbage = false;
            if (waitFrame(ch, f, ctx_.cfg.responseTimeoutMs, &garbage) &&
                f.kind == iec::Ft12Frame::K_SINGLE && !garbage)
                ok = true;
            else
                ctx_.stats.errTimeout.fetch_add(1);   // повтор — с тем же FCB
        }
    }

    if (!ok) {
        q.report(c.id, PCS_FAILED, what + ": прибор не подтвердил");
        note("Команда «" + what + "» не подтверждена", TF_TIMEOUT);
        return;
    }

    std::string result = what + ": подтверждено (E5)";
    if (c.kind == PCMD_MBUS_SET_ADDRESS) {
        // Мастер обязан пойти за прибором на новый адрес — иначе следующий
        // опрос уйдёт в пустоту.
        std::lock_guard g(d->mtx);
        if (!secondary) {
            d->unitId = c.newAddress;
            result += "; опрос переведён на новый адрес";
        }
        ++d->defineSeq;
    }
    q.report(c.id, PCS_OK, result);
    note("Команда: " + result);

    // Записали значение — сразу перечитать, чтобы в окне было видно, что
    // прибор его принял, а не ждать следующего обхода.
    if (c.kind == PCMD_MBUS_WRITE) readDevice(ch, *d);
}

void MbusSession::masterLoop(IChannel& ch) {
    while (!stop() && ch.alive()) {
        int mode = MBSCAN_NONE;
        {
            std::lock_guard g(ctx_.shared.mbusScan.mtx);
            mode = ctx_.shared.mbusScan.request;
            ctx_.shared.mbusScan.request = MBSCAN_NONE;
        }
        if (mode != MBSCAN_NONE) {
            runScan(ch, mode);
            continue;
        }

        for (SlaveDevice* d : linkDevices()) {
            if (stop() || !ch.alive()) return;
            {
                std::lock_guard g(ctx_.shared.mbusScan.mtx);
                if (ctx_.shared.mbusScan.request != MBSCAN_NONE) break;
            }
            serviceCommands(ch);
            readDevice(ch, *d);
            if (ctx_.cfg.interFrameDelayMs) ctx_.host.sleepMs(ctx_.cfg.interFrameDelayMs);
        }

        const uint32_t pause = ctx_.cfg.mbus.pollMs ? ctx_.cfg.mbus.pollMs : 10000;
        const uint64_t until = nowMicros() + msUs(pause);
        while (!stop() && ch.alive()) {
            {
                std::lock_guard g(ctx_.shared.mbusScan.mtx);
                if (ctx_.shared.mbusScan.request != MBSCAN_NONE) break;
            }
            if (haveCommands()) serviceCommands(ch);
            const uint64_t now = nowMicros();
            if (now >= until) break;
            const uint64_t left = until - now;
            ctx_.host.waitForWork(left > 200000 ? 200000 : left);
        }
    }
}

void MbusSession::run(IChannel& ch) {
    asm_.setAddressSize(1);
    if (ctx_.cfg.role == ROLE_MASTER) {
        masterLoop(ch);
        ctx_.shared.cmds.failAll("связь прервалась — команда не доставлена");
    } else {
        slaveLoop(ch);
    }
}

}  // namespace mb
