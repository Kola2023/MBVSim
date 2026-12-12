// Реализация модели точек EtherNet/IP. Пояснения — в eippoint.h.
#include "eippoint.h"

#include "datamodel.h"
#include "traffic.h"
#include "types.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace mb {

// ------------------------------------------------------------- Таблица ------
void EipPointTable::insert(size_t i, const EipPoint& p) {
    if (i > pts_.size()) i = pts_.size();
    pts_.insert(pts_.begin() + long(i), p);
}

bool EipPointTable::remove(size_t i) {
    if (i >= pts_.size()) return false;
    pts_.erase(pts_.begin() + long(i));
    return true;
}

int EipPointTable::findName(const std::string& name) const {
    for (size_t i = 0; i < pts_.size(); ++i)
        if (pts_[i].name == name) return int(i);
    return -1;
}

int EipPointTable::findAttr(uint16_t cls, uint32_t inst, uint16_t attr, int bit) const {
    for (size_t i = 0; i < pts_.size(); ++i) {
        const EipPoint& p = pts_[i];
        if (p.kind == EIP_ATTR && p.cls == cls && p.instance == inst && p.attr == attr &&
            p.bit == bit)
            return int(i);
    }
    return -1;
}

int EipPointTable::findTag(const std::string& tag, int bit) const {
    for (size_t i = 0; i < pts_.size(); ++i)
        if (pts_[i].kind == EIP_TAG && pts_[i].name == tag && pts_[i].bit == bit) return int(i);
    return -1;
}

int eipFindAssembly(const std::vector<EipAssembly>& asms, uint16_t instance) {
    for (size_t i = 0; i < asms.size(); ++i)
        if (asms[i].instance == instance) return int(i);
    return -1;
}

// --------------------------------------------------------------- Типы -------
bool eipFixedType(uint16_t t) { return eip::typeSize(t) > 0; }

size_t eipPointSize(const EipPoint& p) {
    const int sz = eip::typeSize(p.type);
    return sz > 0 ? size_t(sz) : 0;
}

const std::vector<uint16_t>& eipTypeList() {
    static const std::vector<uint16_t> list = {
        eip::T_BOOL, eip::T_SINT, eip::T_INT, eip::T_DINT, eip::T_LINT,
        eip::T_USINT, eip::T_UINT, eip::T_UDINT, eip::T_ULINT,
        eip::T_REAL, eip::T_LREAL,
        eip::T_BYTE, eip::T_WORD, eip::T_DWORD, eip::T_LWORD,
    };
    return list;
}

bool eipPointPath(const EipPoint& p, eip::Bytes& out, std::string& why) {
    out.clear();
    why.clear();
    switch (p.kind) {
        case EIP_ATTR:
            if (p.cls == 0) { why = "класс не задан"; return false; }
            if (p.attr == 0) { why = "атрибут не задан"; return false; }
            out = eip::pathTo(p.cls, p.instance, p.attr);
            return true;
        case EIP_ASSEMBLY:
            out = eip::pathTo(eip::CLASS_ASSEMBLY, p.asmInstance, eip::ASM_DATA);
            return true;
        case EIP_TAG:
            return eip::pathTag(p.name, out, why);
    }
    why = "неизвестный вид точки";
    return false;
}

