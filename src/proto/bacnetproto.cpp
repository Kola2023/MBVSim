#include "bacnetproto.h"

#include "../core/datamodel.h"
#include "../core/traffic.h"
#include "../core/version.h"
#include "../io/socket.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <ctime>

namespace mb {

using namespace bac;

namespace {

inline uint64_t msUs(uint32_t ms) { return uint64_t(ms) * 1000ull; }

std::string fmt(const char* f, unsigned a) {
    char b[160];
    std::snprintf(b, sizeof(b), f, a);
    return b;
}

// Протокол, который мы объявляем. Ревизия 14 — та, в которой уже есть всё,
// чем мы пользуемся, и нет того, что мы честно не умеем.
constexpr uint32_t kProtocolVersion  = 1;
constexpr uint32_t kProtocolRevision = 14;
constexpr uint32_t kMaxApdu          = 1476;
constexpr uint32_t kApduTimeoutMs    = 3000;
constexpr size_t   kMaxSubs          = 64;

// Как значение presentValue кодируется у объекта этого типа.
void encodePv(Bytes& o, uint16_t type, double v) {
    if (bacIsAnalog(type))      appReal(o, float(v));
    else if (bacIsBinary(type)) appEnum(o, v != 0.0 ? 1u : 0u);
    else                        appUnsigned(o, uint32_t(v < 0 ? 0 : std::lround(v)));
}

bool pvTypeOk(uint16_t type, uint8_t tag) {
    if (bacIsAnalog(type)) return tag == AT_REAL;
    if (bacIsBinary(type)) return tag == AT_ENUM;
    return tag == AT_UNSIGNED;
}

void nowDateTime(uint8_t d[4], uint8_t t[4]) {
    const std::time_t tt = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    d[0] = uint8_t(tm.tm_year);
    d[1] = uint8_t(tm.tm_mon + 1);
    d[2] = uint8_t(tm.tm_mday);
    d[3] = uint8_t(tm.tm_wday == 0 ? 7 : tm.tm_wday);   // 1 — понедельник
    t[0] = uint8_t(tm.tm_hour);
    t[1] = uint8_t(tm.tm_min);
    t[2] = uint8_t(tm.tm_sec);
    t[3] = 0;
}

std::string addrText(const BacnetSession::Addr& a) {
    std::string s = udpPeerText(a.peer);
    if (a.net) {
        s += fmt(", сеть %u, адрес ", a.net);
        char b[4];
        for (uint8_t x : a.mac) {
            std::snprintf(b, sizeof(b), "%02X", x);
            s += b;
        }
    }
    return s;
}

}  // namespace

// =================================================================== Общее ===
void BacnetSession::note(const std::string& text, uint16_t flags) {
    ctx_.log.addNote(ctx_.cfg.id, (flags & TF_LINK_ERROR) ? DIR_ERR : DIR_INFO, text.c_str(), flags);
}

void BacnetSession::logPacket(uint8_t dir, const NetPeer& peer, const uint8_t* p, size_t n,
                              uint16_t flags) {
    const std::string text = (dir == DIR_TX ? "→ " : "← ") + udpPeerText(peer) + "  " +
                             packetText(p, n);
    ctx_.log.add(ctx_.cfg.id, dir, ctx_.cfg.mode, ctx_.cfg.role, p, n, uint16_t(flags | TF_IEC),
                 0, 0, 0, text.c_str());
}

std::vector<SlaveDevice*> BacnetSession::linkDevices() {
    std::vector<SlaveDevice*> out;
    for (auto& d : ctx_.proj.devices) {
        if (!d->enabled) continue;
        if (d->linkId != -1 && d->linkId != ctx_.cfg.id) continue;
        out.push_back(d.get());
    }
    return out;
}

bool BacnetSession::send(const Addr& to, bool broadcast, const Bytes& apdu, bool expectReply) {
    Npdu n;
    n.expectReply = expectReply;
    if (to.net) {
        n.hasDst = true;
        n.dnet = to.net;
        n.dadr = to.mac;
        n.hop = 255;
    }
    Bytes np;
    buildNpdu(np, n);
    np.insert(np.end(), apdu.begin(), apdu.end());
    const Bytes pkt = buildBvll(broadcast ? BVLC_ORIGINAL_BROADCAST : BVLC_ORIGINAL_UNICAST, np);
    const NetPeer& dst = broadcast ? bcast_ : to.peer;
    if (dg_->sendTo(pkt.data(), int(pkt.size()), dst) < 0) {
        note(std::string("Не удалось передать: ") + ch_->lastError(), TF_LINK_ERROR);
        ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (broadcast) {
        lastBcast_ = pkt;
        lastBcastUs_ = nowMicros();
    }
    ctx_.stats.tx.fetch_add(1, std::memory_order_relaxed);
    logPacket(DIR_TX, dst, pkt.data(), pkt.size(), broadcast ? TF_BROADCAST : 0);
    return true;
}

bool BacnetSession::receive(int timeoutMs, Packet& pk) {
    uint8_t buf[1600];
    NetPeer from;
    const int n = dg_->recvFrom(buf, sizeof(buf), timeoutMs, from);
    if (n <= 0) return false;

    // Своя же широковещательная посылка вернулась — это не собеседник.
    if (from.port == dg_->localPort() && !lastBcast_.empty() &&
        size_t(n) == lastBcast_.size() && nowMicros() - lastBcastUs_ < 2000000ull &&
        std::equal(lastBcast_.begin(), lastBcast_.end(), buf))
        return false;

    ctx_.stats.rx.fetch_add(1, std::memory_order_relaxed);
    uint8_t func = 0;
    size_t off = 0;
    uint32_t fip = 0;
    uint16_t fport = 0;
    if (!parseBvll(buf, size_t(n), func, off, fip, fport)) {
        ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
        logPacket(DIR_RX, from, buf, size_t(n), TF_LEN_ERROR);
        return false;
    }
    logPacket(DIR_RX, from, buf, size_t(n), func == BVLC_ORIGINAL_BROADCAST ? TF_BROADCAST : 0);

    pk = Packet();
    pk.from.peer = from;
    switch (func) {
        case BVLC_ORIGINAL_UNICAST:   break;
        case BVLC_ORIGINAL_BROADCAST: pk.broadcast = true; break;
        case BVLC_FORWARDED_NPDU:
            // От BBMD: отвечать надо исходному отправителю, а не BBMD.
            pk.from.peer.ip = fip;
            pk.from.peer.port = fport;
            pk.broadcast = true;
            break;
        default:
            // Регистрация внешних устройств и таблицы BBMD — не наша работа:
            // мы не BBMD. Молчим, как молчит обычный прибор.
            return false;
    }
    size_t aoff = 0;
    if (!parseNpdu(buf + off, size_t(n) - off, pk.npdu, aoff)) {
        ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    if (pk.npdu.netMsg) return false;   // сетевые сообщения — для маршрутизаторов
    // Адресовано в другую сеть: мы не маршрутизатор.
    if (pk.npdu.hasDst && pk.npdu.dnet != 0xFFFF) return false;
    if (pk.npdu.hasSrc) {
        pk.from.net = pk.npdu.snet;
        pk.from.mac = pk.npdu.sadr;
    }
    const size_t a = off + aoff;
    if (!parseApdu(buf + a, size_t(n) - a, pk.apdu)) {
        ctx_.stats.errOther.fetch_add(1, std::memory_order_relaxed);
        return false;
    }
    // Поля службы лежат в buf — держим их копию в самом пакете.
    pk.body.assign(pk.apdu.data, pk.apdu.data + pk.apdu.len);
    pk.apdu.data = pk.body.data();
    pk.isApdu = true;
    return true;
}

// =================================================================== Slave ===
SlaveDevice* BacnetSession::serverDevice() {
    const auto ds = linkDevices();
    return ds.empty() ? nullptr : ds.front();
}

void BacnetSession::sendIAm(SlaveDevice& d, const Addr* also) {
    IAm a;
    {
        std::lock_guard g(d.mtx);
        a.device = objId(OT_DEVICE, d.bacnet.instance);
        a.vendor = d.bacnet.vendorId;
    }
    a.maxApdu = kMaxApdu;
    a.segmentation = SEG_NONE;
    Bytes apdu;
    apduUnconfirmed(apdu, SU_I_AM);
    encIAm(apdu, a);
    send(Addr(), true, apdu, false);
    // Спрашивающий сидит не на порту BACnet (второе окно на этом же
    // компьютере, клиент на порту 47809) — широковещательный ответ до него не
    // дойдёт. Ему — ещё и лично.
    if (also && (also->peer.port != bcast_.port || also->net)) send(*also, false, apdu, false);
}

void BacnetSession::replyError(const Packet& pk, uint32_t cls, uint32_t code) {
    Bytes o;
    apduError(o, pk.apdu.invokeId, pk.apdu.service, cls, code);
    send(pk.from, false, o, false);
}

void BacnetSession::replyReject(const Packet& pk, uint8_t reason) {
    Bytes o;
    apduReject(o, pk.apdu.invokeId, reason);
    send(pk.from, false, o, false);
}

void BacnetSession::replyAbort(const Packet& pk, uint8_t reason) {
    Bytes o;
    apduAbort(o, pk.apdu.invokeId, true, reason);
    send(pk.from, false, o, false);
}

void BacnetSession::replyAck(const Packet& pk, const Bytes& body) {
    Bytes o;
    apduComplexAck(o, pk.apdu.invokeId, pk.apdu.service);
    o.insert(o.end(), body.begin(), body.end());
    uint32_t limit = maxApduFromCode(pk.apdu.maxApdu);
    if (limit > kMaxApdu) limit = kMaxApdu;
    if (o.size() > limit) {
        replyAbort(pk, ABORT_SEGMENTATION_NOT_SUPPORTED);
        return;
    }
    send(pk.from, false, o, false);
}

bool BacnetSession::objectExists(const SlaveDevice& d, uint32_t obj) {
    const uint16_t t = objType(obj);
    if (t == OT_DEVICE)
        return objInstance(obj) == d.bacnet.instance || objInstance(obj) == INSTANCE_MAX;
    return d.bacObjects.find(t, objInstance(obj)) >= 0;
}

std::vector<uint32_t> BacnetSession::propList(const SlaveDevice& d, uint32_t obj, bool all) {
    std::vector<uint32_t> p;
    if (all) p = {PROP_OBJECT_IDENTIFIER, PROP_OBJECT_NAME, PROP_OBJECT_TYPE};
    const uint16_t t = objType(obj);
    if (t == OT_DEVICE) {
        const uint32_t dev[] = {
            PROP_SYSTEM_STATUS, PROP_VENDOR_NAME, PROP_VENDOR_IDENTIFIER, PROP_MODEL_NAME,
            PROP_FIRMWARE_REVISION, PROP_APP_SOFTWARE_VERSION, PROP_DESCRIPTION,
            PROP_PROTOCOL_VERSION, PROP_PROTOCOL_REVISION, PROP_PROTOCOL_SERVICES,
            PROP_PROTOCOL_OBJECT_TYPES, PROP_OBJECT_LIST, PROP_MAX_APDU_LENGTH,
            PROP_SEGMENTATION, PROP_APDU_TIMEOUT, PROP_NUMBER_OF_APDU_RETRIES,
            PROP_DEVICE_ADDRESS_BINDING, PROP_DATABASE_REVISION, PROP_LOCAL_DATE, PROP_LOCAL_TIME,
        };
        p.insert(p.end(), std::begin(dev), std::end(dev));
    } else {
        const int i = d.bacObjects.find(t, objInstance(obj));
        if (i < 0) return p;
        const BacObject& o = d.bacObjects.at(size_t(i));
        const uint32_t common[] = {PROP_PRESENT_VALUE, PROP_DESCRIPTION, PROP_STATUS_FLAGS,
                                   PROP_EVENT_STATE, PROP_OUT_OF_SERVICE};
        p.insert(p.end(), std::begin(common), std::end(common));
        if (bacIsAnalog(t)) {
            p.push_back(PROP_UNITS);
            p.push_back(PROP_COV_INCREMENT);
        } else if (bacIsBinary(t)) {
            if (t != OT_BINARY_VALUE) p.push_back(PROP_POLARITY);
            p.push_back(PROP_ACTIVE_TEXT);
            p.push_back(PROP_INACTIVE_TEXT);
        } else {
            p.push_back(PROP_NUMBER_OF_STATES);
            if (!o.stateText.empty()) p.push_back(PROP_STATE_TEXT);
        }
        if (bacIsCommandable(o)) {
            p.push_back(PROP_PRIORITY_ARRAY);
            p.push_back(PROP_RELINQUISH_DEFAULT);
        }
    }
    if (all) p.push_back(PROP_PROPERTY_LIST);
    return p;
}

bool BacnetSession::readProp(SlaveDevice& d, uint32_t obj, const PropRef& ref, Bytes& out,
                             uint32_t& cls, uint32_t& code) {
    out.clear();
    cls = EC_OBJECT;
    code = ERR_UNKNOWN_OBJECT;
    if (!objectExists(d, obj)) return false;
    const uint16_t t = objType(obj);
    const bool isDev = (t == OT_DEVICE);
    const uint32_t realId = isDev ? objId(OT_DEVICE, d.bacnet.instance) : obj;
    const BacObject* o = nullptr;
    if (!isDev) o = &d.bacObjects.at(size_t(d.bacObjects.find(t, objInstance(obj))));

    // Свойство должно быть в списке объекта (плюс три обязательных).
    const std::vector<uint32_t> known = propList(d, obj, true);
    if (std::find(known.begin(), known.end(), ref.prop) == known.end()) {
        cls = EC_PROPERTY;
        code = ERR_UNKNOWN_PROPERTY;
        return false;
    }

    // Массивы: индекс 0 — длина, 1…N — элемент.
    auto arrayOf = [&](size_t count, auto&& element) -> bool {
        if (ref.index == NO_INDEX) {
            for (size_t i = 0; i < count; ++i) element(i);
            return true;
        }
        if (ref.index == 0) { appUnsigned(out, uint32_t(count)); return true; }
        if (ref.index > count) {
            cls = EC_PROPERTY;
            code = ERR_INVALID_ARRAY_INDEX;
            return false;
        }
        element(size_t(ref.index - 1));
        return true;
    };
    const bool isArray = ref.prop == PROP_OBJECT_LIST || ref.prop == PROP_PRIORITY_ARRAY ||
                         ref.prop == PROP_STATE_TEXT || ref.prop == PROP_PROPERTY_LIST;
    if (!isArray && ref.index != NO_INDEX) {
        cls = EC_PROPERTY;
        code = ERR_PROPERTY_IS_NOT_AN_ARRAY;
        return false;
    }

    switch (ref.prop) {
        case PROP_OBJECT_IDENTIFIER: appObjId(out, realId); return true;
        case PROP_OBJECT_NAME:       appString(out, isDev ? d.name : o->name); return true;
        case PROP_OBJECT_TYPE:       appEnum(out, t); return true;
        case PROP_DESCRIPTION:       appString(out, isDev ? d.bacnet.description : o->description); return true;
        case PROP_PROPERTY_LIST: {
            const std::vector<uint32_t> pl = propList(d, obj, false);
            return arrayOf(pl.size(), [&](size_t i) { appEnum(out, pl[i]); });
        }
        default: break;
    }

    if (isDev) {
        switch (ref.prop) {
            case PROP_SYSTEM_STATUS:          appEnum(out, 0); return true;   // operational
            case PROP_VENDOR_NAME:            appString(out, d.bacnet.vendorName); return true;
            case PROP_VENDOR_IDENTIFIER:      appUnsigned(out, d.bacnet.vendorId); return true;
            case PROP_MODEL_NAME:             appString(out, d.bacnet.modelName); return true;
            case PROP_FIRMWARE_REVISION:      appString(out, MBVSIM_VERSION); return true;
            case PROP_APP_SOFTWARE_VERSION:   appString(out, "MBVSim " MBVSIM_VERSION); return true;
            case PROP_PROTOCOL_VERSION:       appUnsigned(out, kProtocolVersion); return true;
            case PROP_PROTOCOL_REVISION:      appUnsigned(out, kProtocolRevision); return true;
            case PROP_PROTOCOL_SERVICES: {
                std::vector<bool> b(SS_BITS, false);
                b[SS_READ_PROPERTY] = b[SS_RPM] = b[SS_WRITE_PROPERTY] = true;
                b[SS_SUBSCRIBE_COV] = b[SS_WHO_IS] = true;
                appBits(out, b);
                return true;
            }
            case PROP_PROTOCOL_OBJECT_TYPES: {
                std::vector<bool> b(OT_BITS, false);
                for (uint16_t x : {OT_ANALOG_INPUT, OT_ANALOG_OUTPUT, OT_ANALOG_VALUE,
                                   OT_BINARY_INPUT, OT_BINARY_OUTPUT, OT_BINARY_VALUE, OT_DEVICE,
                                   OT_MULTISTATE_INPUT, OT_MULTISTATE_OUTPUT, OT_MULTISTATE_VALUE})
                    b[x] = true;
                appBits(out, b);
                return true;
            }
            case PROP_OBJECT_LIST: {
                const auto& all = d.bacObjects.all();
                return arrayOf(all.size() + 1, [&](size_t i) {
                    appObjId(out, i == 0 ? realId : objId(all[i - 1].type, all[i - 1].instance));
                });
            }
            case PROP_MAX_APDU_LENGTH:        appUnsigned(out, kMaxApdu); return true;
            case PROP_SEGMENTATION:           appEnum(out, SEG_NONE); return true;
            case PROP_APDU_TIMEOUT:           appUnsigned(out, kApduTimeoutMs); return true;
            case PROP_NUMBER_OF_APDU_RETRIES: appUnsigned(out, 3); return true;
            case PROP_DEVICE_ADDRESS_BINDING: return true;   // пустой список
            case PROP_DATABASE_REVISION:      appUnsigned(out, uint32_t(d.bacObjects.size() + 1)); return true;
            case PROP_LOCAL_DATE:
            case PROP_LOCAL_TIME: {
                uint8_t dt[4], tm[4];
                nowDateTime(dt, tm);
                if (ref.prop == PROP_LOCAL_DATE) appDate(out, dt);
                else                             appTime(out, tm);
                return true;
            }
            default: break;
        }
    } else {
        bool ok = true;
        const double pv = bacPresentValue(d, *o, &ok);
        switch (ref.prop) {
            case PROP_PRESENT_VALUE: encodePv(out, t, pv); return true;
            case PROP_STATUS_FLAGS: {
                std::vector<bool> b(4, false);
                b[SF_FAULT] = !ok;
                b[SF_OUT_OF_SERVICE] = o->outOfService;
                appBits(out, b);
                return true;
            }
            case PROP_EVENT_STATE:     appEnum(out, 0); return true;   // normal
            case PROP_OUT_OF_SERVICE:  appBool(out, o->outOfService); return true;
            case PROP_UNITS:           appEnum(out, o->units); return true;
            case PROP_COV_INCREMENT:   appReal(out, o->covIncrement); return true;
            case PROP_POLARITY:        appEnum(out, 0); return true;   // normal
            case PROP_ACTIVE_TEXT:     appString(out, o->activeText); return true;
            case PROP_INACTIVE_TEXT:   appString(out, o->inactiveText); return true;
            case PROP_NUMBER_OF_STATES: appUnsigned(out, o->states); return true;
            case PROP_STATE_TEXT:
                return arrayOf(o->stateText.size(), [&](size_t i) { appString(out, o->stateText[i]); });
            case PROP_PRIORITY_ARRAY:
                return arrayOf(16, [&](size_t i) {
                    if (o->paSet[i]) encodePv(out, t, o->pa[i]);
                    else             appNull(out);
                });
            case PROP_RELINQUISH_DEFAULT: encodePv(out, t, o->relinquishDefault); return true;
            default: break;
        }
    }
    cls = EC_PROPERTY;
    code = ERR_UNKNOWN_PROPERTY;
    return false;
}

bool BacnetSession::writeProp(SlaveDevice& d, const WriteProp& w, uint32_t& cls, uint32_t& code) {
    cls = EC_OBJECT;
    code = ERR_UNKNOWN_OBJECT;
    if (!objectExists(d, w.obj)) return false;
    cls = EC_PROPERTY;
    const uint16_t t = objType(w.obj);
    const std::vector<uint32_t> known = propList(d, w.obj, true);
    if (std::find(known.begin(), known.end(), w.ref.prop) == known.end()) {
        code = ERR_UNKNOWN_PROPERTY;
        return false;
    }
    if (t == OT_DEVICE) { code = ERR_WRITE_ACCESS_DENIED; return false; }
    BacObject& o = d.bacObjects.at(size_t(d.bacObjects.find(t, objInstance(w.obj))));

    std::vector<AppValue> vs;
    if (!decodeValues(w.value, vs) || vs.size() != 1) { code = ERR_INVALID_DATA_TYPE; return false; }
    const AppValue& v = vs[0];

    const bool arrayProp = w.ref.prop == PROP_PRIORITY_ARRAY || w.ref.prop == PROP_STATE_TEXT ||
                           w.ref.prop == PROP_PROPERTY_LIST;
    if (!arrayProp && w.ref.index != NO_INDEX) { code = ERR_PROPERTY_IS_NOT_AN_ARRAY; return false; }

    switch (w.ref.prop) {
        case PROP_PRESENT_VALUE: {
            const bool isNull = (v.tag == AT_NULL);
            if (!isNull && !pvTypeOk(t, v.tag)) { code = ERR_INVALID_DATA_TYPE; return false; }
            double x = 0;
            if (!isNull) appNumber(v, x);
            return bacWritePresent(d, o, x, isNull, w.priority, code);
        }
        case PROP_OUT_OF_SERVICE:
            if (v.tag != AT_BOOL) { code = ERR_INVALID_DATA_TYPE; return false; }
            if (v.b && !o.outOfService) {
                // Вне работы значение держится своё — начинаем с того, что было.
                o.value = bacPresentValue(d, o);
            }
            o.outOfService = v.b;
            return true;
        case PROP_COV_INCREMENT:
            if (v.tag != AT_REAL) { code = ERR_INVALID_DATA_TYPE; return false; }
            if (!(v.r >= 0) || !std::isfinite(v.r)) { code = ERR_VALUE_OUT_OF_RANGE; return false; }
            o.covIncrement = float(v.r);
            return true;
        case PROP_DESCRIPTION:
            if (v.tag != AT_STRING) { code = ERR_INVALID_DATA_TYPE; return false; }
            o.description = v.s;
            return true;
        case PROP_RELINQUISH_DEFAULT: {
            if (!pvTypeOk(t, v.tag)) { code = ERR_INVALID_DATA_TYPE; return false; }
            double x = 0;
            appNumber(v, x);
            if ((bacIsBinary(t) && x != 0 && x != 1) ||
                (bacIsMultistate(t) && (x < 1 || x > o.states))) {
                code = ERR_VALUE_OUT_OF_RANGE;
                return false;
            }
            o.relinquishDefault = x;
            if (!o.bind.enabled || o.outOfService) return true;
            // Отпущено всё — новое значение по умолчанию сразу становится выходом.
            if (bacActivePriority(o) == 0) {
                uint32_t e = 0;
                const bool keep = o.acceptWrite;
                o.acceptWrite = true;
                o.paSet[15] = false;
                bacWritePresent(d, o, 0, true, 16, e);
                o.acceptWrite = keep;
            }
            return true;
        }
        default:
            code = ERR_WRITE_ACCESS_DENIED;
            return false;
    }
}

void BacnetSession::onSubscribe(SlaveDevice& d, const Packet& pk) {
    SubscribeCov s;
    if (!decSubscribeCov(pk.apdu.data, pk.apdu.len, s)) {
        replyReject(pk, REJ_INVALID_TAG);
        return;
    }
    {
        std::lock_guard g(d.mtx);
        if (!objectExists(d, s.obj)) {
            replyError(pk, EC_OBJECT, ERR_UNKNOWN_OBJECT);
            return;
        }
    }
    if (objType(s.obj) == OT_DEVICE) {
        replyError(pk, EC_OBJECT, ERR_OPTIONAL_NOT_SUPPORTED);
        return;
    }
    auto same = [&](const Sub& x) {
        return x.to.peer == pk.from.peer && x.to.net == pk.from.net && x.to.mac == pk.from.mac &&
               x.processId == s.processId && x.obj == s.obj;
    };
    for (size_t i = 0; i < subs_.size(); ++i) {
        if (same(subs_[i])) {
            subs_.erase(subs_.begin() + long(i));
            break;
        }
    }
    if (!s.cancel) {
        if (subs_.size() >= kMaxSubs) {
            replyError(pk, EC_RESOURCES, ERR_OTHER);
            return;
        }
        Sub x;
        x.to = pk.from;
        x.processId = s.processId;
        x.obj = s.obj;
        x.confirmed = s.confirmed;
        x.expiresUs = s.lifetime ? nowMicros() + uint64_t(s.lifetime) * 1000000ull : 0;
        subs_.push_back(x);
    }
    Bytes o;
    apduSimpleAck(o, pk.apdu.invokeId, SC_SUBSCRIBE_COV);
    send(pk.from, false, o, false);
    // Первое уведомление — сразу после подписки: так требует стандарт, и так
    // клиент узнаёт текущее значение, не спрашивая.
    if (!s.cancel) covService(d, false);
}

void BacnetSession::covService(SlaveDevice& d, bool) {
    const uint64_t now = nowMicros();
    for (size_t i = 0; i < subs_.size();) {
        if (subs_[i].expiresUs && now >= subs_[i].expiresUs) subs_.erase(subs_.begin() + long(i));
        else ++i;
    }
    for (Sub& s : subs_) {
        CovNotification c;
        double pv = 0;
        uint8_t flags = 0;
        {
            std::lock_guard g(d.mtx);
            const int i = d.bacObjects.find(objType(s.obj), objInstance(s.obj));
            if (i < 0) continue;
            const BacObject& o = d.bacObjects.at(size_t(i));
            bool ok = true;
            pv = bacPresentValue(d, o, &ok);
            if (!ok) flags |= 1u << SF_FAULT;
            if (o.outOfService) flags |= 1u << SF_OUT_OF_SERVICE;
            bool changed = !s.sent || flags != s.lastFlags;
            if (!changed) {
                if (bacIsAnalog(o.type)) {
                    const double inc = o.covIncrement;
                    changed = inc > 0 ? std::fabs(pv - s.lastPv) >= inc : pv != s.lastPv;
                } else {
                    changed = pv != s.lastPv;
                }
            }
            if (!changed) continue;
            c.device = objId(OT_DEVICE, d.bacnet.instance);
            PropValue a;
            a.ref.prop = PROP_PRESENT_VALUE;
            encodePv(a.value, o.type, pv);
            PropValue b;
            b.ref.prop = PROP_STATUS_FLAGS;
            std::vector<bool> bits(4, false);
            bits[SF_FAULT] = (flags >> SF_FAULT) & 1;
            bits[SF_OUT_OF_SERVICE] = (flags >> SF_OUT_OF_SERVICE) & 1;
            appBits(b.value, bits);
            c.values = {a, b};
        }
        c.processId = s.processId;
        c.obj = s.obj;
        c.timeRemaining = s.expiresUs ? uint32_t((s.expiresUs - now) / 1000000ull) : 0;
        Bytes o;
        if (s.confirmed) {
            apduConfirmed(o, invoke_++, SC_CONFIRMED_COV_NOTIFICATION, maxApduCode(kMaxApdu));
        } else {
            apduUnconfirmed(o, SU_COV_NOTIFICATION);
        }
        encCovNotification(o, c);
        send(s.to, false, o, s.confirmed);
        s.sent = true;
        s.lastPv = pv;
        s.lastFlags = flags;
    }
}

void BacnetSession::onConfirmed(SlaveDevice& d, const Packet& pk) {
    const Apdu& a = pk.apdu;
    if (a.seg) {
        replyAbort(pk, ABORT_SEGMENTATION_NOT_SUPPORTED);
        return;
    }
    switch (a.service) {
        case SC_READ_PROPERTY: {
            ReadProp rp;
            if (!decReadProp(a.data, a.len, rp)) { replyReject(pk, REJ_INVALID_TAG); return; }
            ReadPropAck ack;
            uint32_t cls = 0, code = 0;
            bool ok;
            {
                std::lock_guard g(d.mtx);
                ok = readProp(d, rp.obj, rp.ref, ack.value, cls, code);
                ack.obj = objType(rp.obj) == OT_DEVICE ? objId(OT_DEVICE, d.bacnet.instance) : rp.obj;
            }
            if (!ok) { replyError(pk, cls, code); return; }
            ack.ref = rp.ref;
            Bytes body;
            encReadPropAck(body, ack);
            replyAck(pk, body);
            return;
        }
        case SC_READ_PROPERTY_MULTIPLE: {
            std::vector<ReadAccessSpec> specs;
            if (!decRpm(a.data, a.len, specs)) { replyReject(pk, REJ_INVALID_TAG); return; }
            Bytes body;
            {
                std::lock_guard g(d.mtx);
                for (const ReadAccessSpec& s : specs) {
                    ReadAccessResult res;
                    const bool exists = objectExists(d, s.obj);
                    res.obj = (exists && objType(s.obj) == OT_DEVICE)
                                  ? objId(OT_DEVICE, d.bacnet.instance) : s.obj;
                    for (const PropRef& ref : s.props) {
                        std::vector<PropRef> refs;
                        if (ref.prop == PROP_ALL && exists) {
                            for (uint32_t p : propList(d, s.obj, true)) {
                                PropRef r;
                                r.prop = p;
                                refs.push_back(r);
                            }
                        } else {
                            refs.push_back(ref);
                        }
                        for (const PropRef& r : refs) {
                            ReadResult x;
                            x.ref = r;
                            x.ok = readProp(d, s.obj, r, x.value, x.errClass, x.errCode);
                            if (!x.ok) x.value.clear();
                            res.results.push_back(std::move(x));
                        }
                    }
                    encRpmAckOne(body, res);
                }
            }
            replyAck(pk, body);
            return;
        }
        case SC_WRITE_PROPERTY: {
            WriteProp w;
            if (!decWriteProp(a.data, a.len, w)) { replyReject(pk, REJ_INVALID_TAG); return; }
            uint32_t cls = 0, code = 0;
            bool ok;
            {
                std::lock_guard g(d.mtx);
                ok = writeProp(d, w, cls, code);
            }
            if (!ok) { replyError(pk, cls, code); return; }
            Bytes o;
            apduSimpleAck(o, a.invokeId, SC_WRITE_PROPERTY);
            send(pk.from, false, o, false);
            covService(d, false);
            return;
        }
        case SC_SUBSCRIBE_COV:
            onSubscribe(d, pk);
            return;
        default:
            replyReject(pk, REJ_UNRECOGNIZED_SERVICE);
            return;
    }
}

void BacnetSession::onServerPacket(const Packet& pk) {
    SlaveDevice* d = serverDevice();
    if (!d) return;
    const Apdu& a = pk.apdu;
    if (a.type == PDU_UNCONFIRMED) {
        if (a.service == SU_WHO_IS) {
            WhoIs w;
            if (!decWhoIs(a.data, a.len, w)) return;
            uint32_t inst;
            {
                std::lock_guard g(d->mtx);
                inst = d->bacnet.instance;
            }
            if (w.range && (inst < w.low || inst > w.high)) return;
            sendIAm(*d, &pk.from);
        }
        return;   // I-Am, уведомления и прочее серверу не нужны
    }
    if (a.type == PDU_CONFIRMED) {
        if (pk.broadcast) return;   // запрос с подтверждением всем — ошибка отправителя
        onConfirmed(*d, pk);
    }
    // SimpleACK и прочие ответы — на наши подтверждаемые уведомления; видны в мониторе.
}

void BacnetSession::serverLoop() {
    if (SlaveDevice* d = serverDevice()) {
        // Прибор, появившийся в сети, объявляет о себе сам.
        sendIAm(*d, nullptr);
    } else {
        note("На канале нет устройства — отвечать некому. Добавьте устройство с объектами BACnet.");
    }
    while (!stop() && ch_->alive()) {
        Packet pk;
        if (receive(100, pk)) onServerPacket(pk);
        const uint64_t now = nowMicros();
        if (now >= nextCovUs_) {
            nextCovUs_ = now + 200000;
            if (!subs_.empty())
                if (SlaveDevice* d = serverDevice()) covService(*d, false);
        }
    }
}


// ================================================================== Master ===
void BacnetSession::markStale(SlaveDevice& d, const std::string& why) {
    std::lock_guard g(d.mtx);
    for (BacObject& o : d.bacObjects.all()) {
        o.fresh = false;
        if (!why.empty()) o.lastError = why;
    }
}

void BacnetSession::storeValue(SlaveDevice& d, uint32_t obj, const Bytes& value, uint8_t* flags) {
    std::vector<AppValue> vs;
    if (!decodeValues(value, vs) || vs.size() != 1) return;
    std::lock_guard g(d.mtx);
    const int i = d.bacObjects.find(objType(obj), objInstance(obj));
    if (i < 0) return;
    BacObject& o = d.bacObjects.at(size_t(i));
    if (flags) {
        uint8_t f = 0;
        for (size_t b = 0; b < vs[0].bits.size() && b < 4; ++b)
            if (vs[0].bits[b]) f |= uint8_t(1u << b);
        *flags = f;
        o.statusFlags = f;
        return;
    }
    double v = 0;
    if (vs[0].tag == AT_NULL) return;
    if (!appNumber(vs[0], v)) {
        o.lastError = "значение не число: " + appText(vs[0]);
        o.fresh = false;
        return;
    }
    bacStoreValue(d, o, v, nowMicros());
}

void BacnetSession::onIAm(const IAm& a, const Addr& from) {
    const uint32_t inst = objInstance(a.device);
    if (scanning_) {
        BacScanState& s = ctx_.shared.bacScan;
        std::lock_guard g(s.mtx);
        if (inst >= s.low && inst <= s.high) {
            bool dup = false;
            for (const BacFound& f : s.found)
                if (f.instance == inst && f.ip == from.peer.ip && f.port == from.peer.port) dup = true;
            if (!dup) {
                BacFound f;
                f.instance = inst;
                f.ip = from.peer.ip;
                f.port = from.peer.port;
                f.net = from.net;
                f.mac = from.mac;
                f.maxApdu = a.maxApdu;
                f.segmentation = a.segmentation;
                f.vendor = a.vendor;
                s.found.push_back(f);
            }
        }
    }
    // Прибор без адреса в проекте: адрес узнаём из его I-Am.
    for (SlaveDevice* d : linkDevices()) {
        std::lock_guard g(d->mtx);
        if (!d->bacnet.ip.empty() || d->bacnet.instance != inst) continue;
        d->bacnet.ip = udpPeerText(NetPeer{from.peer.ip, 0});
        d->bacnet.ip.resize(d->bacnet.ip.size() - 2);   // без «:0»
        d->bacnet.port = from.peer.port;
        d->bacnet.net = from.net;
        d->bacnet.mac = from.mac;
        d->bacnet.maxApdu = a.maxApdu < 50 ? 50 : a.maxApdu;
    }
}

void BacnetSession::onCov(const CovNotification& c) {
    for (SlaveDevice* d : linkDevices()) {
        {
            std::lock_guard g(d->mtx);
            if (d->bacnet.instance != objInstance(c.device)) continue;
        }
        for (const PropValue& v : c.values) {
            if (v.ref.prop == PROP_PRESENT_VALUE) storeValue(*d, c.obj, v.value, nullptr);
            else if (v.ref.prop == PROP_STATUS_FLAGS) {
                uint8_t f = 0;
                storeValue(*d, c.obj, v.value, &f);
            }
        }
    }
}

void BacnetSession::onUnsolicited(const Packet& pk) {
    const Apdu& a = pk.apdu;
    if (a.type == PDU_UNCONFIRMED) {
        if (a.service == SU_I_AM) {
            IAm i;
            if (decIAm(a.data, a.len, i)) onIAm(i, pk.from);
        } else if (a.service == SU_COV_NOTIFICATION) {
            CovNotification c;
            if (decCovNotification(a.data, a.len, c)) onCov(c);
        }
        return;
    }
    if (a.type == PDU_CONFIRMED && !pk.broadcast) {
        if (a.service == SC_CONFIRMED_COV_NOTIFICATION && !a.seg) {
            CovNotification c;
            if (!decCovNotification(a.data, a.len, c)) { replyReject(pk, REJ_INVALID_TAG); return; }
            onCov(c);
            Bytes o;
            apduSimpleAck(o, a.invokeId, SC_CONFIRMED_COV_NOTIFICATION);
            send(pk.from, false, o, false);
            return;
        }
        // Клиент не прибор: чужие запросы вежливо отклоняем.
        replyReject(pk, REJ_UNRECOGNIZED_SERVICE);
    }
}

void BacnetSession::pump(uint32_t ms) {
    const uint64_t until = nowMicros() + msUs(ms);
    while (!stop() && ch_->alive()) {
        const uint64_t now = nowMicros();
        if (now >= until) return;
        const uint64_t left = (until - now) / 1000;
        Packet pk;
        if (receive(int(left > 100 ? 100 : left + 1), pk)) onUnsolicited(pk);
    }
}

bool BacnetSession::transact(const Addr& to, uint32_t maxApdu, uint8_t service, const Bytes& payload,
                             Bytes& resp, std::string& why, TxFail* fail) {
    TxFail dummy;
    TxFail& f = fail ? *fail : dummy;
    f = TxFail();
    resp.clear();
    const int tries = 1 + (ctx_.cfg.retries > 0 ? ctx_.cfg.retries : 0);
    const uint32_t tmo = ctx_.cfg.responseTimeoutMs ? ctx_.cfg.responseTimeoutMs : 3000;
    for (int t = 0; t < tries; ++t) {
        const uint8_t id = invoke_++;
        Bytes o;
        apduConfirmed(o, id, service, maxApduCode(kMaxApdu));
        o.insert(o.end(), payload.begin(), payload.end());
        if (o.size() > maxApdu) {
            f.kind = TX_LOCAL;
            why = "запрос длиннее, чем принимает прибор";
            return false;
        }
        const uint64_t t0 = nowMicros();
        if (!send(to, false, o, true)) {
            f.kind = TX_LOCAL;
            why = "не удалось передать";
            return false;
        }
        const uint64_t deadline = t0 + msUs(tmo);
        while (!stop() && ch_->alive()) {
            const uint64_t now = nowMicros();
            if (now >= deadline) break;
            const uint64_t left = (deadline - now) / 1000;
            Packet pk;
            if (!receive(int(left > 100 ? 100 : left + 1), pk)) continue;
            const Apdu& a = pk.apdu;
            const bool reply = a.type == PDU_SIMPLE_ACK || a.type == PDU_COMPLEX_ACK ||
                               a.type == PDU_ERROR || a.type == PDU_REJECT || a.type == PDU_ABORT;
            if (!reply || a.invokeId != id || pk.from.peer != to.peer) {
                onUnsolicited(pk);
                continue;
            }
            ctx_.stats.lastRoundTripUs.store(uint32_t(nowMicros() - t0));
            switch (a.type) {
                case PDU_SIMPLE_ACK:
                    return true;
                case PDU_COMPLEX_ACK:
                    if (a.seg) {
                        // Сегменты собирать не умеем — прерываем честно.
                        Bytes ab;
                        apduAbort(ab, id, false, ABORT_SEGMENTATION_NOT_SUPPORTED);
                        send(to, false, ab, false);
                        f.kind = TX_ABORT;
                        f.code = ABORT_SEGMENTATION_NOT_SUPPORTED;
                        why = "прибор ответил сегментами — сегментация не поддерживается";
                        return false;
                    }
                    resp.assign(a.data, a.data + a.len);
                    return true;
                case PDU_ERROR: {
                    ErrorInfo e;
                    decError(a.data, a.len, e);
                    f.kind = TX_ERROR;
                    f.code = e.code;
                    why = "ошибка: " + errorText(e.cls, e.code);
                    ctx_.stats.exceptions.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
                case PDU_REJECT: {
                    f.kind = TX_REJECT;
                    f.code = a.reason;
                    const char* r = rejectName(a.reason);
                    why = std::string("отказ (Reject): ") + (*r ? r : "?");
                    ctx_.stats.exceptions.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
                default: {
                    f.kind = TX_ABORT;
                    f.code = a.reason;
                    const char* r = abortName(a.reason);
                    why = std::string("прервано (Abort): ") + (*r ? r : "?");
                    ctx_.stats.exceptions.fetch_add(1, std::memory_order_relaxed);
                    return false;
                }
            }
        }
        if (stop() || !ch_->alive()) break;
        ctx_.stats.errTimeout.fetch_add(1, std::memory_order_relaxed);
    }
    f.kind = TX_TIMEOUT;
    why = "нет ответа";
    return false;
}

bool BacnetSession::resolve(SlaveDevice& d, DevState& st) {
    std::string ip;
    uint16_t port = DEFAULT_PORT, net = 0;
    Bytes mac;
    uint32_t inst = 0;
    {
        std::lock_guard g(d.mtx);
        ip = d.bacnet.ip;
        port = d.bacnet.port;
        net = d.bacnet.net;
        mac = d.bacnet.mac;
        inst = d.bacnet.instance;
    }
    bool found = false;
    if (ip.empty()) {
        // Адреса нет — спрашиваем Who-Is именно этого номера и ждём I-Am.
        const uint64_t now = nowMicros();
        if (now < st.nextResolveUs) return false;
        st.nextResolveUs = now + 10000000ull;
        WhoIs w;
        w.range = true;
        w.low = w.high = inst;
        Bytes o;
        apduUnconfirmed(o, SU_WHO_IS);
        encWhoIs(o, w);
        send(Addr(), true, o, false);
        pump(ctx_.cfg.responseTimeoutMs ? ctx_.cfg.responseTimeoutMs : 3000);
        std::lock_guard g(d.mtx);
        if (d.bacnet.ip.empty()) return false;
        ip = d.bacnet.ip;
        port = d.bacnet.port;
        net = d.bacnet.net;
        mac = d.bacnet.mac;
        found = true;
    }
    uint32_t a = 0;
    if (!parseIpv4(ip, a)) {
        st.addrOk = false;
        return false;
    }
    st.addr.peer.ip = a;
    st.addr.peer.port = port;
    st.addr.net = net;
    st.addr.mac = mac;
    st.addrOk = true;
    if (found) note("Прибор " + std::to_string(inst) + " найден: " + addrText(st.addr));
    return true;
}

bool BacnetSession::readProps(SlaveDevice& d, DevState& st, uint32_t obj,
                              const std::vector<uint32_t>& props,
                              std::vector<std::pair<uint32_t, Bytes>>& got) {
    got.clear();
    uint32_t maxApdu;
    {
        std::lock_guard g(d.mtx);
        maxApdu = d.bacnet.maxApdu;
    }
    std::string why;
    TxFail f;
    Bytes resp;
    if (st.rpm) {
        ReadAccessSpec s;
        s.obj = obj;
        for (uint32_t p : props) {
            PropRef r;
            r.prop = p;
            s.props.push_back(r);
        }
        Bytes pl;
        encRpm(pl, {s});
        if (transact(st.addr, maxApdu, SC_READ_PROPERTY_MULTIPLE, pl, resp, why, &f)) {
            std::vector<ReadAccessResult> rs;
            if (decRpmAck(resp.data(), resp.size(), rs))
                for (const ReadAccessResult& r : rs)
                    for (const ReadResult& x : r.results)
                        if (x.ok) got.emplace_back(x.ref.prop, x.value);
            return true;
        }
        if (f.kind == TX_TIMEOUT || f.kind == TX_LOCAL) return false;
        if (f.kind == TX_REJECT && f.code == REJ_UNRECOGNIZED_SERVICE) {
            st.rpm = false;
            note("Прибор не знает ReadPropertyMultiple — дальше читаю по одному свойству");
        }
    }
    for (uint32_t p : props) {
        ReadProp rp;
        rp.obj = obj;
        rp.ref.prop = p;
        Bytes pl;
        encReadProp(pl, rp);
        if (transact(st.addr, maxApdu, SC_READ_PROPERTY, pl, resp, why, &f)) {
            ReadPropAck ack;
            if (decReadPropAck(resp.data(), resp.size(), ack)) got.emplace_back(p, ack.value);
        } else if (f.kind == TX_TIMEOUT || f.kind == TX_LOCAL) {
            return false;
        }
    }
    return true;
}

void BacnetSession::readObjectShape(SlaveDevice& d, DevState& st, uint32_t obj) {
    const uint16_t t = objType(obj);
    std::vector<uint32_t> props = {PROP_OBJECT_NAME, PROP_DESCRIPTION};
    if (bacIsAnalog(t)) props.push_back(PROP_UNITS);
    if (bacIsBinary(t)) { props.push_back(PROP_ACTIVE_TEXT); props.push_back(PROP_INACTIVE_TEXT); }
    if (bacIsMultistate(t)) { props.push_back(PROP_NUMBER_OF_STATES); props.push_back(PROP_STATE_TEXT); }
    std::vector<std::pair<uint32_t, Bytes>> got;
    if (!readProps(d, st, obj, props, got)) return;
    std::lock_guard g(d.mtx);
    const int i = d.bacObjects.find(t, objInstance(obj));
    if (i < 0) return;
    BacObject& o = d.bacObjects.at(size_t(i));
    for (const auto& pv : got) {
        std::vector<AppValue> vs;
        if (!decodeValues(pv.second, vs) || vs.empty()) continue;
        switch (pv.first) {
            case PROP_OBJECT_NAME:   if (vs[0].tag == AT_STRING && !vs[0].s.empty()) o.name = vs[0].s; break;
            case PROP_DESCRIPTION:   if (vs[0].tag == AT_STRING) o.description = vs[0].s; break;
            case PROP_UNITS:         if (vs[0].tag == AT_ENUM) o.units = uint16_t(vs[0].u); break;
            case PROP_ACTIVE_TEXT:   if (vs[0].tag == AT_STRING) o.activeText = vs[0].s; break;
            case PROP_INACTIVE_TEXT: if (vs[0].tag == AT_STRING) o.inactiveText = vs[0].s; break;
            case PROP_NUMBER_OF_STATES:
                if (vs[0].tag == AT_UNSIGNED && vs[0].u >= 1 && vs[0].u <= 64) o.states = vs[0].u;
                break;
            case PROP_STATE_TEXT:
                o.stateText.clear();
                for (const AppValue& v : vs)
                    if (v.tag == AT_STRING) o.stateText.push_back(v.s);
                break;
            default: break;
        }
    }
    if (!o.stateText.empty() && o.stateText.size() != o.states) o.states = uint32_t(o.stateText.size());
}

bool BacnetSession::readObjectList(SlaveDevice& d, DevState& st) {
    uint32_t inst, maxApdu;
    {
        std::lock_guard g(d.mtx);
        inst = d.bacnet.instance;
        maxApdu = d.bacnet.maxApdu;
    }
    const uint32_t dev = objId(OT_DEVICE, inst);
    std::vector<uint32_t> ids;
    std::string why;
    TxFail f;
    Bytes resp;
    ReadProp rp;
    rp.obj = dev;
    rp.ref.prop = PROP_OBJECT_LIST;
    Bytes pl;
    encReadProp(pl, rp);
    bool whole = transact(st.addr, maxApdu, SC_READ_PROPERTY, pl, resp, why, &f);
    if (whole) {
        ReadPropAck ack;
        std::vector<AppValue> vs;
        whole = decReadPropAck(resp.data(), resp.size(), ack) && decodeValues(ack.value, vs);
        if (whole)
            for (const AppValue& v : vs)
                if (v.tag == AT_OBJID) ids.push_back(v.u);
    }
    if (!whole) {
        if (f.kind == TX_TIMEOUT || f.kind == TX_LOCAL) {
            markStale(d, why);
            return false;
        }
        // Целиком не влезло — читаем по элементу: сначала длину, потом каждый.
        rp.ref.index = 0;
        pl.clear();
        encReadProp(pl, rp);
        ReadPropAck ack;
        std::vector<AppValue> vs;
        if (!transact(st.addr, maxApdu, SC_READ_PROPERTY, pl, resp, why, &f) ||
            !decReadPropAck(resp.data(), resp.size(), ack) || !decodeValues(ack.value, vs) ||
            vs.empty() || vs[0].tag != AT_UNSIGNED) {
            note("Прибор " + std::to_string(inst) + ": список объектов не прочитан — " + why,
                 TF_EXCEPTION);
            markStale(d, "список объектов не прочитан");
            return false;
        }
        const uint32_t count = vs[0].u > 5000 ? 5000 : vs[0].u;
        for (uint32_t i = 1; i <= count && !stop(); ++i) {
            rp.ref.index = i;
            pl.clear();
            encReadProp(pl, rp);
            if (!transact(st.addr, maxApdu, SC_READ_PROPERTY, pl, resp, why, &f)) {
                if (f.kind == TX_TIMEOUT) { markStale(d, why); return false; }
                continue;
            }
            if (decReadPropAck(resp.data(), resp.size(), ack) && decodeValues(ack.value, vs) &&
                !vs.empty() && vs[0].tag == AT_OBJID)
                ids.push_back(vs[0].u);
        }
    }
    size_t added = 0, skipped = 0;
    std::vector<uint32_t> shapes;
    {
        std::lock_guard g(d.mtx);
        for (uint32_t id : ids) {
            const uint16_t t = objType(id);
            if (t == OT_DEVICE) continue;
            if (!bacSupportedType(t)) { ++skipped; continue; }
            shapes.push_back(id);
            if (d.bacObjects.find(t, objInstance(id)) >= 0) continue;
            BacObject o;
            o.type = t;
            o.instance = objInstance(id);
            o.name = objIdText(id);
            o.commandable = bacIsOutput(t);
            d.bacObjects.add(o);
            ++added;
        }
        d.bacnet.readObjects = false;
        ++d.defineSeq;
    }
    for (uint32_t id : shapes) {
        if (stop()) break;
        readObjectShape(d, st, id);
    }
    std::string msg = "Прибор " + std::to_string(inst) + ": объектов в списке " +
                      std::to_string(ids.size()) + ", новых " + std::to_string(added);
    if (skipped) msg += ", пропущено неподдерживаемых типов " + std::to_string(skipped);
    note(msg);
    return true;
}

void BacnetSession::pollDevice(SlaveDevice& d, DevState& st) {
    std::vector<uint32_t> ids;
    uint32_t maxApdu;
    {
        std::lock_guard g(d.mtx);
        for (const BacObject& o : d.bacObjects.all()) ids.push_back(objId(o.type, o.instance));
        maxApdu = d.bacnet.maxApdu;
    }
    if (ids.empty()) return;
    std::string why;
    TxFail f;
    Bytes resp;

    if (st.rpm) {
        // Сколько объектов в одном запросе: ответ на объект — около 25–30
        // октетов (номер, значение, флаги и теги вокруг).
        size_t chunk = maxApdu > 60 ? (maxApdu - 20) / 32 : 1;
        if (chunk < 1) chunk = 1;
        for (size_t at = 0; at < ids.size() && st.rpm && !stop();) {
            std::vector<ReadAccessSpec> specs;
            for (size_t k = at; k < ids.size() && specs.size() < chunk; ++k) {
                ReadAccessSpec s;
                s.obj = ids[k];
                PropRef a, b;
                a.prop = PROP_PRESENT_VALUE;
                b.prop = PROP_STATUS_FLAGS;
                s.props = {a, b};
                specs.push_back(s);
            }
            Bytes pl;
            encRpm(pl, specs);
            if (!transact(st.addr, maxApdu, SC_READ_PROPERTY_MULTIPLE, pl, resp, why, &f)) {
                if (f.kind == TX_TIMEOUT || f.kind == TX_LOCAL) { markStale(d, why); return; }
                if (f.kind == TX_ABORT && f.code == ABORT_SEGMENTATION_NOT_SUPPORTED && chunk > 1) {
                    chunk = chunk / 2;   // не влезло — половину
                    continue;
                }
                if (f.kind == TX_REJECT && f.code == REJ_UNRECOGNIZED_SERVICE) {
                    st.rpm = false;
                    note("Прибор не знает ReadPropertyMultiple — дальше опрос по ReadProperty");
                    break;
                }
                // Ошибка на весь запрос: отметим объекты и пойдём дальше.
                std::lock_guard g(d.mtx);
                for (const ReadAccessSpec& s : specs) {
                    const int i = d.bacObjects.find(objType(s.obj), objInstance(s.obj));
                    if (i >= 0) {
                        d.bacObjects.at(size_t(i)).fresh = false;
                        d.bacObjects.at(size_t(i)).lastError = why;
                    }
                }
                at += specs.size();
                continue;
            }
            std::vector<ReadAccessResult> rs;
            if (decRpmAck(resp.data(), resp.size(), rs)) {
                for (const ReadAccessResult& r : rs) {
                    for (const ReadResult& x : r.results) {
                        if (x.ok) {
                            if (x.ref.prop == PROP_PRESENT_VALUE) storeValue(d, r.obj, x.value, nullptr);
                            else if (x.ref.prop == PROP_STATUS_FLAGS) {
                                uint8_t fl = 0;
                                storeValue(d, r.obj, x.value, &fl);
                            }
                        } else if (x.ref.prop == PROP_PRESENT_VALUE) {
                            std::lock_guard g(d.mtx);
                            const int i = d.bacObjects.find(objType(r.obj), objInstance(r.obj));
                            if (i >= 0) {
                                d.bacObjects.at(size_t(i)).fresh = false;
                                d.bacObjects.at(size_t(i)).lastError = errorText(x.errClass, x.errCode);
                            }
                        }
                    }
                }
            }
            at += specs.size();
        }
        if (st.rpm) return;
    }

    for (uint32_t id : ids) {
        if (stop()) return;
        ReadProp rp;
        rp.obj = id;
        rp.ref.prop = PROP_PRESENT_VALUE;
        Bytes pl;
        encReadProp(pl, rp);
        if (!transact(st.addr, maxApdu, SC_READ_PROPERTY, pl, resp, why, &f)) {
            if (f.kind == TX_TIMEOUT || f.kind == TX_LOCAL) { markStale(d, why); return; }
            std::lock_guard g(d.mtx);
            const int i = d.bacObjects.find(objType(id), objInstance(id));
            if (i >= 0) {
                d.bacObjects.at(size_t(i)).fresh = false;
                d.bacObjects.at(size_t(i)).lastError = why;
            }
            continue;
        }
        ReadPropAck ack;
        if (decReadPropAck(resp.data(), resp.size(), ack)) storeValue(d, id, ack.value, nullptr);
    }
}

void BacnetSession::subscribeCov(SlaveDevice& d, DevState& st) {
    if (!ctx_.cfg.bacnet.useCov) return;
    std::vector<uint32_t> ids;
    uint32_t maxApdu;
    {
        std::lock_guard g(d.mtx);
        for (const BacObject& o : d.bacObjects.all()) ids.push_back(objId(o.type, o.instance));
        maxApdu = d.bacnet.maxApdu;
    }
    const uint32_t life = ctx_.cfg.bacnet.covLifetimeS ? ctx_.cfg.bacnet.covLifetimeS : 300;
    for (uint32_t id : ids) {
        if (stop()) return;
        const uint64_t now = nowMicros();
        auto it = st.covRenewUs.find(id);
        if (it != st.covRenewUs.end() && now < it->second) continue;
        SubscribeCov s;
        s.processId = ctx_.cfg.bacnet.covProcessId;
        s.obj = id;
        s.confirmed = false;
        s.hasLifetime = true;
        s.lifetime = life;
        Bytes pl, resp;
        encSubscribeCov(pl, s);
        std::string why;
        TxFail f;
        if (transact(st.addr, maxApdu, SC_SUBSCRIBE_COV, pl, resp, why, &f)) {
            // Продлеваем на середине срока — чтобы подписка не истекла между опросами.
            st.covRenewUs[id] = now + uint64_t(life) * 500000ull;
        } else {
            if (f.kind == TX_TIMEOUT || f.kind == TX_LOCAL) return;
            st.covRenewUs[id] = now + uint64_t(life) * 1000000ull;
        }
    }
}

void BacnetSession::runScan() {
    BacScanState& s = ctx_.shared.bacScan;
    WhoIs w;
    {
        std::lock_guard g(s.mtx);
        s.request = false;
        s.running = true;
        s.done = false;
        s.found.clear();
        w.low = s.low;
        w.high = s.high;
        s.progress = "Who-Is отправлен, ждём ответы…";
    }
    w.range = !(w.low == 0 && w.high >= INSTANCE_MAX);
    Bytes o;
    apduUnconfirmed(o, SU_WHO_IS);
    encWhoIs(o, w);
    scanning_ = true;
    send(Addr(), true, o, false);
    // Ответы приходят вразнобой — ждём несколько секунд, пока сеть не затихнет.
    const uint32_t wait = ctx_.cfg.responseTimeoutMs > 3000 ? ctx_.cfg.responseTimeoutMs : 3000;
    for (uint32_t t = 0; t < wait && !stop() && ch_->alive(); t += 250) {
        pump(250);
        std::lock_guard g(s.mtx);
        if (s.cancel) break;
        s.progress = "Ждём ответы… найдено: " + std::to_string(s.found.size());
    }
    scanning_ = false;
    std::lock_guard g(s.mtx);
    s.running = false;
    s.done = true;
    s.progress = s.cancel ? "Поиск прерван. Найдено: " + std::to_string(s.found.size())
                          : "Поиск закончен. Найдено: " + std::to_string(s.found.size());
}

bool BacnetSession::haveCommands() {
    std::lock_guard g(ctx_.shared.cmds.mtx);
    return !ctx_.shared.cmds.pending.empty();
}

void BacnetSession::serviceCommands() {
    ProtoCommand c;
    while (!stop() && ctx_.shared.cmds.take(c)) runCommand(c);
}

void BacnetSession::runCommand(const ProtoCommand& c) {
    ProtoCommandQueue& q = ctx_.shared.cmds;
    SlaveDevice* d = nullptr;
    for (SlaveDevice* x : linkDevices())
        if (x->id == c.deviceId) d = x;
    if (!d) { q.report(c.id, PCS_FAILED, "прибора нет на этом канале"); return; }
    DevState& st = state(*d);
    if (!resolve(*d, st)) { q.report(c.id, PCS_FAILED, "адрес прибора неизвестен: он не ответил на Who-Is"); return; }
    uint32_t maxApdu;
    {
        std::lock_guard g(d->mtx);
        maxApdu = d->bacnet.maxApdu;
    }
    std::string why;
    TxFail f;
    Bytes resp;

    if (c.kind == PCMD_BAC_READ_OBJECTS) {
        q.report(c.id, PCS_SENT, "читаю список объектов…");
        if (readObjectList(*d, st)) q.report(c.id, PCS_OK, "список объектов прочитан");
        else                        q.report(c.id, PCS_FAILED, "список объектов не прочитан");
        return;
    }
    if (c.kind != PCMD_BAC_WRITE) { q.report(c.id, PCS_FAILED, "это не команда BACnet"); return; }

    WriteProp w;
    w.obj = c.objectId;
    w.ref.prop = PROP_PRESENT_VALUE;
    w.priority = c.priority;
    if (c.relinquish) appNull(w.value);
    else              encodePv(w.value, objType(c.objectId), c.value);
    Bytes pl;
    encWriteProp(pl, w);
    if (!transact(st.addr, maxApdu, SC_WRITE_PROPERTY, pl, resp, why, &f)) {
        q.report(c.id, PCS_FAILED, why);
        return;
    }
    // Записано — сразу перечитываем, чтобы показать, что прибор принял на деле:
    // при массиве приоритетов действующее значение может остаться прежним.
    ReadProp rp;
    rp.obj = c.objectId;
    rp.ref.prop = PROP_PRESENT_VALUE;
    pl.clear();
    encReadProp(pl, rp);
    std::string now = "";
    if (transact(st.addr, maxApdu, SC_READ_PROPERTY, pl, resp, why, &f)) {
        ReadPropAck ack;
        if (decReadPropAck(resp.data(), resp.size(), ack)) {
            storeValue(*d, c.objectId, ack.value, nullptr);
            now = "; сейчас " + valuesText(ack.value);
        }
    }
    q.report(c.id, PCS_OK, (c.relinquish ? "приоритет отпущен (SimpleACK)" : "принято прибором (SimpleACK)") + now);
}

void BacnetSession::clientLoop() {
    while (!stop() && ch_->alive()) {
        bool scanReq;
        {
            std::lock_guard g(ctx_.shared.bacScan.mtx);
            scanReq = ctx_.shared.bacScan.request;
        }
        if (scanReq) {
            runScan();
            continue;
        }
        for (SlaveDevice* d : linkDevices()) {
            if (stop() || !ch_->alive()) return;
            serviceCommands();
            DevState& st = state(*d);
            if (!resolve(*d, st)) {
                markStale(*d, "адрес неизвестен: прибор не ответил на Who-Is");
                continue;
            }
            bool needList;
            {
                std::lock_guard g(d->mtx);
                needList = d->bacnet.readObjects || d->bacObjects.empty();
            }
            if (needList && !readObjectList(*d, st)) continue;
            pollDevice(*d, st);
            subscribeCov(*d, st);
            if (ctx_.cfg.interFrameDelayMs) pump(ctx_.cfg.interFrameDelayMs);
        }
        const uint32_t pause = ctx_.cfg.bacnet.pollMs ? ctx_.cfg.bacnet.pollMs : 5000;
        const uint64_t until = nowMicros() + msUs(pause);
        while (!stop() && ch_->alive()) {
            {
                std::lock_guard g(ctx_.shared.bacScan.mtx);
                if (ctx_.shared.bacScan.request) break;
            }
            if (haveCommands()) serviceCommands();
            const uint64_t now = nowMicros();
            if (now >= until) break;
            const uint64_t left = (until - now) / 1000;
            pump(uint32_t(left > 100 ? 100 : left));
        }
    }
}

// =================================================================== Запуск ==
void BacnetSession::run(IChannel& ch) {
    ch_ = &ch;
    dg_ = dynamic_cast<IDatagramChannel*>(&ch);
    if (!dg_) {
        note("BACnet/IP работает только поверх UDP — выберите в канале вид «UDP»", TF_LINK_ERROR);
        ctx_.host.sleepMs(1000);
        return;
    }
    uint32_t ip = 0xFFFFFFFFu;
    if (!parseIpv4(ctx_.cfg.bacnet.broadcast, ip)) {
        note("Широковещательный адрес «" + ctx_.cfg.bacnet.broadcast +
             "» не похож на IPv4 — беру 255.255.255.255", TF_LINK_ERROR);
        ip = 0xFFFFFFFFu;
    }
    bcast_.ip = ip;
    bcast_.port = ctx_.cfg.bacnet.broadcastPort ? ctx_.cfg.bacnet.broadcastPort : DEFAULT_PORT;
    if (ctx_.cfg.role == ROLE_MASTER) {
        clientLoop();
        ctx_.shared.cmds.failAll("связь прервалась — команда не доставлена");
        std::lock_guard g(ctx_.shared.bacScan.mtx);
        ctx_.shared.bacScan.running = false;
    } else {
        serverLoop();
    }
}

}  // namespace mb
