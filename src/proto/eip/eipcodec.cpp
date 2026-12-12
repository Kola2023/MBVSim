// Реализация кодека EtherNet/IP / CIP. Раскладки — см. eipcodec.h и
// docs/dev/ethernetip-facts.md.
#include "eipcodec.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace mb {
namespace eip {

// ------------------------------------------------------------- октеты -------
namespace {

inline void put8(Bytes& o, uint8_t v) { o.push_back(v); }
inline void put16(Bytes& o, uint16_t v) {
    o.push_back(uint8_t(v));
    o.push_back(uint8_t(v >> 8));
}
inline void put32(Bytes& o, uint32_t v) {
    o.push_back(uint8_t(v));
    o.push_back(uint8_t(v >> 8));
    o.push_back(uint8_t(v >> 16));
    o.push_back(uint8_t(v >> 24));
}
inline void put16be(Bytes& o, uint16_t v) {
    o.push_back(uint8_t(v >> 8));
    o.push_back(uint8_t(v));
}
inline void put32be(Bytes& o, uint32_t v) {
    o.push_back(uint8_t(v >> 24));
    o.push_back(uint8_t(v >> 16));
    o.push_back(uint8_t(v >> 8));
    o.push_back(uint8_t(v));
}
inline uint16_t get16(const uint8_t* p) { return uint16_t(uint16_t(p[0]) | (uint16_t(p[1]) << 8)); }
inline uint32_t get32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
inline uint16_t get16be(const uint8_t* p) { return uint16_t((uint16_t(p[0]) << 8) | p[1]); }
inline uint32_t get32be(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}

uint64_t rdUint(const uint8_t* p, int size) {
    uint64_t v = 0;
    for (int i = size - 1; i >= 0; --i) v = (v << 8) | p[i];
    return v;
}
int64_t rdInt(const uint8_t* p, int size) {
    uint64_t v = rdUint(p, size);
    if (size < 8) {
        const uint64_t sign = uint64_t(1) << (size * 8 - 1);
        if (v & sign) v |= ~((uint64_t(1) << (size * 8)) - 1);
    }
    return int64_t(v);
}
void wrUint(Bytes& o, uint64_t v, int size) {
    for (int i = 0; i < size; ++i) o.push_back(uint8_t(v >> (8 * i)));
}

}  // namespace

// -------------------------------------------------------- Инкапсуляция ------
bool parseHeader(const uint8_t* p, size_t n, Header& h) {
    if (!p || n < HEADER_SIZE) return false;
    h.command = get16(p);
    h.length  = get16(p + 2);
    h.session = get32(p + 4);
    h.status  = get32(p + 8);
    std::memcpy(h.context, p + 12, 8);
    h.options = get32(p + 20);
    return true;
}

void buildHeader(Bytes& o, const Header& h) {
    put16(o, h.command);
    put16(o, h.length);
    put32(o, h.session);
    put32(o, h.status);
    o.insert(o.end(), h.context, h.context + 8);
    put32(o, h.options);
}

Bytes packet(uint16_t cmd, uint32_t session, const Bytes& data, const uint8_t context[8],
             uint32_t status) {
    Header h;
    h.command = cmd;
    h.length  = uint16_t(data.size());
    h.session = session;
    h.status  = status;
    if (context) std::memcpy(h.context, context, 8);
    Bytes o;
    o.reserve(HEADER_SIZE + data.size());
    buildHeader(o, h);
    o.insert(o.end(), data.begin(), data.end());
    return o;
}

Bytes reply(const Header& req, const Bytes& data, uint32_t status) {
    return packet(req.command, req.session, data, req.context, status);
}

Bytes registerSessionData() {
    Bytes o;
    put16(o, PROTOCOL_VERSION);
    put16(o, 0);
    return o;
}

bool parseRegisterSession(const uint8_t* p, size_t n, uint16_t& version, uint16_t& flags) {
    if (!p || n < 4) return false;
    version = get16(p);
    flags   = get16(p + 2);
    return true;
}

// ---------------------------------------------------------------- CPF -------
bool parseCpf(const uint8_t* p, size_t n, std::vector<CpfItem>& items) {
    items.clear();
    if (!p || n < 2) return false;
    const unsigned count = get16(p);
    size_t i = 2;
    for (unsigned k = 0; k < count; ++k) {
        if (i + 4 > n) return false;
        CpfItem it;
        it.type = get16(p + i);
        const size_t len = get16(p + i + 2);
        i += 4;
        if (i + len > n) return false;
        it.data.assign(p + i, p + i + len);
        i += len;
        items.push_back(std::move(it));
    }
    return true;
}

void buildCpf(Bytes& o, const std::vector<CpfItem>& items) {
    put16(o, uint16_t(items.size()));
    for (const CpfItem& it : items) {
        put16(o, it.type);
        put16(o, uint16_t(it.data.size()));
        o.insert(o.end(), it.data.begin(), it.data.end());
    }
}

Bytes sendRRData(const Bytes& cip, uint16_t timeoutS) {
    Bytes o;
    put32(o, 0);            // описатель интерфейса: CIP
    put16(o, timeoutS);
    std::vector<CpfItem> items(2);
    items[0].type = ITEM_NULL_ADDR;
    items[1].type = ITEM_UNCONNECTED_DATA;
    items[1].data = cip;
    buildCpf(o, items);
    return o;
}

bool parseSendRRData(const uint8_t* p, size_t n, Bytes& cip) {
    if (!p || n < 6) return false;
    std::vector<CpfItem> items;
    if (!parseCpf(p + 6, n - 6, items)) return false;
    for (const CpfItem& it : items)
        if (it.type == ITEM_UNCONNECTED_DATA) {
            cip = it.data;
            return true;
        }
    return false;
}

Bytes sendUnitData(uint32_t connId, uint16_t seq, const Bytes& cip) {
    Bytes o;
    put32(o, 0);
    put16(o, 0);
    std::vector<CpfItem> items(2);
    items[0].type = ITEM_CONNECTED_ADDR;
    put32(items[0].data, connId);
    items[1].type = ITEM_CONNECTED_DATA;
    put16(items[1].data, seq);
    items[1].data.insert(items[1].data.end(), cip.begin(), cip.end());
    buildCpf(o, items);
    return o;
}

bool parseSendUnitData(const uint8_t* p, size_t n, uint32_t& connId, uint16_t& seq, Bytes& cip) {
    if (!p || n < 6) return false;
    std::vector<CpfItem> items;
    if (!parseCpf(p + 6, n - 6, items)) return false;
    bool haveAddr = false, haveData = false;
    for (const CpfItem& it : items) {
        if (it.type == ITEM_CONNECTED_ADDR && it.data.size() >= 4) {
            connId = get32(it.data.data());
            haveAddr = true;
        } else if (it.type == ITEM_CONNECTED_DATA && it.data.size() >= 2) {
            seq = get16(it.data.data());
            cip.assign(it.data.begin() + 2, it.data.end());
            haveData = true;
        }
    }
    return haveAddr && haveData;
}

// ------------------------------------------------------- ListIdentity -------
static void identityBody(Bytes& o, const Identity& id) {
    put16(o, id.encapVersion);
    put16be(o, 2);                  // AF_INET, сетевой порядок
    put16be(o, id.port);
    put32be(o, id.ip);
    for (int i = 0; i < 8; ++i) put8(o, 0);   // sin_zero
    put16(o, id.vendor);
    put16(o, id.deviceType);
    put16(o, id.productCode);
    put8(o, id.major);
    put8(o, id.minor);
    put16(o, id.status);
    put32(o, id.serial);
    encShortString(o, id.product);
    put8(o, id.state);
}

Bytes listIdentityData(const Identity& id) {
    Bytes body;
    identityBody(body, id);
    Bytes o;
    put16(o, 1);                     // счётчик элементов
    put16(o, ITEM_LIST_IDENTITY);
    put16(o, uint16_t(body.size()));
    o.insert(o.end(), body.begin(), body.end());
    return o;
}

bool parseListIdentity(const uint8_t* p, size_t n, Identity& id) {
    if (!p || n < 2) return false;
    if (get16(p) < 1) return false;
    if (n < 6) return false;
    if (get16(p + 2) != ITEM_LIST_IDENTITY) return false;
    const size_t len = get16(p + 4);
    if (6 + len > n) return false;
    const uint8_t* b = p + 6;
    if (len < 34) return false;              // без имени
    id.encapVersion = get16(b);
    id.port = get16be(b + 4);
    id.ip   = get32be(b + 6);
    id.vendor      = get16(b + 18);
    id.deviceType  = get16(b + 20);
    id.productCode = get16(b + 22);
    id.major = b[24];
    id.minor = b[25];
    id.status = get16(b + 26);
    id.serial = get32(b + 28);
    const size_t nameLen = b[32];
    if (33 + nameLen + 1 > len) return false;
    id.product.assign(reinterpret_cast<const char*>(b + 33), nameLen);
    id.state = b[33 + nameLen];
    return true;
}

Bytes listServicesData(uint16_t capability) {
    Bytes body;
    put16(body, PROTOCOL_VERSION);
    put16(body, capability);
    static const char kName[] = "Communications";
    for (int i = 0; i < 16; ++i) put8(body, uint8_t(i < 14 ? kName[i] : 0));
    Bytes o;
    put16(o, 1);
    put16(o, ITEM_LIST_SERVICES);
    put16(o, uint16_t(body.size()));
    o.insert(o.end(), body.begin(), body.end());
    return o;
}

// --------------------------------------------------------------- EPATH ------
// Логический сегмент: 0x20 | тип | формат (0 — 8 бит, 1 — 16 бит, 2 — 32 бита);
// у 16- и 32-битных форматов после октета сегмента идёт нулевой октет-заполнитель.
static void logical(Bytes& o, uint8_t type, uint32_t v, bool allow32) {
    if (v <= 0xFF) {
        put8(o, uint8_t(SEG_LOGICAL | type | 0x00));
        put8(o, uint8_t(v));
    } else if (v <= 0xFFFF || !allow32) {
        put8(o, uint8_t(SEG_LOGICAL | type | 0x01));
        put8(o, 0);
        put16(o, uint16_t(v));
    } else {
        put8(o, uint8_t(SEG_LOGICAL | type | 0x02));
        put8(o, 0);
        put32(o, v);
    }
}

void pathClass(Bytes& o, uint32_t v)      { logical(o, 0x00, v, false); }
void pathInstance(Bytes& o, uint32_t v)   { logical(o, 0x04, v, true); }
void pathMember(Bytes& o, uint32_t v)     { logical(o, 0x08, v, true); }
void pathConnPoint(Bytes& o, uint32_t v)  { logical(o, 0x0C, v, false); }
void pathAttribute(Bytes& o, uint32_t v)  { logical(o, 0x10, v, false); }

void pathSymbol(Bytes& o, const std::string& name) {
    put8(o, SEG_ANSI_SYMBOL);
    put8(o, uint8_t(name.size()));
    o.insert(o.end(), name.begin(), name.end());
    if (name.size() & 1) put8(o, 0);
}

void pathPort(Bytes& o, uint16_t port, const Bytes& link) {
    uint8_t first = uint8_t(port <= 14 ? port : 0x0F);
    const bool extLink = link.size() > 1;
    if (extLink) first |= 0x10;
    const size_t start = o.size();
    put8(o, first);
    if (extLink) put8(o, uint8_t(link.size()));
    if (port > 14) put16(o, port);
    o.insert(o.end(), link.begin(), link.end());
    if ((o.size() - start) & 1) put8(o, 0);
}

Bytes routeBackplane(uint8_t slot) {
    Bytes o;
    pathPort(o, 1, Bytes{slot});
    return o;
}

Bytes pathTo(uint32_t cls, uint32_t instance, uint32_t attr) {
    Bytes o;
    pathClass(o, cls);
    pathInstance(o, instance);
    if (attr) pathAttribute(o, attr);
    return o;
}

static bool nameOk(const std::string& s) {
    if (s.empty() || s.size() > 255) return false;
    for (char c : s) {
        const bool ok = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                        (c >= '0' && c <= '9') || c == '_' || c == ':';
        if (!ok) return false;
    }
    return true;
}

bool pathTag(const std::string& name, Bytes& out, std::string& why) {
    out.clear();
    why.clear();
    if (name.empty()) {
        why = "пустое имя тега";
        return false;
    }
    size_t i = 0;
    bool first = true;
    while (i < name.size()) {
        size_t end = i;
        while (end < name.size() && name[end] != '.' && name[end] != '[') ++end;
        const std::string part = name.substr(i, end - i);
        if (!nameOk(part)) {
            why = "недопустимое имя «" + part + "»";
            return false;
        }
        pathSymbol(out, part);
        first = false;
        i = end;
        if (i < name.size() && name[i] == '[') {
            ++i;
            size_t close = name.find(']', i);
            if (close == std::string::npos) {
                why = "нет закрывающей скобки";
                return false;
            }
            const std::string inner = name.substr(i, close - i);
            size_t j = 0;
            while (j <= inner.size()) {
                size_t comma = inner.find(',', j);
                const std::string num =
                    inner.substr(j, comma == std::string::npos ? std::string::npos : comma - j);
                if (num.empty()) {
                    why = "пустой индекс";
                    return false;
                }
                uint32_t idx = 0;
                for (char c : num) {
                    if (c < '0' || c > '9') {
                        why = "индекс «" + num + "» не число";
                        return false;
                    }
                    if (idx > 0xFFFFFFFFu / 10) {
                        why = "индекс слишком велик";
                        return false;
                    }
                    idx = idx * 10 + uint32_t(c - '0');
                }
                pathMember(out, idx);
                if (comma == std::string::npos) break;
                j = comma + 1;
            }
            i = close + 1;
        }
        if (i < name.size()) {
            if (name[i] != '.') {
                why = "лишние символы после «]»";
                return false;
            }
            ++i;
            if (i >= name.size()) {
                why = "имя оканчивается точкой";
                return false;
            }
        }
    }
    if (first) {
        why = "пустое имя тега";
        return false;
    }
    return true;
}

bool parsePath(const uint8_t* p, size_t n, Path& out) {
    out = Path();
    size_t i = 0;
    while (i < n) {
        const uint8_t seg = p[i];
        if ((seg & 0xE0) == SEG_LOGICAL) {
            const uint8_t type = seg & 0x1C;
            const uint8_t fmt  = seg & 0x03;
            uint32_t v = 0;
            if (fmt == 0) {
                if (i + 2 > n) return false;
                v = p[i + 1];
                i += 2;
            } else if (fmt == 1) {
                if (i + 4 > n) return false;
                v = get16(p + i + 2);
                i += 4;
            } else if (fmt == 2) {
                if (i + 6 > n) return false;
                v = get32(p + i + 2);
                i += 6;
            } else {
                return false;
            }
            switch (type) {
                case 0x00: out.hasClass = true;     out.cls = v;       break;
                case 0x04: out.hasInstance = true;  out.instance = v;  break;
                case 0x08:
                    out.hasMember = true;
                    out.member = v;
                    out.members.push_back(v);
                    if (!out.tag.empty()) out.tag += "[" + std::to_string(v) + "]";
                    break;
                case 0x0C: out.hasConnPoint = true; out.connPoint = v; break;
                case 0x10: out.hasAttribute = true; out.attribute = v; break;
                default: return false;
            }
        } else if (seg == SEG_ANSI_SYMBOL) {
            if (i + 2 > n) return false;
            const size_t len = p[i + 1];
            if (i + 2 + len > n) return false;
            std::string s(reinterpret_cast<const char*>(p + i + 2), len);
            out.symbols.push_back(s);
            if (!out.tag.empty()) out.tag += ".";
            out.tag += s;
            i += 2 + len + (len & 1 ? 1 : 0);
        } else if ((seg & 0xE0) == SEG_PORT) {
            const size_t start = i;
            const bool extLink = (seg & 0x10) != 0;
            const unsigned port = seg & 0x0F;
            size_t linkLen = 1;
            ++i;
            if (extLink) {
                if (i >= n) return false;
                linkLen = p[i];
                ++i;
            }
            if (port == 0x0F) {
                if (i + 2 > n) return false;
                i += 2;
            }
            if (i + linkLen > n) return false;
            i += linkLen;
            if ((i - start) & 1) ++i;           // выравнивание до чётного
            if (i > n) return false;
        } else {
            return false;                        // длина сегмента неизвестна
        }
    }
    return true;
}

std::string pathText(const Path& p) {
    if (!p.tag.empty()) return p.tag;
    std::string s;
    char t[64];
    if (p.hasClass) {
        const char* nm = className(uint16_t(p.cls));
        std::snprintf(t, sizeof(t), "класс 0x%02X", unsigned(p.cls));
        s += t;
        if (*nm) s += std::string(" (") + nm + ")";
    }
    if (p.hasInstance) {
        std::snprintf(t, sizeof(t), "%sэкз. %u", s.empty() ? "" : ", ", unsigned(p.instance));
        s += t;
    }
    if (p.hasConnPoint) {
        std::snprintf(t, sizeof(t), "%sточка %u", s.empty() ? "" : ", ", unsigned(p.connPoint));
        s += t;
    }
    if (p.hasAttribute) {
        std::snprintf(t, sizeof(t), "%sатр. %u", s.empty() ? "" : ", ", unsigned(p.attribute));
        s += t;
    }
    if (s.empty()) s = "путь пуст";
    return s;
}

std::string pathText(const uint8_t* p, size_t n) {
    Path path;
    if (!parsePath(p, n, path)) return "путь не разобран";
    return pathText(path);
}

// ------------------------------------------------------ Message Router ------
void encRequest(Bytes& o, uint8_t service, const Bytes& path, const Bytes& data) {
    put8(o, service);
    put8(o, uint8_t((path.size() + 1) / 2));
    o.insert(o.end(), path.begin(), path.end());
    if (path.size() & 1) put8(o, 0);
    o.insert(o.end(), data.begin(), data.end());
}

bool decRequest(const uint8_t* p, size_t n, Request& r) {
    if (!p || n < 2) return false;
    r.service = p[0];
    const size_t pathLen = size_t(p[1]) * 2;
    if (2 + pathLen > n) return false;
    r.path.assign(p + 2, p + 2 + pathLen);
    r.data.assign(p + 2 + pathLen, p + n);
    return true;
}

void encResponse(Bytes& o, uint8_t service, uint8_t status, const Bytes& data,
                 const std::vector<uint16_t>& addStatus) {
    put8(o, uint8_t(service | SVC_REPLY));
    put8(o, 0);
    put8(o, status);
    put8(o, uint8_t(addStatus.size()));
    for (uint16_t a : addStatus) put16(o, a);
    o.insert(o.end(), data.begin(), data.end());
}

bool decResponse(const uint8_t* p, size_t n, Response& r) {
    if (!p || n < 4) return false;
    r.service = uint8_t(p[0] & 0x7F);
    r.status  = p[2];
    const size_t add = size_t(p[3]) * 2;
    if (4 + add > n) return false;
    r.addStatus.clear();
    for (size_t i = 0; i < add; i += 2) r.addStatus.push_back(get16(p + 4 + i));
    r.data.assign(p + 4 + add, p + n);
    return true;
}

Bytes unconnectedSend(const Bytes& embedded, const Bytes& route, uint8_t tick, uint8_t ticks) {
    Bytes data;
    put8(data, tick);
    put8(data, ticks);
    put16(data, uint16_t(embedded.size()));
    data.insert(data.end(), embedded.begin(), embedded.end());
    if (embedded.size() & 1) put8(data, 0);
    put8(data, uint8_t((route.size() + 1) / 2));
    put8(data, 0);
    data.insert(data.end(), route.begin(), route.end());
    if (route.size() & 1) data.push_back(0);
    return request(SVC_UNCONN_SEND, pathTo(CLASS_CONN_MGR, 1), data);
}

bool parseUnconnectedSend(const uint8_t* p, size_t n, Bytes& embedded, Bytes& route) {
    if (!p || n < 4) return false;
    const size_t len = get16(p + 2);
    if (4 + len > n) return false;
    embedded.assign(p + 4, p + 4 + len);
    size_t i = 4 + len + (len & 1 ? 1 : 0);
    route.clear();
    if (i + 2 <= n) {
        const size_t words = p[i];
        i += 2;
        if (i + words * 2 <= n) route.assign(p + i, p + i + words * 2);
    }
    return true;
}

Bytes multipleData(const std::vector<Bytes>& parts) {
    Bytes o;
    const size_t count = parts.size();
    put16(o, uint16_t(count));
    uint16_t off = uint16_t(2 + 2 * count);
    for (const Bytes& b : parts) {
        put16(o, off);
        off = uint16_t(off + b.size());
    }
    for (const Bytes& b : parts) o.insert(o.end(), b.begin(), b.end());
    return o;
}

bool parseMultiple(const uint8_t* p, size_t n, std::vector<Bytes>& parts) {
    parts.clear();
    if (!p || n < 2) return false;
    const size_t count = get16(p);
    if (2 + 2 * count > n) return false;
    std::vector<size_t> off(count);
    for (size_t k = 0; k < count; ++k) off[k] = get16(p + 2 + 2 * k);
    for (size_t k = 0; k < count; ++k) {
        const size_t start = off[k];
        const size_t end = (k + 1 < count) ? off[k + 1] : n;
        if (start < 2 + 2 * count || end > n || start > end) return false;
        parts.emplace_back(p + start, p + end);
    }
    return true;
}

Bytes attrListData(const std::vector<uint16_t>& attrs) {
    Bytes o;
    put16(o, uint16_t(attrs.size()));
    for (uint16_t a : attrs) put16(o, a);
    return o;
}

bool parseAttrListData(const uint8_t* p, size_t n, std::vector<uint16_t>& attrs) {
    attrs.clear();
    if (!p || n < 2) return false;
    const size_t count = get16(p);
    if (2 + 2 * count > n) return false;
    for (size_t k = 0; k < count; ++k) attrs.push_back(get16(p + 2 + 2 * k));
    return true;
}

Bytes attrListReply(const std::vector<AttrResult>& res) {
    Bytes o;
    put16(o, uint16_t(res.size()));
    for (const AttrResult& r : res) {
        put16(o, r.attr);
        put8(o, r.status);
        put8(o, 0);
        if (r.status == ST_OK) o.insert(o.end(), r.value.begin(), r.value.end());
    }
    return o;
}

// ----------------------------------------------------- Типы данных CIP ------
int typeSize(uint16_t t) {
    switch (t) {
        case T_BOOL: case T_SINT: case T_USINT: case T_BYTE: return 1;
        case T_INT: case T_UINT: case T_WORD: case T_DATE:
        case T_ITIME: case T_ENGUNIT: return 2;
        case T_DINT: case T_UDINT: case T_DWORD: case T_REAL:
        case T_STIME: case T_TIME_OF_DAY: case T_FTIME: case T_TIME: return 4;
        case T_LINT: case T_ULINT: case T_LWORD: case T_LREAL:
        case T_DATE_AND_TIME: case T_LTIME: return 8;
        default: return -1;
    }
}

bool typeSigned(uint16_t t) {
    switch (t) {
        case T_SINT: case T_INT: case T_DINT: case T_LINT:
        case T_STIME: case T_TIME: return true;
        default: return false;
    }
}

bool typeReal(uint16_t t) { return t == T_REAL || t == T_LREAL; }

const char* typeName(uint16_t t) {
    switch (t) {
        case T_BOOL: return "BOOL";
        case T_SINT: return "SINT";
        case T_INT: return "INT";
        case T_DINT: return "DINT";
        case T_LINT: return "LINT";
        case T_USINT: return "USINT";
        case T_UINT: return "UINT";
        case T_UDINT: return "UDINT";
        case T_ULINT: return "ULINT";
        case T_REAL: return "REAL";
        case T_LREAL: return "LREAL";
        case T_STIME: return "STIME";
        case T_DATE: return "DATE";
        case T_TIME_OF_DAY: return "TIME_OF_DAY";
        case T_DATE_AND_TIME: return "DATE_AND_TIME";
        case T_STRING: return "STRING";
        case T_BYTE: return "BYTE";
        case T_WORD: return "WORD";
        case T_DWORD: return "DWORD";
        case T_LWORD: return "LWORD";
        case T_STRING2: return "STRING2";
        case T_FTIME: return "FTIME";
        case T_LTIME: return "LTIME";
        case T_ITIME: return "ITIME";
        case T_STRINGN: return "STRINGN";
        case T_SHORT_STRING: return "SHORT_STRING";
        case T_TIME: return "TIME";
        case T_EPATH: return "EPATH";
        case T_ENGUNIT: return "ENGUNIT";
        case T_STRINGI: return "STRINGI";
        case T_STRUCT: return "STRUCT";
        default: return "";
    }
}

std::string typeText(uint16_t t) {
    const char* n = typeName(t);
    if (*n) return n;
    char b[32];
    std::snprintf(b, sizeof(b), "тип 0x%02X", unsigned(t));
    return b;
}

bool decodeValue(uint16_t type, const uint8_t* p, size_t n, double& out) {
    const int sz = typeSize(type);
    if (sz <= 0 || !p || n < size_t(sz)) return false;
    if (type == T_BOOL) {
        out = p[0] ? 1.0 : 0.0;
        return true;
    }
    if (type == T_REAL) {
        float f;
        std::memcpy(&f, p, 4);
        out = double(f);
        return true;
    }
    if (type == T_LREAL) {
        double d;
        std::memcpy(&d, p, 8);
        out = d;
        return true;
    }
    if (typeSigned(type)) out = double(rdInt(p, sz));
    else                  out = double(rdUint(p, sz));
    return true;
}

bool encodeValue(uint16_t type, double v, Bytes& o) {
    const int sz = typeSize(type);
    if (sz <= 0) return false;
    if (type == T_BOOL) {
        put8(o, v != 0.0 ? 0xFF : 0x00);
        return true;
    }
    if (type == T_REAL) {
        float f = float(v);
        uint8_t b[4];
        std::memcpy(b, &f, 4);
        o.insert(o.end(), b, b + 4);
        return true;
    }
    if (type == T_LREAL) {
        uint8_t b[8];
        std::memcpy(b, &v, 8);
        o.insert(o.end(), b, b + 8);
        return true;
    }
    if (typeSigned(type)) {
        const double lim = std::pow(2.0, sz * 8 - 1);
        double x = v < 0 ? std::ceil(v - 0.5) : std::floor(v + 0.5);
        if (x < -lim) x = -lim;
        if (x > lim - 1) x = lim - 1;
        wrUint(o, uint64_t(int64_t(x)), sz);
    } else {
        double x = std::floor(v + 0.5);
        if (x < 0) x = 0;
        const double lim = std::pow(2.0, sz * 8);
        if (x > lim - 1) x = lim - 1;
        wrUint(o, uint64_t(x), sz);
    }
    return true;
}

std::string valueText(uint16_t type, const uint8_t* p, size_t n) {
    char b[64];
    if (type == T_STRING) {
        if (n < 2) return "?";
        const size_t len = get16(p);
        if (2 + len > n) return "?";
        return "«" + std::string(reinterpret_cast<const char*>(p + 2), len) + "»";
    }
    if (type == T_SHORT_STRING) {
        if (n < 1) return "?";
        const size_t len = p[0];
        if (1 + len > n) return "?";
        return "«" + std::string(reinterpret_cast<const char*>(p + 1), len) + "»";
    }
    double v = 0;
    if (!decodeValue(type, p, n, v)) return "?";
    if (type == T_BOOL) return v != 0 ? "1" : "0";
    if (typeReal(type)) {
        std::snprintf(b, sizeof(b), "%g", v);
        return b;
    }
    if (typeSigned(type)) std::snprintf(b, sizeof(b), "%lld", static_cast<long long>(v));
    else                  std::snprintf(b, sizeof(b), "%llu", static_cast<unsigned long long>(v));
    return b;
}

void encString(Bytes& o, const std::string& s) {
    put16(o, uint16_t(s.size()));
    o.insert(o.end(), s.begin(), s.end());
}

void encShortString(Bytes& o, const std::string& s) {
    const size_t len = s.size() > 255 ? 255 : s.size();
    put8(o, uint8_t(len));
    o.insert(o.end(), s.begin(), s.begin() + len);
}

// ------------------------------------------------------------ Logix ---------
void encTypeHeader(Bytes& o, uint16_t type, uint16_t handle) {
    if (type == T_STRUCT) {
        put16(o, T_STRUCT);
        put16(o, handle);
    } else {
        put16(o, type);
    }
}

Bytes readTag(const Bytes& path, uint16_t elements) {
    Bytes data;
    put16(data, elements);
    return request(SVC_READ_TAG, path, data);
}

Bytes readTagFrag(const Bytes& path, uint16_t elements, uint32_t byteOffset) {
    Bytes data;
    put16(data, elements);
    put32(data, byteOffset);
    return request(SVC_READ_TAG_FRAG, path, data);
}

Bytes writeTag(const Bytes& path, uint16_t type, uint16_t elements, const Bytes& value) {
    Bytes data;
    encTypeHeader(data, type, 0);
    put16(data, elements);
    data.insert(data.end(), value.begin(), value.end());
    return request(SVC_WRITE_TAG, path, data);
}

Bytes writeTagFrag(const Bytes& path, uint16_t type, uint16_t elements, uint32_t byteOffset,
                   const Bytes& value) {
    Bytes data;
    encTypeHeader(data, type, 0);
    put16(data, elements);
    put32(data, byteOffset);
    data.insert(data.end(), value.begin(), value.end());
    return request(SVC_WRITE_TAG_FRAG, path, data);
}

Bytes readModifyWrite(const Bytes& path, const Bytes& orMask, const Bytes& andMask) {
    Bytes data;
    put16(data, uint16_t(orMask.size()));
    data.insert(data.end(), orMask.begin(), orMask.end());
    data.insert(data.end(), andMask.begin(), andMask.end());
    return request(SVC_READ_MOD_WRITE, path, data);
}

Bytes getInstanceAttrs(uint32_t startInstance, const std::vector<uint16_t>& attrs) {
    return request(SVC_GET_INST_ATTRS, pathTo(CLASS_SYMBOL, startInstance), attrListData(attrs));
}

bool parseTagValue(const uint8_t* p, size_t n, CipValue& v) {
    if (!p || n < 2) return false;
    const uint16_t t = get16(p);
    if (t == T_STRUCT) {
        if (n < 4) return false;
        v.type = T_STRUCT;
        v.handle = get16(p + 2);
        v.data.assign(p + 4, p + n);
    } else {
        v.type = t;
        v.handle = 0;
        v.data.assign(p + 2, p + n);
    }
    return true;
}

bool parseSymbolList(const uint8_t* p, size_t n, std::vector<SymbolEntry>& out) {
    out.clear();
    if (!p) return false;
    size_t i = 0;
    while (i < n) {
        // UDINT номер, UINT длина имени, имя, UINT слово типа — подряд, без
        // выравнивания.
        if (i + 6 > n) return false;
        SymbolEntry e;
        e.instance = get32(p + i);
        const size_t len = get16(p + i + 4);
        if (i + 6 + len + 2 > n) return false;
        e.name.assign(reinterpret_cast<const char*>(p + i + 6), len);
        e.symbolType = get16(p + i + 6 + len);
        i += 6 + len + 2;
        out.push_back(std::move(e));
    }
    return true;
}

void bitMasks(size_t bitsSize, unsigned bit, bool value, Bytes& orMask, Bytes& andMask) {
    if (bitsSize == 0) bitsSize = 1;
    orMask.assign(bitsSize, 0x00);
    andMask.assign(bitsSize, 0xFF);
    const size_t byte = bit / 8;
    if (byte >= bitsSize) return;
    const uint8_t m = uint8_t(1u << (bit % 8));
    if (value) orMask[byte] = uint8_t(orMask[byte] | m);
    else       andMask[byte] = uint8_t(andMask[byte] & ~m);
}

// ---------------------------------------------------------- Подписи --------
const char* commandName(uint16_t cmd) {
    switch (cmd) {
        case CMD_NOP: return "NOP";
        case CMD_LIST_SERVICES: return "ListServices";
        case CMD_LIST_IDENTITY: return "ListIdentity";
        case CMD_LIST_INTERFACES: return "ListInterfaces";
        case CMD_REGISTER_SESSION: return "RegisterSession";
        case CMD_UNREGISTER_SESSION: return "UnRegisterSession";
        case CMD_SEND_RR_DATA: return "SendRRData";
        case CMD_SEND_UNIT_DATA: return "SendUnitData";
        case CMD_INDICATE_STATUS: return "IndicateStatus";
        case CMD_CANCEL: return "Cancel";
        default: return "";
    }
}

const char* encapStatusName(uint32_t st) {
    switch (st) {
        case ENCAP_OK: return "успех";
        case ENCAP_BAD_COMMAND: return "команда не поддерживается";
        case ENCAP_NO_MEMORY: return "нет памяти";
        case ENCAP_BAD_DATA: return "неверные данные";
        case ENCAP_BAD_SESSION: return "неверный описатель сессии";
        case ENCAP_BAD_LENGTH: return "неверная длина";
        case ENCAP_BAD_VERSION: return "версия протокола не поддерживается";
        default: return "";
    }
}

std::string encapStatusText(uint32_t st) {
    const char* n = encapStatusName(st);
    char b[128];
    if (*n) {
        std::snprintf(b, sizeof(b), "0x%04X %s", unsigned(st), n);
        return b;
    }
    std::snprintf(b, sizeof(b), "статус 0x%04X", unsigned(st));
    return b;
}

const char* statusName(uint8_t st) {
    switch (st) {
        case 0x00: return "успех";
        case 0x01: return "сбой соединения";
        case 0x02: return "ресурс недоступен";
        case 0x03: return "неверное значение параметра";
        case 0x04: return "ошибка сегмента пути";
        case 0x05: return "путь не найден";
        case 0x06: return "передача частичная";
        case 0x07: return "соединение потеряно";
        case 0x08: return "служба не поддерживается";
        case 0x09: return "неверное значение атрибута";
        case 0x0A: return "ошибка в списке атрибутов";
        case 0x0B: return "уже в запрошенном режиме";
        case 0x0C: return "конфликт состояния объекта";
        case 0x0D: return "объект уже существует";
        case 0x0E: return "атрибут не записывается";
        case 0x0F: return "нарушение прав";
        case 0x10: return "конфликт состояния устройства";
        case 0x11: return "ответ слишком велик";
        case 0x12: return "фрагментация простого значения";
        case 0x13: return "мало данных";
        case 0x14: return "атрибут не поддерживается";
        case 0x15: return "много данных";
        case 0x16: return "объект не существует";
        case 0x17: return "последовательность фрагментов не начата";
        case 0x18: return "нет сохранённых данных атрибута";
        case 0x19: return "сбой сохранения";
        case 0x1A: return "запрос слишком велик для маршрута";
        case 0x1B: return "ответ слишком велик для маршрута";
        case 0x1C: return "в списке нет атрибута";
        case 0x1D: return "неверный список значений атрибутов";
        case 0x1E: return "ошибка встроенной службы";
        case 0x1F: return "ошибка изготовителя";
        case 0x20: return "неверный параметр";
        case 0x21: return "значение уже записано";
        case 0x22: return "получен неожиданный ответ";
        case 0x25: return "несовпадение ключа в пути";
        case 0x26: return "неверный размер пути";
        case 0x27: return "неожиданный атрибут в списке";
        case 0x28: return "неверный номер члена";
        case 0x29: return "член не записывается";
        case 0x2A: return "общий сбой сервера Group 2";
        case 0x2B: return "неизвестная ошибка Modbus";
        case 0x2C: return "атрибут не читается";
        case 0x2D: return "экземпляр не удаляется";
        case 0x2E: return "служба не поддерживается для этого пути";
        default: return "";
    }
}

std::string statusText(uint8_t st) {
    const char* n = statusName(st);
    char b[160];
    if (*n) {
        std::snprintf(b, sizeof(b), "0x%02X %s", unsigned(st), n);
        return b;
    }
    std::snprintf(b, sizeof(b), "статус 0x%02X", unsigned(st));
    return b;
}

const char* serviceName(uint8_t svc) {
    switch (svc) {
        case 0x01: return "Get_Attributes_All";
        case 0x02: return "Set_Attributes_All";
        case 0x03: return "Get_Attribute_List";
        case 0x04: return "Set_Attribute_List";
        case 0x05: return "Reset";
        case 0x06: return "Start";
        case 0x07: return "Stop";
        case 0x08: return "Create";
        case 0x09: return "Delete";
        case 0x0A: return "Multiple_Service_Packet";
        case 0x0D: return "Apply_Attributes";
        case 0x0E: return "Get_Attribute_Single";
        case 0x10: return "Set_Attribute_Single";
        case 0x11: return "Find_Next_Object_Instance";
        case 0x15: return "Restore";
        case 0x16: return "Save";
        case 0x17: return "NOP";
        case 0x4C: return "Read Tag";
        case 0x4D: return "Write Tag";
        case 0x4E: return "Forward_Close / Read Modify Write";
        case 0x52: return "Unconnected_Send / Read Tag Fragmented";
        case 0x53: return "Write Tag Fragmented";
        case 0x54: return "Forward_Open";
        case 0x55: return "Get_Instance_Attribute_List";
        case 0x5A: return "Get_Connection_Owner";
        case 0x5B: return "Large_Forward_Open";
        default: return "";
    }
}

const char* itemName(uint16_t type) {
    switch (type) {
        case ITEM_NULL_ADDR: return "нулевой адрес";
        case ITEM_LIST_IDENTITY: return "ListIdentity";
        case ITEM_CONNECTED_ADDR: return "адрес соединения";
        case ITEM_CONNECTED_DATA: return "данные соединения";
        case ITEM_UNCONNECTED_DATA: return "данные без соединения";
        case ITEM_LIST_SERVICES: return "ListServices";
        case ITEM_SOCKADDR_OT: return "sockaddr O→T";
        case ITEM_SOCKADDR_TO: return "sockaddr T→O";
        case ITEM_SEQUENCED_ADDR: return "адрес с номером";
        default: return "";
    }
}

const char* className(uint16_t cls) {
    switch (cls) {
        case CLASS_IDENTITY: return "Identity";
        case CLASS_MSG_ROUTER: return "Message Router";
        case 0x03: return "DeviceNet";
        case CLASS_ASSEMBLY: return "Assembly";
        case 0x05: return "Connection";
        case CLASS_CONN_MGR: return "Connection Manager";
        case 0x07: return "Register";
        case CLASS_SYMBOL: return "Symbol";
        case CLASS_TEMPLATE: return "Template";
        case 0x64: return "Program name";
        case CLASS_TCPIP: return "TCP/IP Interface";
        case CLASS_ETH_LINK: return "Ethernet Link";
        default: return "";
    }
}

// ---------------------------------------------------------- Монитор --------
static void hexTail(std::string& s, const uint8_t* p, size_t n, size_t limit = 16) {
    char b[8];
    const size_t m = n < limit ? n : limit;
    for (size_t i = 0; i < m; ++i) {
        std::snprintf(b, sizeof(b), "%02X ", p[i]);
        s += b;
    }
    if (n > m) s += "…";
    else if (!s.empty() && s.back() == ' ') s.pop_back();
}

static std::string cipText(const Bytes& cip) {
    if (cip.empty()) return "CIP: пусто";
    std::string s;
    char b[96];
    if (cip[0] & SVC_REPLY) {
        Response r;
        if (!decResponse(cip.data(), cip.size(), r)) return "CIP: ответ не разобран";
        const char* nm = serviceName(r.service);
        if (*nm) std::snprintf(b, sizeof(b), "ответ %s", nm);
        else     std::snprintf(b, sizeof(b), "ответ службы 0x%02X", unsigned(r.service));
        s = b;
        s += ", " + statusText(r.status);
        if (!r.data.empty()) {
            s += ", данные ";
            hexTail(s, r.data.data(), r.data.size());
        }
        return s;
    }
    Request q;
    if (!decRequest(cip.data(), cip.size(), q)) return "CIP: запрос не разобран";
    const char* nm = serviceName(q.service);
    if (*nm) std::snprintf(b, sizeof(b), "%s", nm);
    else     std::snprintf(b, sizeof(b), "служба 0x%02X", unsigned(q.service));
    s = b;
    s += " → " + pathText(q.path.data(), q.path.size());
    if (q.service == SVC_UNCONN_SEND) {
        Bytes emb, route;
        if (parseUnconnectedSend(q.data.data(), q.data.size(), emb, route))
            s += " {" + cipText(emb) + "}";
    } else if (!q.data.empty()) {
        s += ", данные ";
        hexTail(s, q.data.data(), q.data.size());
    }
    return s;
}

std::string packetText(const uint8_t* p, size_t n) {
    Header h;
    if (!parseHeader(p, n, h)) return "EtherNet/IP: короче заголовка";
    std::string s;
    char b[256];
    const char* nm = commandName(h.command);
    if (*nm) std::snprintf(b, sizeof(b), "%s", nm);
    else     std::snprintf(b, sizeof(b), "команда 0x%04X", unsigned(h.command));
    s = b;
    if (h.session) {
        std::snprintf(b, sizeof(b), ", сессия 0x%08X", unsigned(h.session));
        s += b;
    }
    if (h.status != ENCAP_OK) s += ", " + encapStatusText(h.status);
    const size_t have = n > HEADER_SIZE ? n - HEADER_SIZE : 0;
    const uint8_t* d = p + HEADER_SIZE;
    const size_t len = have < h.length ? have : h.length;
    if (h.command == CMD_SEND_RR_DATA || h.command == CMD_SEND_UNIT_DATA) {
        Bytes cip;
        bool ok = false;
        if (h.command == CMD_SEND_RR_DATA) {
            ok = parseSendRRData(d, len, cip);
        } else {
            uint32_t id = 0;
            uint16_t seq = 0;
            ok = parseSendUnitData(d, len, id, seq, cip);
            if (ok) {
                std::snprintf(b, sizeof(b), ", соединение 0x%08X №%u", unsigned(id), unsigned(seq));
                s += b;
            }
        }
        s += ": ";
        s += ok ? cipText(cip) : "CPF не разобран";
    } else if (h.command == CMD_LIST_IDENTITY && len >= 6) {
        Identity id;
        if (parseListIdentity(d, len, id)) {
            std::snprintf(b, sizeof(b), ": «%s», изг. %u, тип %u, код %u, №%u, вер. %u.%u",
                          id.product.c_str(), unsigned(id.vendor), unsigned(id.deviceType),
                          unsigned(id.productCode), unsigned(id.serial), unsigned(id.major),
                          unsigned(id.minor));
            s += b;
        }
    } else if (h.command == CMD_REGISTER_SESSION && len >= 4) {
        uint16_t ver = 0, flags = 0;
        parseRegisterSession(d, len, ver, flags);
        std::snprintf(b, sizeof(b), ", версия %u", unsigned(ver));
        s += b;
    } else if (len) {
        s += ", ";
        std::string t;
        hexTail(t, d, len);
        s += t;
    }
    return s;
}

}  // namespace eip
}  // namespace mb