// ------------------------------------------------------------ Проверка ------
std::string eipPointCheck(const EipPointTable& t, const std::vector<EipAssembly>& asms,
                          const EipPoint& p, int self) {
    if (p.name.empty()) return "Имя точки не задано.";
    if (p.name.size() > 120) return "Имя точки длиннее 120 символов.";
    const int same = t.findName(p.name);
    if (same >= 0 && same != self) return "Точка с таким именем уже есть.";
    if (!eipFixedType(p.type))
        return "Тип данных должен быть фиксированной длины (BOOL…LREAL, BYTE…LWORD).";
    const size_t sz = eipPointSize(p);
    if (p.bit >= 0 && size_t(p.bit) >= sz * 8) {
        char b[96];
        std::snprintf(b, sizeof(b), "Бит %d выходит за размер типа %s (%u бит).", p.bit,
                      eip::typeText(p.type).c_str(), unsigned(sz * 8));
        return b;
    }
    switch (p.kind) {
        case EIP_ATTR: {
            if (p.cls == 0) return "Класс не может быть нулевым.";
            if (p.attr == 0) return "Атрибут не может быть нулевым.";
            const int dup = t.findAttr(p.cls, p.instance, p.attr, p.bit);
            if (dup >= 0 && dup != self)
                return "Точка с таким классом, экземпляром, атрибутом и битом уже есть.";
            break;
        }
        case EIP_ASSEMBLY: {
            const int ai = eipFindAssembly(asms, p.asmInstance);
            if (ai < 0) {
                char b[96];
                std::snprintf(b, sizeof(b), "Сборки с экземпляром %u нет.",
                              unsigned(p.asmInstance));
                return b;
            }
            if (size_t(p.asmOffset) + sz > size_t(asms[size_t(ai)].size)) {
                char b[128];
                std::snprintf(b, sizeof(b),
                              "Значение со смещением %u не умещается в сборку размером %u окт.",
                              unsigned(p.asmOffset), unsigned(asms[size_t(ai)].size));
                return b;
            }
            break;
        }
        case EIP_TAG: {
            eip::Bytes path;
            std::string why;
            if (!eip::pathTag(p.name, path, why))
                return "Имя тега не годится: " + why + ".";
            break;
        }
    }
    if (p.bind.enabled) {
        if (p.bind.scale == 0.0) return "Множитель привязки не может быть нулём.";
    }
    return "";
}

std::string eipAssemblyCheck(const std::vector<EipAssembly>& asms, const EipAssembly& a,
                             int self) {
    if (a.instance == 0) return "Экземпляр сборки не может быть нулевым.";
    if (a.size == 0) return "Размер сборки не может быть нулевым.";
    if (a.size > 1400) return "Размер сборки больше 1400 октетов не поместится в один запрос.";
    const int dup = eipFindAssembly(asms, a.instance);
    if (dup >= 0 && dup != self) return "Сборка с таким экземпляром уже есть.";
    return "";
}

// ------------------------------------------------- Чтение и запись ----------
namespace {

double readBound(const SlaveDevice& d, const IecBinding& b, bool& ok) {
    const double raw = bindingRead(d, b, ok);
    const double scale = (b.scale != 0.0) ? b.scale : 1.0;
    return raw * scale + b.offset;
}

void writeBound(SlaveDevice& d, const IecBinding& b, double v) {
    const double scale = (b.scale != 0.0) ? b.scale : 1.0;
    bindingWrite(d, b, (v - b.offset) / scale);
    const uint32_t n = SlaveDevice::isBitTable(b.table) ? 1u : uint32_t(formatRegCount(b.format));
    // Код функции 0: записал не Modbus-мастер, а EtherNet/IP — как у МЭК и BACnet.
    d.noteMasterWrite(b.table, b.address, n, 0, nowMillis());
}

// Привести значение к типу точки: битовой нужен 0/1, целой — целое.
double shape(const EipPoint& p, double v) {
    if (p.bit >= 0 || p.type == eip::T_BOOL) return v != 0.0 ? 1.0 : 0.0;
    if (eip::typeReal(p.type)) return v;
    return v < 0 ? std::ceil(v - 0.5) : std::floor(v + 0.5);
}

}  // namespace

double eipRead(const SlaveDevice& d, const EipPoint& p, bool* ok) {
    if (ok) *ok = true;
    if (p.bind.enabled) {
        bool good = true;
        const double v = shape(p, readBound(d, p.bind, good));
        if (ok) *ok = good;
        return v;
    }
    return shape(p, p.value);
}

void eipWriteValue(SlaveDevice& d, EipPoint& p, double v) {
    const double eff = shape(p, v);
    p.value = eff;
    if (p.bind.enabled) writeBound(d, p.bind, eff);
}

