#include "baccodec.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace mb {
namespace bac {

// ================================================================== BVLL ====
bool parseBvll(const uint8_t* p, size_t n, uint8_t& func, size_t& npduOff,
               uint32_t& fwdIp, uint16_t& fwdPort) {
    fwdIp = 0;
    fwdPort = 0;
    if (n < 4 || p[0] != BVLL_TYPE) return false;
    func = p[1];
    const size_t len = (size_t(p[2]) << 8) | p[3];
    if (len != n) return false;
    npduOff = 4;
    if (func == BVLC_FORWARDED_NPDU) {
        if (n < 10) return false;
        fwdIp = (uint32_t(p[4]) << 24) | (uint32_t(p[5]) << 16) | (uint32_t(p[6]) << 8) | p[7];
        fwdPort = uint16_t((p[8] << 8) | p[9]);
        npduOff = 10;
    }
    return true;
}

Bytes buildBvll(uint8_t func, const Bytes& npdu) {
    Bytes o;
    const size_t len = npdu.size() + 4;
    o.reserve(len);
    o.push_back(BVLL_TYPE);
    o.push_back(func);
    o.push_back(uint8_t(len >> 8));
    o.push_back(uint8_t(len));
    o.insert(o.end(), npdu.begin(), npdu.end());
    return o;
}

// ================================================================== NPDU ====
bool parseNpdu(const uint8_t* p, size_t n, Npdu& o, size_t& off) {
    o = Npdu();
    if (n < 2 || p[0] != 0x01) return false;
    const uint8_t c = p[1];
    o.netMsg      = (c & 0x80) != 0;
    o.hasDst      = (c & 0x20) != 0;
    o.hasSrc      = (c & 0x08) != 0;
    o.expectReply = (c & 0x04) != 0;
    o.priority    = c & 0x03;
    size_t i = 2;
    if (o.hasDst) {
        if (i + 3 > n) return false;
        o.dnet = uint16_t((p[i] << 8) | p[i + 1]);
        const uint8_t dlen = p[i + 2];
        i += 3;
        if (i + dlen > n) return false;
        o.dadr.assign(p + i, p + i + dlen);
        i += dlen;
    }
    if (o.hasSrc) {
        if (i + 3 > n) return false;
        o.snet = uint16_t((p[i] << 8) | p[i + 1]);
        const uint8_t slen = p[i + 2];
        i += 3;
        if (slen == 0 || i + slen > n) return false;   // SLEN = 0 недопустим
        o.sadr.assign(p + i, p + i + slen);
        i += slen;
    }
    if (o.hasDst) {
        if (i >= n) return false;
        o.hop = p[i++];
    }
    if (o.netMsg) {
        if (i >= n) return false;
        o.msgType = p[i++];
        if (o.msgType >= 0x80) {
            if (i + 2 > n) return false;
            o.vendor = uint16_t((p[i] << 8) | p[i + 1]);
            i += 2;
        }
    }
    off = i;
    return true;
}

void buildNpdu(Bytes& o, const Npdu& n) {
    uint8_t c = n.priority & 0x03;
    if (n.netMsg)      c |= 0x80;
    if (n.hasDst)      c |= 0x20;
    if (n.hasSrc)      c |= 0x08;
    if (n.expectReply) c |= 0x04;
    o.push_back(0x01);
    o.push_back(c);
    if (n.hasDst) {
        o.push_back(uint8_t(n.dnet >> 8));
        o.push_back(uint8_t(n.dnet));
        o.push_back(uint8_t(n.dadr.size()));
        o.insert(o.end(), n.dadr.begin(), n.dadr.end());
    }
    if (n.hasSrc) {
        o.push_back(uint8_t(n.snet >> 8));
        o.push_back(uint8_t(n.snet));
        o.push_back(uint8_t(n.sadr.size()));
        o.insert(o.end(), n.sadr.begin(), n.sadr.end());
    }
    if (n.hasDst) o.push_back(n.hop);
    if (n.netMsg) {
        o.push_back(n.msgType);
        if (n.msgType >= 0x80) {
            o.push_back(uint8_t(n.vendor >> 8));
            o.push_back(uint8_t(n.vendor));
        }
    }
}

// ================================================================== APDU ====
uint32_t maxApduFromCode(uint8_t code) {
    static const uint32_t t[] = {50, 128, 206, 480, 1024, 1476};
    return code < 6 ? t[code] : 50;
}

uint8_t maxApduCode(uint32_t octets) {
    uint8_t c = 0;
    for (uint8_t i = 0; i < 6; ++i)
        if (maxApduFromCode(i) <= octets) c = i;
    return c;
}

bool parseApdu(const uint8_t* p, size_t n, Apdu& a) {
    a = Apdu();
    if (n < 1) return false;
    a.type = p[0] >> 4;
    size_t i = 1;
    switch (a.type) {
        case PDU_CONFIRMED:
            a.seg  = (p[0] & 0x08) != 0;
            a.more = (p[0] & 0x04) != 0;
            a.sa   = (p[0] & 0x02) != 0;
            if (n < 4) return false;
            a.maxSegs  = (p[1] >> 4) & 0x07;
            a.maxApdu  = p[1] & 0x0F;
            a.invokeId = p[2];
            i = 3;
            if (a.seg) {
                if (n < 6) return false;
                a.seq = p[3];
                a.window = p[4];
                i = 5;
            }
            a.service = p[i++];
            break;
        case PDU_UNCONFIRMED:
            if (n < 2) return false;
            a.service = p[1];
            i = 2;
            break;
        case PDU_SIMPLE_ACK:
            if (n < 3) return false;
            a.invokeId = p[1];
            a.service  = p[2];
            i = 3;
            break;
        case PDU_COMPLEX_ACK:
            a.seg  = (p[0] & 0x08) != 0;
            a.more = (p[0] & 0x04) != 0;
            if (n < 3) return false;
            a.invokeId = p[1];
            i = 2;
            if (a.seg) {
                if (n < 5) return false;
                a.seq = p[2];
                a.window = p[3];
                i = 4;
            }
            a.service = p[i++];
            break;
        case PDU_SEGMENT_ACK:
            if (n < 4) return false;
            a.srv = (p[0] & 0x01) != 0;
            a.invokeId = p[1];
            a.seq = p[2];
            a.window = p[3];
            i = 4;
            break;
        case PDU_ERROR:
            if (n < 3) return false;
            a.invokeId = p[1];
            a.service  = p[2];
            i = 3;
            break;
        case PDU_REJECT:
        case PDU_ABORT:
            if (n < 3) return false;
            a.srv = a.type == PDU_ABORT && (p[0] & 0x01) != 0;
            a.invokeId = p[1];
            a.reason   = p[2];
            i = 3;
            break;
        default:
            return false;
    }
    if (i > n) return false;
    a.data = p + i;
    a.len  = n - i;
    return true;
}

void apduConfirmed(Bytes& o, uint8_t invokeId, uint8_t service, uint8_t maxApduCode) {
    o.push_back(PDU_CONFIRMED << 4);
    o.push_back(maxApduCode & 0x0F);   // число сегментов не указано: сегментов нет
    o.push_back(invokeId);
    o.push_back(service);
}
void apduUnconfirmed(Bytes& o, uint8_t service) {
    o.push_back(PDU_UNCONFIRMED << 4);
    o.push_back(service);
}
void apduSimpleAck(Bytes& o, uint8_t invokeId, uint8_t service) {
    o.push_back(PDU_SIMPLE_ACK << 4);
    o.push_back(invokeId);
    o.push_back(service);
}
void apduComplexAck(Bytes& o, uint8_t invokeId, uint8_t service) {
    o.push_back(PDU_COMPLEX_ACK << 4);
    o.push_back(invokeId);
    o.push_back(service);
}
void apduError(Bytes& o, uint8_t invokeId, uint8_t service, uint32_t cls, uint32_t code) {
    o.push_back(PDU_ERROR << 4);
    o.push_back(invokeId);
    o.push_back(service);
    appEnum(o, cls);
    appEnum(o, code);
}
void apduReject(Bytes& o, uint8_t invokeId, uint8_t reason) {
    o.push_back(PDU_REJECT << 4);
    o.push_back(invokeId);
    o.push_back(reason);
}
void apduAbort(Bytes& o, uint8_t invokeId, bool server, uint8_t reason) {
    o.push_back(uint8_t((PDU_ABORT << 4) | (server ? 1 : 0)));
    o.push_back(invokeId);
    o.push_back(reason);
}

// ============================================================ Кодирование ===
void encTag(Bytes& o, uint8_t num, bool ctx, uint32_t len) {
    uint8_t first = ctx ? 0x08 : 0x00;
    if (num < 15) first |= uint8_t(num << 4);
    else          first |= 0xF0;
    if (len < 5) first |= uint8_t(len);
    else         first |= 5;
    o.push_back(first);
    if (num >= 15) o.push_back(num);
    if (len >= 5) {
        if (len < 254) {
            o.push_back(uint8_t(len));
        } else if (len < 65536) {
            o.push_back(254);
            o.push_back(uint8_t(len >> 8));
            o.push_back(uint8_t(len));
        } else {
            o.push_back(255);
            o.push_back(uint8_t(len >> 24));
            o.push_back(uint8_t(len >> 16));
            o.push_back(uint8_t(len >> 8));
            o.push_back(uint8_t(len));
        }
    }
}

namespace {

void pushTagged(Bytes& o, uint8_t num, bool ctx, const uint8_t* p, size_t n) {
    encTag(o, num, ctx, uint32_t(n));
    o.insert(o.end(), p, p + n);
}

size_t unsignedBytes(uint32_t v, uint8_t* b) {
    if (v < 0x100u)     { b[0] = uint8_t(v); return 1; }
    if (v < 0x10000u)   { b[0] = uint8_t(v >> 8); b[1] = uint8_t(v); return 2; }
    if (v < 0x1000000u) { b[0] = uint8_t(v >> 16); b[1] = uint8_t(v >> 8); b[2] = uint8_t(v); return 3; }
    b[0] = uint8_t(v >> 24); b[1] = uint8_t(v >> 16); b[2] = uint8_t(v >> 8); b[3] = uint8_t(v);
    return 4;
}

size_t signedBytes(int32_t v, uint8_t* b) {
    size_t n = 4;
    if (v >= -128 && v <= 127) n = 1;
    else if (v >= -32768 && v <= 32767) n = 2;
    else if (v >= -8388608 && v <= 8388607) n = 3;
    const uint32_t u = uint32_t(v);
    for (size_t i = 0; i < n; ++i) b[i] = uint8_t(u >> (8 * (n - 1 - i)));
    return n;
}

}  // namespace

void encOpen(Bytes& o, uint8_t num) {
    if (num < 15) o.push_back(uint8_t((num << 4) | 0x0E));
    else { o.push_back(0xFE); o.push_back(num); }
}
void encClose(Bytes& o, uint8_t num) {
    if (num < 15) o.push_back(uint8_t((num << 4) | 0x0F));
    else { o.push_back(0xFF); o.push_back(num); }
}

void appNull(Bytes& o) { encTag(o, AT_NULL, false, 0); }
void appBool(Bytes& o, bool v) { encTag(o, AT_BOOL, false, v ? 1 : 0); }

void appUnsigned(Bytes& o, uint32_t v) {
    uint8_t b[4];
    pushTagged(o, AT_UNSIGNED, false, b, unsignedBytes(v, b));
}
void appSigned(Bytes& o, int32_t v) {
    uint8_t b[4];
    pushTagged(o, AT_SIGNED, false, b, signedBytes(v, b));
}
void appReal(Bytes& o, float v) {
    uint32_t u;
    std::memcpy(&u, &v, 4);
    const uint8_t b[4] = {uint8_t(u >> 24), uint8_t(u >> 16), uint8_t(u >> 8), uint8_t(u)};
    pushTagged(o, AT_REAL, false, b, 4);
}
void appDouble(Bytes& o, double v) {
    uint64_t u;
    std::memcpy(&u, &v, 8);
    uint8_t b[8];
    for (int i = 0; i < 8; ++i) b[i] = uint8_t(u >> (56 - 8 * i));
    pushTagged(o, AT_DOUBLE, false, b, 8);
}
void appOctets(Bytes& o, const Bytes& v) { pushTagged(o, AT_OCTETS, false, v.data(), v.size()); }
void appString(Bytes& o, const std::string& s) {
    encTag(o, AT_STRING, false, uint32_t(s.size() + 1));
    o.push_back(0);   // набор символов 0 — UTF-8
    o.insert(o.end(), s.begin(), s.end());
}
void appBits(Bytes& o, const std::vector<bool>& bits) {
    const size_t bytes = (bits.size() + 7) / 8;
    encTag(o, AT_BITS, false, uint32_t(bytes + 1));
    o.push_back(uint8_t(bytes * 8 - bits.size()));
    for (size_t i = 0; i < bytes; ++i) {
        uint8_t v = 0;
        for (size_t k = 0; k < 8; ++k) {
            const size_t bit = i * 8 + k;
            if (bit < bits.size() && bits[bit]) v |= uint8_t(0x80 >> k);
        }
        o.push_back(v);
    }
}
void appEnum(Bytes& o, uint32_t v) {
    uint8_t b[4];
    pushTagged(o, AT_ENUM, false, b, unsignedBytes(v, b));
}
void appDate(Bytes& o, const uint8_t d[4]) { pushTagged(o, AT_DATE, false, d, 4); }
void appTime(Bytes& o, const uint8_t t[4]) { pushTagged(o, AT_TIME, false, t, 4); }
void appObjId(Bytes& o, uint32_t v) {
    const uint8_t b[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
    pushTagged(o, AT_OBJID, false, b, 4);
}
void ctxUnsigned(Bytes& o, uint8_t num, uint32_t v) {
    uint8_t b[4];
    pushTagged(o, num, true, b, unsignedBytes(v, b));
}
void ctxEnum(Bytes& o, uint8_t num, uint32_t v) { ctxUnsigned(o, num, v); }
void ctxObjId(Bytes& o, uint8_t num, uint32_t v) {
    const uint8_t b[4] = {uint8_t(v >> 24), uint8_t(v >> 16), uint8_t(v >> 8), uint8_t(v)};
    pushTagged(o, num, true, b, 4);
}
void ctxBool(Bytes& o, uint8_t num, bool v) {
    const uint8_t b = v ? 1 : 0;
    pushTagged(o, num, true, &b, 1);
}

// =============================================================== Разбор =====
bool Reader::peek(Tag& t) const {
    t = Tag();
    size_t i = pos_;
    if (!ok_ || i >= n_) return false;
    const uint8_t b = p_[i++];
    t.ctx = (b & 0x08) != 0;
    t.num = b >> 4;
    if (t.num == 15) {
        if (i >= n_) return false;
        t.num = p_[i++];
    }
    const uint8_t lvt = b & 0x07;
    if (t.ctx && lvt == 6) { t.open = true; t.hdr = i - pos_; return true; }
    if (t.ctx && lvt == 7) { t.close = true; t.hdr = i - pos_; return true; }
    if (lvt < 5) {
        t.len = lvt;
    } else {
        if (i >= n_) return false;
        const uint8_t e = p_[i++];
        if (e < 254) {
            t.len = e;
        } else if (e == 254) {
            if (i + 2 > n_) return false;
            t.len = (uint32_t(p_[i]) << 8) | p_[i + 1];
            i += 2;
        } else {
            if (i + 4 > n_) return false;
            t.len = (uint32_t(p_[i]) << 24) | (uint32_t(p_[i + 1]) << 16) |
                    (uint32_t(p_[i + 2]) << 8) | p_[i + 3];
            i += 4;
        }
    }
    t.hdr = i - pos_;
    return true;
}

bool Reader::next(Tag& t) {
    if (!peek(t)) return fail();
    pos_ += t.hdr;
    return true;
}

bool Reader::take(size_t n, const uint8_t*& out) {
    if (!ok_ || pos_ + n > n_) return fail();
    out = p_ + pos_;
    pos_ += n;
    return true;
}

bool Reader::isCtx(uint8_t num) const {
    Tag t;
    return peek(t) && t.ctx && !t.open && !t.close && t.num == num;
}
bool Reader::isOpen(uint8_t num) const {
    Tag t;
    return peek(t) && t.open && t.num == num;
}
bool Reader::isClose(uint8_t num) const {
    Tag t;
    return peek(t) && t.close && t.num == num;
}

bool Reader::ctxUnsigned(uint8_t num, uint32_t& v) {
    Tag t;
    if (!next(t) || !t.ctx || t.open || t.close || t.num != num) return fail();
    if (t.len < 1 || t.len > 4) return fail();
    const uint8_t* d;
    if (!take(t.len, d)) return false;
    v = 0;
    for (uint32_t i = 0; i < t.len; ++i) v = (v << 8) | d[i];
    return true;
}

bool Reader::ctxObjId(uint8_t num, uint32_t& v) {
    Tag t;
    if (!next(t) || !t.ctx || t.open || t.close || t.num != num || t.len != 4) return fail();
    const uint8_t* d;
    if (!take(4, d)) return false;
    v = (uint32_t(d[0]) << 24) | (uint32_t(d[1]) << 16) | (uint32_t(d[2]) << 8) | d[3];
    return true;
}

bool Reader::ctxBool(uint8_t num, bool& v) {
    Tag t;
    if (!next(t) || !t.ctx || t.open || t.close || t.num != num || t.len != 1) return fail();
    const uint8_t* d;
    if (!take(1, d)) return false;
    v = d[0] != 0;
    return true;
}

bool Reader::open(uint8_t num) {
    Tag t;
    if (!next(t) || !t.open || t.num != num) return fail();
    return true;
}
bool Reader::close(uint8_t num) {
    Tag t;
    if (!next(t) || !t.close || t.num != num) return fail();
    return true;
}

bool Reader::enclosed(uint8_t num, Bytes& raw) {
    if (!open(num)) return false;
    const size_t start = pos_;
    int depth = 0;
    for (;;) {
        Tag t;
        if (!peek(t)) return fail();
        if (t.close && depth == 0) {
            if (t.num != num) return fail();
            raw.assign(p_ + start, p_ + pos_);
            pos_ += t.hdr;
            return true;
        }
        pos_ += t.hdr;
        if (t.open) { ++depth; continue; }
        if (t.close) { --depth; continue; }
        // Прикладной Boolean содержимого не имеет: значение — в самом теге.
        if (!t.ctx && t.num == AT_BOOL) continue;
        const uint8_t* d;
        if (!take(t.len, d)) return false;
    }
}

bool readApp(Reader& r, AppValue& v) {
    v = AppValue();
    Tag t;
    if (!r.next(t) || t.ctx || t.open || t.close) return r.fail();
    v.tag = t.num;
    if (t.num == AT_BOOL) { v.b = t.len != 0; v.u = v.b; return true; }
    const uint8_t* d = nullptr;
    if (!r.take(t.len, d)) return false;
    const uint32_t n = t.len;
    switch (t.num) {
        case AT_NULL:
            return n == 0 || r.fail();
        case AT_UNSIGNED:
        case AT_ENUM:
            if (n < 1 || n > 4) return r.fail();
            for (uint32_t i = 0; i < n; ++i) v.u = (v.u << 8) | d[i];
            v.r = v.u;
            return true;
        case AT_SIGNED: {
            if (n < 1 || n > 4) return r.fail();
            uint32_t u = (d[0] & 0x80) ? 0xFFFFFFFFu : 0;
            for (uint32_t i = 0; i < n; ++i) u = (u << 8) | d[i];
            v.i = int32_t(u);
            v.r = v.i;
            return true;
        }
        case AT_REAL: {
            if (n != 4) return r.fail();
            const uint32_t u = (uint32_t(d[0]) << 24) | (uint32_t(d[1]) << 16) |
                               (uint32_t(d[2]) << 8) | d[3];
            float f;
            std::memcpy(&f, &u, 4);
            v.r = f;
            return true;
        }
        case AT_DOUBLE: {
            if (n != 8) return r.fail();
            uint64_t u = 0;
            for (int i = 0; i < 8; ++i) u = (u << 8) | d[i];
            std::memcpy(&v.r, &u, 8);
            return true;
        }
        case AT_OCTETS:
            v.raw.assign(d, d + n);
            return true;
        case AT_STRING:
            if (n < 1) return r.fail();
            if (d[0] == 0) {
                v.s.assign(reinterpret_cast<const char*>(d + 1), n - 1);
            } else {
                // Другие наборы символов честно не перекодируем: берём то, что
                // похоже на ASCII, и отмечаем набор.
                char b[32];
                std::snprintf(b, sizeof(b), "[набор %u] ", d[0]);
                v.s = b;
                for (uint32_t i = 1; i < n; ++i)
                    if (d[i] >= 0x20 && d[i] < 0x7F) v.s.push_back(char(d[i]));
            }
            return true;
        case AT_BITS: {
            if (n < 1 || d[0] > 7) return r.fail();
            const size_t bits = size_t(n - 1) * 8 - d[0];
            if (n == 1 && d[0] != 0) return r.fail();
            for (size_t i = 0; i < bits; ++i)
                v.bits.push_back((d[1 + i / 8] & (0x80 >> (i % 8))) != 0);
            return true;
        }
        case AT_DATE:
        case AT_TIME:
            if (n != 4) return r.fail();
            std::memcpy(v.dt, d, 4);
            return true;
        case AT_OBJID:
            if (n != 4) return r.fail();
            v.u = (uint32_t(d[0]) << 24) | (uint32_t(d[1]) << 16) | (uint32_t(d[2]) << 8) | d[3];
            return true;
        default:
            // Неизвестный прикладной тег (зарезервированные 13–15): пропускаем.
            v.raw.assign(d, d + n);
            return true;
    }
}

bool decodeValues(const Bytes& raw, std::vector<AppValue>& out) {
    out.clear();
    Reader r(raw.data(), raw.size());
    while (!r.atEnd()) {
        Tag t;
        if (!r.peek(t)) return false;
        if (t.ctx) return false;   // составное значение — не просто список
        AppValue v;
        if (!readApp(r, v)) return false;
        out.push_back(std::move(v));
    }
    return true;
}

bool appNumber(const AppValue& v, double& out) {
    switch (v.tag) {
        case AT_BOOL:     out = v.b ? 1.0 : 0.0; return true;
        case AT_UNSIGNED:
        case AT_ENUM:     out = double(v.u); return true;
        case AT_SIGNED:   out = double(v.i); return true;
        case AT_REAL:
        case AT_DOUBLE:   out = v.r; return true;
        default:          return false;
    }
}

namespace {

std::string fmt(const char* f, ...) {
    char b[256];
    va_list a;
    va_start(a, f);
    std::vsnprintf(b, sizeof(b), f, a);
    va_end(a);
    return b;
}

std::string realText(double r) {
    char b[48];
    std::snprintf(b, sizeof(b), "%.7g", r);
    return b;
}

}  // namespace

std::string appText(const AppValue& v) {
    switch (v.tag) {
        case AT_NULL:     return "NULL";
        case AT_BOOL:     return v.b ? "TRUE" : "FALSE";
        case AT_UNSIGNED: return std::to_string(v.u);
        case AT_ENUM:     return fmt("enum %u", v.u);
        case AT_SIGNED:   return std::to_string(v.i);
        case AT_REAL:
        case AT_DOUBLE:   return realText(v.r);
        case AT_STRING:   return "\"" + v.s + "\"";
        case AT_OBJID:    return objIdText(v.u);
        case AT_BITS: {
            std::string s = "{";
            for (bool b : v.bits) s.push_back(b ? '1' : '0');
            return s + "}";
        }
        case AT_DATE: {
            auto part = [](uint8_t x, int add) {
                return x == 0xFF ? std::string("*") : std::to_string(int(x) + add);
            };
            return part(v.dt[2], 0) + "." + part(v.dt[1], 0) + "." + part(v.dt[0], 1900);
        }
        case AT_TIME: {
            if (v.dt[0] == 0xFF) return "--:--:--";
            return fmt("%02u:%02u:%02u", v.dt[0], v.dt[1] == 0xFF ? 0 : v.dt[1],
                       v.dt[2] == 0xFF ? 0 : v.dt[2]);
        }
        case AT_OCTETS: {
            std::string s;
            for (uint8_t b : v.raw) s += fmt("%02X", b);
            return s.empty() ? "''" : s;
        }
        default:
            return fmt("тег %u", v.tag);
    }
}

std::string valuesText(const Bytes& raw) {
    std::vector<AppValue> vs;
    if (!decodeValues(raw, vs)) return fmt("составное значение, %u октетов", unsigned(raw.size()));
    if (vs.empty()) return "пусто";
    std::string s;
    const size_t show = vs.size() > 12 ? 12 : vs.size();
    for (size_t i = 0; i < show; ++i) {
        if (i) s += ", ";
        s += appText(vs[i]);
    }
    if (vs.size() > show) s += fmt(" … (всего %u)", unsigned(vs.size()));
    return s;
}

// ============================================================== Службы ======
void encWhoIs(Bytes& o, const WhoIs& w) {
    if (!w.range) return;
    ctxUnsigned(o, 0, w.low);
    ctxUnsigned(o, 1, w.high);
}

bool decWhoIs(const uint8_t* p, size_t n, WhoIs& w) {
    w = WhoIs();
    if (n == 0) return true;
    Reader r(p, n);
    if (!r.ctxUnsigned(0, w.low) || !r.ctxUnsigned(1, w.high)) return false;
    if (w.low > INSTANCE_MAX || w.high > INSTANCE_MAX) return false;
    w.range = true;
    return r.atEnd();
}

void encIAm(Bytes& o, const IAm& a) {
    appObjId(o, a.device);
    appUnsigned(o, a.maxApdu);
    appEnum(o, a.segmentation);
    appUnsigned(o, a.vendor);
}

bool decIAm(const uint8_t* p, size_t n, IAm& a) {
    Reader r(p, n);
    AppValue v;
    if (!readApp(r, v) || v.tag != AT_OBJID) return false;
    a.device = v.u;
    if (!readApp(r, v) || v.tag != AT_UNSIGNED) return false;
    a.maxApdu = v.u;
    if (!readApp(r, v) || v.tag != AT_ENUM) return false;
    a.segmentation = v.u;
    if (!readApp(r, v) || v.tag != AT_UNSIGNED) return false;
    a.vendor = v.u;
    return objType(a.device) == OT_DEVICE;
}

namespace {

void encRef(Bytes& o, uint8_t tagProp, const PropRef& r) {
    ctxEnum(o, tagProp, r.prop);
    if (r.index != NO_INDEX) ctxUnsigned(o, uint8_t(tagProp + 1), r.index);
}

bool decRef(Reader& r, uint8_t tagProp, PropRef& ref) {
    if (!r.ctxEnum(tagProp, ref.prop)) return false;
    ref.index = NO_INDEX;
    if (r.isCtx(uint8_t(tagProp + 1)) && !r.ctxUnsigned(uint8_t(tagProp + 1), ref.index))
        return false;
    return true;
}

}  // namespace

void encReadProp(Bytes& o, const ReadProp& rp) {
    ctxObjId(o, 0, rp.obj);
    encRef(o, 1, rp.ref);
}

bool decReadProp(const uint8_t* p, size_t n, ReadProp& rp) {
    Reader r(p, n);
    return r.ctxObjId(0, rp.obj) && decRef(r, 1, rp.ref) && r.atEnd();
}

void encReadPropAck(Bytes& o, const ReadPropAck& a) {
    ctxObjId(o, 0, a.obj);
    encRef(o, 1, a.ref);
    encOpen(o, 3);
    o.insert(o.end(), a.value.begin(), a.value.end());
    encClose(o, 3);
}

bool decReadPropAck(const uint8_t* p, size_t n, ReadPropAck& a) {
    Reader r(p, n);
    return r.ctxObjId(0, a.obj) && decRef(r, 1, a.ref) && r.enclosed(3, a.value) && r.atEnd();
}

void encWriteProp(Bytes& o, const WriteProp& w) {
    ctxObjId(o, 0, w.obj);
    encRef(o, 1, w.ref);
    encOpen(o, 3);
    o.insert(o.end(), w.value.begin(), w.value.end());
    encClose(o, 3);
    if (w.priority) ctxUnsigned(o, 4, w.priority);
}

bool decWriteProp(const uint8_t* p, size_t n, WriteProp& w) {
    Reader r(p, n);
    if (!r.ctxObjId(0, w.obj) || !decRef(r, 1, w.ref) || !r.enclosed(3, w.value)) return false;
    w.priority = 0;
    if (r.isCtx(4)) {
        uint32_t pr = 0;
        if (!r.ctxUnsigned(4, pr) || pr < 1 || pr > 16) return false;
        w.priority = uint8_t(pr);
    }
    return r.atEnd();
}

void encRpm(Bytes& o, const std::vector<ReadAccessSpec>& specs) {
    for (const ReadAccessSpec& s : specs) {
        ctxObjId(o, 0, s.obj);
        encOpen(o, 1);
        for (const PropRef& ref : s.props) encRef(o, 0, ref);
        encClose(o, 1);
    }
}

bool decRpm(const uint8_t* p, size_t n, std::vector<ReadAccessSpec>& specs) {
    specs.clear();
    Reader r(p, n);
    while (!r.atEnd()) {
        ReadAccessSpec s;
        if (!r.ctxObjId(0, s.obj) || !r.open(1)) return false;
        while (!r.isClose(1)) {
            PropRef ref;
            if (!decRef(r, 0, ref)) return false;
            s.props.push_back(ref);
        }
        if (!r.close(1) || s.props.empty()) return false;
        specs.push_back(std::move(s));
    }
    return !specs.empty();
}

void encRpmAckOne(Bytes& o, const ReadAccessResult& res) {
    ctxObjId(o, 0, res.obj);
    encOpen(o, 1);
    for (const ReadResult& x : res.results) {
        encRef(o, 2, x.ref);
        if (x.ok) {
            encOpen(o, 4);
            o.insert(o.end(), x.value.begin(), x.value.end());
            encClose(o, 4);
        } else {
            encOpen(o, 5);
            appEnum(o, x.errClass);
            appEnum(o, x.errCode);
            encClose(o, 5);
        }
    }
    encClose(o, 1);
}

bool decRpmAck(const uint8_t* p, size_t n, std::vector<ReadAccessResult>& out) {
    out.clear();
    Reader r(p, n);
    while (!r.atEnd()) {
        ReadAccessResult res;
        if (!r.ctxObjId(0, res.obj) || !r.open(1)) return false;
        while (!r.isClose(1)) {
            ReadResult x;
            if (!decRef(r, 2, x.ref)) return false;
            if (r.isOpen(4)) {
                if (!r.enclosed(4, x.value)) return false;
            } else if (r.isOpen(5)) {
                r.open(5);
                AppValue c, k;
                if (!readApp(r, c) || !readApp(r, k) || !r.close(5)) return false;
                x.ok = false;
                x.errClass = c.u;
                x.errCode = k.u;
            } else {
                return false;
            }
            res.results.push_back(std::move(x));
        }
        if (!r.close(1)) return false;
        out.push_back(std::move(res));
    }
    return true;
}

void encSubscribeCov(Bytes& o, const SubscribeCov& s) {
    ctxUnsigned(o, 0, s.processId);
    ctxObjId(o, 1, s.obj);
    if (s.cancel) return;
    ctxBool(o, 2, s.confirmed);
    if (s.hasLifetime) ctxUnsigned(o, 3, s.lifetime);
}

bool decSubscribeCov(const uint8_t* p, size_t n, SubscribeCov& s) {
    s = SubscribeCov();
    Reader r(p, n);
    if (!r.ctxUnsigned(0, s.processId) || !r.ctxObjId(1, s.obj)) return false;
    const bool hasConf = r.isCtx(2);
    if (hasConf && !r.ctxBool(2, s.confirmed)) return false;
    s.hasLifetime = r.isCtx(3);
    if (s.hasLifetime && !r.ctxUnsigned(3, s.lifetime)) return false;
    // Отмена — когда нет ни [2], ни [3]; одно без другого — несогласованно.
    if (hasConf != s.hasLifetime) return false;
    s.cancel = !hasConf;
    return r.atEnd();
}

void encCovNotification(Bytes& o, const CovNotification& c) {
    ctxUnsigned(o, 0, c.processId);
    ctxObjId(o, 1, c.device);
    ctxObjId(o, 2, c.obj);
    ctxUnsigned(o, 3, c.timeRemaining);
    encOpen(o, 4);
    for (const PropValue& v : c.values) {
        encRef(o, 0, v.ref);
        encOpen(o, 2);
        o.insert(o.end(), v.value.begin(), v.value.end());
        encClose(o, 2);
        if (v.priority) ctxUnsigned(o, 3, v.priority);
    }
    encClose(o, 4);
}

bool decCovNotification(const uint8_t* p, size_t n, CovNotification& c) {
    c = CovNotification();
    Reader r(p, n);
    if (!r.ctxUnsigned(0, c.processId) || !r.ctxObjId(1, c.device) || !r.ctxObjId(2, c.obj) ||
        !r.ctxUnsigned(3, c.timeRemaining) || !r.open(4))
        return false;
    while (!r.isClose(4)) {
        PropValue v;
        if (!decRef(r, 0, v.ref) || !r.enclosed(2, v.value)) return false;
        if (r.isCtx(3)) {
            uint32_t pr = 0;
            if (!r.ctxUnsigned(3, pr)) return false;
            v.priority = uint8_t(pr);
        }
        c.values.push_back(std::move(v));
    }
    return r.close(4) && r.atEnd();
}

bool decError(const uint8_t* p, size_t n, ErrorInfo& e) {
    Reader r(p, n);
    AppValue c, k;
    if (!readApp(r, c) || c.tag != AT_ENUM || !readApp(r, k) || k.tag != AT_ENUM) return false;
    e.cls = c.u;
    e.code = k.u;
    return true;
}

// ============================================================= Единицы ======
const std::vector<UnitInfo>& unitList() {
    static const std::vector<UnitInfo> t = {
        {95, "без единиц"},
        {98, "%"},
        {29, "% отн. влажн."},
        {62, "°C"},
        {64, "°F"},
        {63, "K"},
        {3, "А"},
        {5, "В"},
        {6, "кВ"},
        {8, "В·А"},
        {47, "Вт"},
        {48, "кВт"},
        {19, "кВт·ч"},
        {27, "Гц"},
        {53, "Па"},
        {54, "кПа"},
        {55, "бар"},
        {80, "м³"},
        {82, "л"},
        {135, "м³/ч"},
        {87, "л/с"},
        {39, "кг"},
        {73, "с"},
        {72, "мин"},
        {71, "ч"},
    };
    return t;
}

const char* unitText(uint16_t id) {
    for (const UnitInfo& u : unitList())
        if (u.id == id) return u.text;
    return "";
}

// ============================================================= Подписи ======
const char* objTypeName(uint16_t t) {
    switch (t) {
        case OT_ANALOG_INPUT:      return "analog-input";
        case OT_ANALOG_OUTPUT:     return "analog-output";
        case OT_ANALOG_VALUE:      return "analog-value";
        case OT_BINARY_INPUT:      return "binary-input";
        case OT_BINARY_OUTPUT:     return "binary-output";
        case OT_BINARY_VALUE:      return "binary-value";
        case OT_DEVICE:            return "device";
        case OT_MULTISTATE_INPUT:  return "multi-state-input";
        case OT_MULTISTATE_OUTPUT: return "multi-state-output";
        case OT_MULTISTATE_VALUE:  return "multi-state-value";
        default:                   return "";
    }
}

const char* objTypeShort(uint16_t t) {
    switch (t) {
        case OT_ANALOG_INPUT:      return "AI";
        case OT_ANALOG_OUTPUT:     return "AO";
        case OT_ANALOG_VALUE:      return "AV";
        case OT_BINARY_INPUT:      return "BI";
        case OT_BINARY_OUTPUT:     return "BO";
        case OT_BINARY_VALUE:      return "BV";
        case OT_DEVICE:            return "DEV";
        case OT_MULTISTATE_INPUT:  return "MSI";
        case OT_MULTISTATE_OUTPUT: return "MSO";
        case OT_MULTISTATE_VALUE:  return "MSV";
        default:                   return "";
    }
}

std::string objIdText(uint32_t o) {
    const uint16_t t = objType(o);
    const char* s = objTypeShort(t);
    if (t == OT_DEVICE) return fmt("device %u", objInstance(o));
    if (*s) return fmt("%s %u", s, objInstance(o));
    return fmt("тип %u, %u", t, objInstance(o));
}

const char* propName(uint32_t p) {
    switch (p) {
        case PROP_ACTIVE_TEXT:            return "active-text";
        case PROP_APDU_TIMEOUT:           return "apdu-timeout";
        case PROP_APP_SOFTWARE_VERSION:   return "application-software-version";
        case PROP_ALL:                    return "all";
        case PROP_COV_INCREMENT:          return "cov-increment";
        case PROP_DESCRIPTION:            return "description";
        case PROP_DEVICE_ADDRESS_BINDING: return "device-address-binding";
        case PROP_EVENT_STATE:            return "event-state";
        case PROP_FIRMWARE_REVISION:      return "firmware-revision";
        case PROP_INACTIVE_TEXT:          return "inactive-text";
        case PROP_LOCAL_DATE:             return "local-date";
        case PROP_LOCAL_TIME:             return "local-time";
        case PROP_MAX_APDU_LENGTH:        return "max-apdu-length-accepted";
        case PROP_MAX_PRES_VALUE:         return "max-pres-value";
        case PROP_MIN_PRES_VALUE:         return "min-pres-value";
        case PROP_MODEL_NAME:             return "model-name";
        case PROP_NUMBER_OF_APDU_RETRIES: return "number-of-apdu-retries";
        case PROP_NUMBER_OF_STATES:       return "number-of-states";
        case PROP_OBJECT_IDENTIFIER:      return "object-identifier";
        case PROP_OBJECT_LIST:            return "object-list";
        case PROP_OBJECT_NAME:            return "object-name";
        case PROP_OBJECT_TYPE:            return "object-type";
        case PROP_OUT_OF_SERVICE:         return "out-of-service";
        case PROP_POLARITY:               return "polarity";
        case PROP_PRESENT_VALUE:          return "present-value";
        case PROP_PRIORITY_ARRAY:         return "priority-array";
        case PROP_PROTOCOL_OBJECT_TYPES:  return "protocol-object-types-supported";
        case PROP_PROTOCOL_SERVICES:      return "protocol-services-supported";
        case PROP_PROTOCOL_VERSION:       return "protocol-version";
        case PROP_RELIABILITY:            return "reliability";
        case PROP_RELINQUISH_DEFAULT:     return "relinquish-default";
        case PROP_RESOLUTION:             return "resolution";
        case PROP_SEGMENTATION:           return "segmentation-supported";
        case PROP_STATE_TEXT:             return "state-text";
        case PROP_STATUS_FLAGS:           return "status-flags";
        case PROP_SYSTEM_STATUS:          return "system-status";
        case PROP_UNITS:                  return "units";
        case PROP_VENDOR_IDENTIFIER:      return "vendor-identifier";
        case PROP_VENDOR_NAME:            return "vendor-name";
        case PROP_PROTOCOL_REVISION:      return "protocol-revision";
        case PROP_DATABASE_REVISION:      return "database-revision";
        case PROP_PROPERTY_LIST:          return "property-list";
        default:                          return "";
    }
}

std::string propText(uint32_t p) {
    const char* s = propName(p);
    return *s ? std::string(s) : fmt("свойство %u", p);
}

const char* errorClassName(uint32_t c) {
    switch (c) {
        case EC_DEVICE:        return "device";
        case EC_OBJECT:        return "object";
        case EC_PROPERTY:      return "property";
        case EC_RESOURCES:     return "resources";
        case EC_SECURITY:      return "security";
        case EC_SERVICES:      return "services";
        case EC_VT:            return "vt";
        case EC_COMMUNICATION: return "communication";
        default:               return "";
    }
}

const char* errorCodeName(uint32_t c) {
    switch (c) {
        case ERR_OTHER:                    return "other";
        case ERR_INCONSISTENT_PARAMETERS:  return "inconsistent-parameters";
        case ERR_INVALID_DATA_TYPE:        return "invalid-data-type";
        case ERR_SERVICE_REQUEST_DENIED:   return "service-request-denied";
        case ERR_UNKNOWN_OBJECT:           return "unknown-object";
        case ERR_UNKNOWN_PROPERTY:         return "unknown-property";
        case ERR_UNSUPPORTED_OBJECT_TYPE:  return "unsupported-object-type";
        case ERR_VALUE_OUT_OF_RANGE:       return "value-out-of-range";
        case ERR_WRITE_ACCESS_DENIED:      return "write-access-denied";
        case ERR_INVALID_ARRAY_INDEX:      return "invalid-array-index";
        case ERR_OPTIONAL_NOT_SUPPORTED:   return "optional-functionality-not-supported";
        case ERR_PROPERTY_IS_NOT_AN_ARRAY: return "property-is-not-an-array";
        default:                           return "";
    }
}

std::string errorText(uint32_t cls, uint32_t code) {
    const char* a = errorClassName(cls);
    const char* b = errorCodeName(code);
    std::string s = *a ? std::string(a) : fmt("класс %u", cls);
    s += " / ";
    s += *b ? std::string(b) : fmt("код %u", code);
    return s;
}

const char* rejectName(uint8_t r) {
    switch (r) {
        case REJ_OTHER:                   return "other";
        case REJ_BUFFER_OVERFLOW:         return "buffer-overflow";
        case REJ_INCONSISTENT_PARAMETERS: return "inconsistent-parameters";
        case REJ_INVALID_PARAMETER_TYPE:  return "invalid-parameter-data-type";
        case REJ_INVALID_TAG:             return "invalid-tag";
        case REJ_MISSING_PARAMETER:       return "missing-required-parameter";
        case REJ_OUT_OF_RANGE:            return "parameter-out-of-range";
        case REJ_TOO_MANY_ARGUMENTS:      return "too-many-arguments";
        case REJ_UNDEFINED_ENUMERATION:   return "undefined-enumeration";
        case REJ_UNRECOGNIZED_SERVICE:    return "unrecognized-service";
        default:                          return "";
    }
}

const char* abortName(uint8_t r) {
    switch (r) {
        case ABORT_OTHER:                      return "other";
        case ABORT_BUFFER_OVERFLOW:            return "buffer-overflow";
        case ABORT_INVALID_APDU_IN_STATE:      return "invalid-apdu-in-this-state";
        case ABORT_PREEMPTED:                  return "preempted-by-higher-priority-task";
        case ABORT_SEGMENTATION_NOT_SUPPORTED: return "segmentation-not-supported";
        case ABORT_SECURITY_ERROR:             return "security-error";
        case ABORT_INSUFFICIENT_SECURITY:      return "insufficient-security";
        case ABORT_WINDOW_SIZE:                return "window-size-out-of-range";
        case ABORT_APP_EXCEEDED_REPLY_TIME:    return "application-exceeded-reply-time";
        case ABORT_OUT_OF_RESOURCES:           return "out-of-resources";
        case ABORT_TSM_TIMEOUT:                return "tsm-timeout";
        case ABORT_APDU_TOO_LONG:              return "apdu-too-long";
        default:                               return "";
    }
}

const char* confirmedName(uint8_t s) {
    switch (s) {
        case SC_CONFIRMED_COV_NOTIFICATION: return "ConfirmedCOVNotification";
        case SC_SUBSCRIBE_COV:              return "SubscribeCOV";
        case SC_READ_PROPERTY:              return "ReadProperty";
        case SC_READ_PROPERTY_MULTIPLE:     return "ReadPropertyMultiple";
        case SC_WRITE_PROPERTY:             return "WriteProperty";
        case SC_WRITE_PROPERTY_MULTIPLE:    return "WritePropertyMultiple";
        default:                            return "";
    }
}

const char* unconfirmedName(uint8_t s) {
    switch (s) {
        case SU_I_AM:             return "I-Am";
        case SU_I_HAVE:           return "I-Have";
        case SU_COV_NOTIFICATION: return "UnconfirmedCOVNotification";
        case SU_WHO_HAS:          return "Who-Has";
        case SU_WHO_IS:           return "Who-Is";
        default:                  return "";
    }
}

// ====================================================== Расшифровка =========
namespace {

std::string serviceLabel(bool confirmed, uint8_t s) {
    const char* n = confirmed ? confirmedName(s) : unconfirmedName(s);
    return *n ? std::string(n) : fmt("служба %u", s);
}

std::string refText(const PropRef& r) {
    std::string s = propText(r.prop);
    if (r.index != NO_INDEX) s += fmt("[%u]", r.index);
    return s;
}

std::string confirmedBody(uint8_t service, const uint8_t* p, size_t n) {
    switch (service) {
        case SC_READ_PROPERTY: {
            ReadProp rp;
            if (decReadProp(p, n, rp)) return objIdText(rp.obj) + " " + refText(rp.ref);
            break;
        }
        case SC_WRITE_PROPERTY: {
            WriteProp w;
            if (decWriteProp(p, n, w)) {
                std::string s = objIdText(w.obj) + " " + refText(w.ref) + " = " + valuesText(w.value);
                if (w.priority) s += fmt(", приоритет %u", w.priority);
                return s;
            }
            break;
        }
        case SC_READ_PROPERTY_MULTIPLE: {
            std::vector<ReadAccessSpec> specs;
            if (decRpm(p, n, specs)) {
                std::string s;
                size_t props = 0;
                for (const ReadAccessSpec& x : specs) props += x.props.size();
                s = objIdText(specs[0].obj) + " " + refText(specs[0].props[0]);
                if (props > 1) s += fmt(" и ещё %u", unsigned(props - 1));
                if (specs.size() > 1) s += fmt(" (объектов: %u)", unsigned(specs.size()));
                return s;
            }
            break;
        }
        case SC_SUBSCRIBE_COV: {
            SubscribeCov sc;
            if (decSubscribeCov(p, n, sc)) {
                if (sc.cancel) return objIdText(sc.obj) + fmt(", процесс %u: отмена", sc.processId);
                return objIdText(sc.obj) + fmt(", процесс %u, %s, срок %u с", sc.processId,
                                               sc.confirmed ? "с подтверждением" : "без подтверждения",
                                               sc.lifetime);
            }
            break;
        }
        case SC_CONFIRMED_COV_NOTIFICATION: {
            CovNotification c;
            if (decCovNotification(p, n, c)) {
                std::string s = objIdText(c.obj);
                for (const PropValue& v : c.values) s += "; " + refText(v.ref) + " = " + valuesText(v.value);
                return s;
            }
            break;
        }
        default:
            return "";
    }
    return "поля не разобрать";
}

std::string apduText(const uint8_t* p, size_t n) {
    Apdu a;
    if (!parseApdu(p, n, a)) return "APDU не разобрать";
    switch (a.type) {
        case PDU_CONFIRMED: {
            std::string s = serviceLabel(true, a.service) + fmt(" #%u", a.invokeId);
            if (a.seg) return s + ": сегментированный запрос";
            const std::string b = confirmedBody(a.service, a.data, a.len);
            return b.empty() ? s : s + ": " + b;
        }
        case PDU_UNCONFIRMED: {
            std::string s = serviceLabel(false, a.service);
            if (a.service == SU_WHO_IS) {
                WhoIs w;
                if (!decWhoIs(a.data, a.len, w)) return s + ": поля не разобрать";
                return w.range ? s + fmt(" %u…%u", w.low, w.high) : s;
            }
            if (a.service == SU_I_AM) {
                IAm i;
                if (!decIAm(a.data, a.len, i)) return s + ": поля не разобрать";
                return s + " " + objIdText(i.device) +
                       fmt(", APDU до %u, изготовитель %u", i.maxApdu, i.vendor);
            }
            if (a.service == SU_COV_NOTIFICATION) {
                CovNotification c;
                if (!decCovNotification(a.data, a.len, c)) return s + ": поля не разобрать";
                std::string t = s + " " + objIdText(c.obj);
                for (const PropValue& v : c.values)
                    t += "; " + refText(v.ref) + " = " + valuesText(v.value);
                return t;
            }
            return s;
        }
        case PDU_SIMPLE_ACK:
            return "SimpleACK " + serviceLabel(true, a.service) + fmt(" #%u", a.invokeId);
        case PDU_COMPLEX_ACK: {
            std::string s = "ComplexACK " + serviceLabel(true, a.service) + fmt(" #%u", a.invokeId);
            if (a.seg) return s + ": сегмент";
            if (a.service == SC_READ_PROPERTY) {
                ReadPropAck r;
                if (decReadPropAck(a.data, a.len, r))
                    return s + ": " + objIdText(r.obj) + " " + refText(r.ref) + " = " + valuesText(r.value);
            }
            if (a.service == SC_READ_PROPERTY_MULTIPLE) {
                std::vector<ReadAccessResult> rs;
                if (decRpmAck(a.data, a.len, rs)) {
                    size_t cnt = 0, bad = 0;
                    for (const auto& x : rs)
                        for (const auto& y : x.results) { ++cnt; if (!y.ok) ++bad; }
                    std::string t = s + fmt(": объектов %u, свойств %u", unsigned(rs.size()), unsigned(cnt));
                    if (bad) t += fmt(", с ошибкой %u", unsigned(bad));
                    if (rs.size() == 1 && rs[0].results.size() == 1 && rs[0].results[0].ok)
                        t = s + ": " + objIdText(rs[0].obj) + " " + refText(rs[0].results[0].ref) +
                            " = " + valuesText(rs[0].results[0].value);
                    return t;
                }
            }
            return s;
        }
        case PDU_SEGMENT_ACK:
            return fmt("SegmentACK #%u", a.invokeId);
        case PDU_ERROR: {
            ErrorInfo e;
            std::string s = "Error " + serviceLabel(true, a.service) + fmt(" #%u", a.invokeId);
            if (decError(a.data, a.len, e)) s += ": " + errorText(e.cls, e.code);
            return s;
        }
        case PDU_REJECT: {
            const char* r = rejectName(a.reason);
            return fmt("Reject #%u: ", a.invokeId) + (*r ? std::string(r) : fmt("причина %u", a.reason));
        }
        case PDU_ABORT: {
            const char* r = abortName(a.reason);
            return fmt("Abort #%u: ", a.invokeId) + (*r ? std::string(r) : fmt("причина %u", a.reason));
        }
        default:
            return "APDU неизвестного типа";
    }
}

}  // namespace

std::string packetText(const uint8_t* p, size_t n) {
    uint8_t func = 0;
    size_t off = 0;
    uint32_t fip = 0;
    uint16_t fport = 0;
    if (!parseBvll(p, n, func, off, fip, fport)) return "не BACnet/IP: заголовок BVLL не сходится";
    std::string pre;
    switch (func) {
        case BVLC_ORIGINAL_UNICAST:   break;
        case BVLC_ORIGINAL_BROADCAST: pre = "всем: "; break;
        case BVLC_FORWARDED_NPDU:
            pre = fmt("через BBMD от %u.%u.%u.%u:%u: ", fip >> 24, (fip >> 16) & 0xFF,
                      (fip >> 8) & 0xFF, fip & 0xFF, fport);
            break;
        case BVLC_RESULT:
            if (n >= 6) return fmt("BVLC-Result %04X", unsigned((p[4] << 8) | p[5]));
            return "BVLC-Result";
        case BVLC_REGISTER_FD:          return "Register-Foreign-Device";
        case BVLC_DISTRIBUTE_BROADCAST: pre = "Distribute-Broadcast-To-Network: "; break;
        default:                        return fmt("BVLL, функция %02Xh", func);
    }
    Npdu np;
    size_t aoff = 0;
    if (!parseNpdu(p + off, n - off, np, aoff)) return pre + "NPDU не разобрать";
    if (np.hasSrc) pre += fmt("из сети %u: ", np.snet);
    if (np.hasDst) pre += np.dnet == 0xFFFF ? std::string("во все сети: ") : fmt("в сеть %u: ", np.dnet);
    if (np.netMsg) return pre + fmt("сетевое сообщение %02Xh", np.msgType);
    return pre + apduText(p + off + aoff, n - off - aoff);
}

}  // namespace bac
}  // namespace mb