void eipStoreValue(SlaveDevice& d, EipPoint& p, double v, uint64_t nowUs) {
    p.value = shape(p, v);
    p.timeUs = nowUs;
    p.fresh = true;
    p.haveValue = true;
    p.lastError.clear();
    if (p.bind.enabled) writeBound(d, p.bind, p.value);
}

bool eipEncodeValue(const SlaveDevice& d, const EipPoint& p, eip::Bytes& out) {
    const size_t sz = eipPointSize(p);
    if (!sz) return false;
    const double v = eipRead(d, p);
    if (p.bit < 0) return eip::encodeValue(p.type, v, out);
    // Битовая точка: элемент, в котором поднят только её бит.
    eip::Bytes b(sz, 0);
    if (v != 0.0) b[size_t(p.bit) / 8] = uint8_t(1u << (size_t(p.bit) % 8));
    out.insert(out.end(), b.begin(), b.end());
    return true;
}

bool eipStoreRaw(SlaveDevice& d, EipPoint& p, const uint8_t* data, size_t n, uint64_t nowUs) {
    const size_t sz = eipPointSize(p);
    if (!sz || !data || n < sz) return false;
    if (p.bit >= 0) {
        const size_t byte = size_t(p.bit) / 8;
        const bool on = (data[byte] >> (size_t(p.bit) % 8)) & 1;
        eipStoreValue(d, p, on ? 1.0 : 0.0, nowUs);
        return true;
    }
    double v = 0;
    if (!eip::decodeValue(p.type, data, n, v)) return false;
    eipStoreValue(d, p, v, nowUs);
    return true;
}

// -------------------------------------------- Атрибуты и сборки адаптера ----
namespace {

// Общий сбор группы точек одного адреса: небитовая задаёт значение, битовые
// поднимают свои биты. Сравнение адресов — через match.
template <class Match>
bool encodeGroup(const SlaveDevice& d, const EipPointTable& t, Match match, eip::Bytes& out,
                 uint16_t* type) {
    const EipPoint* whole = nullptr;
    std::vector<const EipPoint*> bits;
    for (size_t i = 0; i < t.size(); ++i) {
        const EipPoint& p = t.at(i);
        if (!match(p)) continue;
        if (p.bit < 0) {
            if (!whole) whole = &p;
        } else {
            bits.push_back(&p);
        }
    }
    if (!whole && bits.empty()) return false;
    const EipPoint& shapeOf = whole ? *whole : *bits.front();
    const size_t sz = eipPointSize(shapeOf);
    if (!sz) return false;
    if (type) *type = shapeOf.type;
    eip::Bytes buf;
    if (whole) {
        if (!eip::encodeValue(whole->type, eipRead(d, *whole), buf)) return false;
    } else {
        buf.assign(sz, 0);
    }
    if (buf.size() < sz) buf.resize(sz, 0);
    for (const EipPoint* p : bits) {
        if (size_t(p->bit) >= sz * 8) continue;
        const size_t byte = size_t(p->bit) / 8;
        const uint8_t m = uint8_t(1u << (size_t(p->bit) % 8));
        if (eipRead(d, *p) != 0.0) buf[byte] = uint8_t(buf[byte] | m);
        else                       buf[byte] = uint8_t(buf[byte] & ~m);
    }
    out.insert(out.end(), buf.begin(), buf.end());
    return true;
}

template <class Match>
bool decodeGroup(SlaveDevice& d, EipPointTable& t, Match match, const uint8_t* p, size_t n,
                 uint64_t nowUs, bool onlyWritable) {
    bool any = false;
    for (size_t i = 0; i < t.size(); ++i) {
        EipPoint& pt = t.at(i);
        if (!match(pt)) continue;
        if (onlyWritable && !pt.writable) continue;
        if (eipStoreRaw(d, pt, p, n, nowUs)) any = true;
    }
    return any;
}

}  // namespace

bool eipEncodeAttr(const SlaveDevice& d, const EipPointTable& t, uint16_t cls, uint32_t inst,
                   uint16_t attr, eip::Bytes& out, uint16_t* type) {
    return encodeGroup(d, t, [&](const EipPoint& p) {
        return p.kind == EIP_ATTR && p.cls == cls && p.instance == inst && p.attr == attr;
    }, out, type);
}

bool eipDecodeAttr(SlaveDevice& d, EipPointTable& t, uint16_t cls, uint32_t inst, uint16_t attr,
                   const uint8_t* p, size_t n, uint64_t nowUs, bool onlyWritable) {
    return decodeGroup(d, t, [&](const EipPoint& pt) {
        return pt.kind == EIP_ATTR && pt.cls == cls && pt.instance == inst && pt.attr == attr;
    }, p, n, nowUs, onlyWritable);
}

bool eipEncodeTag(const SlaveDevice& d, const EipPointTable& t, const std::string& tag,
                  eip::Bytes& out, uint16_t* type) {
    return encodeGroup(d, t, [&](const EipPoint& p) {
        return p.kind == EIP_TAG && p.name == tag;
    }, out, type);
}

bool eipDecodeTag(SlaveDevice& d, EipPointTable& t, const std::string& tag, const uint8_t* p,
                  size_t n, uint64_t nowUs, bool onlyWritable) {
    return decodeGroup(d, t, [&](const EipPoint& pt) {
        return pt.kind == EIP_TAG && pt.name == tag;
    }, p, n, nowUs, onlyWritable);
}

std::vector<uint16_t> eipAttrsOf(const EipPointTable& t, uint16_t cls, uint32_t inst) {
    std::vector<uint16_t> out;
    for (size_t i = 0; i < t.size(); ++i) {
        const EipPoint& p = t.at(i);
        if (p.kind != EIP_ATTR || p.cls != cls || p.instance != inst) continue;
        bool have = false;
        for (uint16_t a : out) if (a == p.attr) { have = true; break; }
        if (!have) out.push_back(p.attr);
    }
    for (size_t i = 1; i < out.size(); ++i)
        for (size_t k = i; k > 0 && out[k] < out[k - 1]; --k)
            std::swap(out[k], out[k - 1]);
    return out;
}

void eipAssemblyData(const SlaveDevice& d, const EipPointTable& t, const EipAssembly& a,
                     eip::Bytes& out) {
    eip::Bytes buf(a.size, 0);
    for (size_t i = 0; i < t.size(); ++i) {
        const EipPoint& p = t.at(i);
        if (p.kind != EIP_ASSEMBLY || p.asmInstance != a.instance) continue;
        const size_t sz = eipPointSize(p);
        if (!sz || size_t(p.asmOffset) + sz > buf.size()) continue;
        if (p.bit >= 0) {
            if (size_t(p.bit) >= sz * 8) continue;
            const size_t byte = size_t(p.asmOffset) + size_t(p.bit) / 8;
            const uint8_t m = uint8_t(1u << (size_t(p.bit) % 8));
            if (eipRead(d, p) != 0.0) buf[byte] = uint8_t(buf[byte] | m);
            continue;
        }
        eip::Bytes v;
        if (!eip::encodeValue(p.type, eipRead(d, p), v) || v.size() != sz) continue;
        std::memcpy(buf.data() + p.asmOffset, v.data(), sz);
    }
    out.insert(out.end(), buf.begin(), buf.end());
}

bool eipAssemblyStore(SlaveDevice& d, EipPointTable& t, const EipAssembly& a, const uint8_t* p,
                      size_t n, uint64_t nowUs) {
    if (!p || n < a.size) return false;
    bool any = false;
    for (size_t i = 0; i < t.size(); ++i) {
        EipPoint& pt = t.at(i);
        if (pt.kind != EIP_ASSEMBLY || pt.asmInstance != a.instance) continue;
        const size_t sz = eipPointSize(pt);
        if (!sz || size_t(pt.asmOffset) + sz > n) continue;
        if (eipStoreRaw(d, pt, p + pt.asmOffset, n - pt.asmOffset, nowUs)) any = true;
    }
    return any;
}

int eipFindByPath(const EipPointTable& t, const eip::Path& path) {
    if (!path.tag.empty()) {
        const int i = t.findTag(path.tag, -1);
        if (i >= 0) return i;
        // Битовая точка с тем же именем — когда у тега объявлены только биты.
        for (size_t k = 0; k < t.size(); ++k)
            if (t.at(k).kind == EIP_TAG && t.at(k).name == path.tag) return int(k);
        return -1;
    }
    if (path.hasClass && path.hasAttribute) {
        const uint32_t inst = path.hasInstance ? path.instance : 1;
        const int i = t.findAttr(uint16_t(path.cls), inst, uint16_t(path.attribute), -1);
        if (i >= 0) return i;
        for (size_t k = 0; k < t.size(); ++k) {
            const EipPoint& p = t.at(k);
            if (p.kind == EIP_ATTR && p.cls == path.cls && p.instance == inst &&
                p.attr == path.attribute)
                return int(k);
        }
    }
    return -1;
}

// ------------------------------------------------------------- Подписи ------
const char* eipKindName(EipKind k) {
    switch (k) {
        case EIP_ATTR: return "атрибут CIP";
        case EIP_ASSEMBLY: return "сборка";
        case EIP_TAG: return "тег Logix";
    }
    return "?";
}

std::string eipPointAddrText(const EipPoint& p) {
    char b[160];
    switch (p.kind) {
        case EIP_ATTR:
            std::snprintf(b, sizeof(b), "класс 0x%02X, экз. %u, атр. %u", unsigned(p.cls),
                          unsigned(p.instance), unsigned(p.attr));
            break;
        case EIP_ASSEMBLY:
            std::snprintf(b, sizeof(b), "сборка %u, смещение %u", unsigned(p.asmInstance),
                          unsigned(p.asmOffset));
            break;
        case EIP_TAG:
            std::snprintf(b, sizeof(b), "тег %s", p.name.c_str());
            break;
        default:
            std::snprintf(b, sizeof(b), "?");
            break;
    }
    std::string s = b;
    if (p.bit >= 0) {
        std::snprintf(b, sizeof(b), ", бит %d", p.bit);
        s += b;
    }
    return s;
}

std::string eipValueText(const EipPoint& p, double v) {
    char b[64];
    if (p.bit >= 0 || p.type == eip::T_BOOL) return v != 0.0 ? "1" : "0";
    if (eip::typeReal(p.type)) {
        std::snprintf(b, sizeof(b), "%g", v);
        return b;
    }
    if (eip::typeSigned(p.type)) std::snprintf(b, sizeof(b), "%lld", static_cast<long long>(v));
    else std::snprintf(b, sizeof(b), "%llu", static_cast<unsigned long long>(v < 0 ? 0 : v));
    return b;
}

std::string eipIdentityText(const EipIdentity& id) {
    char b[256];
    std::snprintf(b, sizeof(b), "«%s», изг. %u, тип %u, код %u, вер. %u.%u, №%u",
                  id.product.c_str(), unsigned(id.vendor), unsigned(id.deviceType),
                  unsigned(id.productCode), unsigned(id.major), unsigned(id.minor),
                  unsigned(id.serial));
    return b;
}

// ------------------------------------------------------------ Шаблоны -------
const std::vector<const char*>& eipTemplateNames() {
    static const std::vector<const char*> names = {
        "Модуль ввода-вывода: сборки 100 (вход) и 150 (выход)",
        "Датчик: атрибуты класса 0x64",
        "Контроллер Logix: четыре тега",
    };
    return names;
}

void eipApplyTemplate(int index, EipPointTable& pts, std::vector<EipAssembly>& asms) {
    pts.clear();
    asms.clear();
    EipPoint p;
    if (index == 0) {
        EipAssembly in;
        in.instance = 100;
        in.size = 8;
        in.name = "Вход";
        EipAssembly out;
        out.instance = 150;
        out.size = 8;
        out.writable = true;
        out.name = "Выход";
        asms.push_back(in);
        asms.push_back(out);
        for (int i = 0; i < 8; ++i) {
            p = EipPoint();
            p.kind = EIP_ASSEMBLY;
            p.asmInstance = 100;
            p.asmOffset = 0;
            p.type = eip::T_BYTE;
            p.bit = i;
            char nm[32];
            std::snprintf(nm, sizeof(nm), "Вход %d", i + 1);
            p.name = nm;
            p.bind.enabled = true;
            p.bind.table = TBL_DISCRETE;
            p.bind.address = uint16_t(i);
            pts.add(p);
        }
        p = EipPoint();
        p.kind = EIP_ASSEMBLY;
        p.asmInstance = 100;
        p.asmOffset = 2;
        p.type = eip::T_INT;
        p.name = "Измерение";
        p.bind.enabled = true;
        p.bind.table = TBL_INPUT;
        p.bind.format = FMT_SIGNED;
        p.bind.address = 0;
        pts.add(p);
        for (int i = 0; i < 8; ++i) {
            p = EipPoint();
            p.kind = EIP_ASSEMBLY;
            p.asmInstance = 150;
            p.asmOffset = 0;
            p.type = eip::T_BYTE;
            p.bit = i;
            p.writable = true;
            char nm[32];
            std::snprintf(nm, sizeof(nm), "Выход %d", i + 1);
            p.name = nm;
            p.bind.enabled = true;
            p.bind.table = TBL_COIL;
            p.bind.address = uint16_t(i);
            pts.add(p);
        }
        p = EipPoint();
        p.kind = EIP_ASSEMBLY;
        p.asmInstance = 150;
        p.asmOffset = 2;
        p.type = eip::T_INT;
        p.writable = true;
        p.name = "Задание";
        p.bind.enabled = true;
        p.bind.table = TBL_HOLDING;
        p.bind.format = FMT_SIGNED;
        p.bind.address = 0;
        pts.add(p);
        return;
    }
    if (index == 1) {
        struct Def { const char* name; uint16_t attr; uint16_t type; Table t; Format f; uint16_t a; };
        static const Def defs[] = {
            {"Температура", 1, eip::T_REAL,  TBL_INPUT,   FMT_FLOAT, 0},
            {"Давление",    2, eip::T_REAL,  TBL_INPUT,   FMT_FLOAT, 2},
            {"Состояние",   3, eip::T_DWORD, TBL_INPUT,   FMT_ULONG,  4},
            {"Уставка",     4, eip::T_REAL,  TBL_HOLDING, FMT_FLOAT, 0},
        };
        for (const Def& dd : defs) {
            p = EipPoint();
            p.kind = EIP_ATTR;
            p.cls = 0x64;
            p.instance = 1;
            p.attr = dd.attr;
            p.type = dd.type;
            p.name = dd.name;
            p.writable = (dd.t == TBL_HOLDING);
            p.bind.enabled = true;
            p.bind.table = dd.t;
            p.bind.format = dd.f;
            p.bind.address = dd.a;
            pts.add(p);
        }
        return;
    }
    if (index == 2) {
        struct Def { const char* name; uint16_t type; Table t; Format f; uint16_t a; bool w; };
        static const Def defs[] = {
            {"Counter",      eip::T_DINT, TBL_HOLDING, FMT_LONG,   0, false},
            {"Level",        eip::T_REAL, TBL_HOLDING, FMT_FLOAT, 2, false},
            {"Setpoint",     eip::T_REAL, TBL_HOLDING, FMT_FLOAT, 4, true},
            {"Program:Main.Run", eip::T_BOOL, TBL_COIL, FMT_UNSIGNED, 0, true},
        };
        for (const Def& dd : defs) {
            p = EipPoint();
            p.kind = EIP_TAG;
            p.name = dd.name;
            p.type = dd.type;
            p.writable = dd.w;
            p.bind.enabled = true;
            p.bind.table = dd.t;
            p.bind.format = dd.f;
            p.bind.address = dd.a;
            pts.add(p);
        }
        return;
    }
}

}  // namespace mb
