#include "project_io.h"

#include "json.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <sstream>

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

namespace mb {

// Формат и порядок байт из файла. Файл могли править руками или записать
// более новой версией: незнакомое число читаем как умолчание, а не тащим в
// программу значение вне перечисления.
static Format formatOf(const js::Val& v) {
    const long long f = v.asInt(FMT_UNSIGNED);
    return (f >= 0 && f < FMT_COUNT) ? Format(f) : FMT_UNSIGNED;
}
static ByteOrder orderOf(const js::Val& v) {
    const long long o = v.asInt(BO_BIG);
    return (o >= 0 && o < BO_COUNT) ? ByteOrder(o) : BO_BIG;
}

// ---------------------------------------------------------------- файлы ----
// Пути внутри программы хранятся в UTF-8. В Windows узкие функции работы с
// файлами трактуют имя в текущей ANSI-кодировке, поэтому любое имя с русскими
// буквами при открытии «по-узкому» превратилось бы в мусор. Открываем через
// широкие имена.
#ifdef _WIN32
static std::wstring widen(const std::string& s) {
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), int(s.size()), w.data(), n);
    return w;
}
#endif

#ifdef _WIN32
// Работаем напрямую через Win32: CreateFileW принимает имя в UTF-16 как есть.
// Широкие функции библиотеки C (_wfopen) в этом отношении ненадёжны — они
// зависят от локали процесса и на части сборок рантайма не открывают файлы с
// именами вне текущей ANSI-кодировки.
static std::string systemError(DWORD code) {
    char* msg = nullptr;
    const DWORD n = FormatMessageA(
        FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
        nullptr, code, MAKELANGID(LANG_NEUTRAL, SUBLANG_DEFAULT), (LPSTR)&msg, 0, nullptr);
    std::string s;
    if (n && msg) {
        s.assign(msg, n);
        while (!s.empty() && (s.back() == '\r' || s.back() == '\n' || s.back() == ' ')) s.pop_back();
    }
    if (msg) LocalFree(msg);
    return s;
}

static bool readWholeFile(const std::string& path, std::string& out, std::string& err) {
    HANDLE h = CreateFileW(widen(path).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "Не удалось открыть файл: " + path + " — " + systemError(GetLastError());
        return false;
    }
    out.clear();
    char buf[65536];
    DWORD got = 0;
    for (;;) {
        if (!ReadFile(h, buf, DWORD(sizeof(buf)), &got, nullptr)) {
            err = "Ошибка чтения файла: " + path + " — " + systemError(GetLastError());
            CloseHandle(h);
            return false;
        }
        if (got == 0) break;
        out.append(buf, got);
    }
    CloseHandle(h);
    return true;
}

static bool writeWholeFile(const std::string& path, const std::string& data, std::string& err) {
    HANDLE h = CreateFileW(widen(path).c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        err = "Не удалось создать файл: " + path + " — " + systemError(GetLastError());
        return false;
    }
    size_t off = 0;
    while (off < data.size()) {
        const DWORD chunk = DWORD(std::min<size_t>(data.size() - off, 1u << 20));
        DWORD wrote = 0;
        if (!WriteFile(h, data.data() + off, chunk, &wrote, nullptr) || wrote == 0) {
            err = "Ошибка записи файла: " + path + " — " + systemError(GetLastError());
            CloseHandle(h);
            return false;
        }
        off += wrote;
    }
    CloseHandle(h);
    return true;
}

#else   // Linux — только для тестов ядра

static bool readWholeFile(const std::string& path, std::string& out, std::string& err) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { err = "Не удалось открыть файл: " + path; return false; }
    out.clear();
    char buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) out.append(buf, n);
    const bool bad = std::ferror(f) != 0;
    std::fclose(f);
    if (bad) { err = "Ошибка чтения файла: " + path; return false; }
    return true;
}

static bool writeWholeFile(const std::string& path, const std::string& data, std::string& err) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) { err = "Не удалось создать файл: " + path; return false; }
    const size_t n = data.empty() ? 0 : std::fwrite(data.data(), 1, data.size(), f);
    const bool bad = (n != data.size()) || std::ferror(f) != 0;
    std::fclose(f);
    if (bad) { err = "Ошибка записи файла: " + path; return false; }
    return true;
}

#endif

// ------------------------------------------------- упаковка блоков данных ---
static const char* kHex = "0123456789ABCDEF";

static std::string packRegs(const RegTable& t, uint32_t start, uint32_t count) {
    std::string s;
    s.resize(size_t(count) * 4);
    for (uint32_t i = 0; i < count; ++i) {
        const uint16_t v = t.get(uint16_t(start + i));
        s[i * 4 + 0] = kHex[(v >> 12) & 0xF];
        s[i * 4 + 1] = kHex[(v >> 8) & 0xF];
        s[i * 4 + 2] = kHex[(v >> 4) & 0xF];
        s[i * 4 + 3] = kHex[v & 0xF];
    }
    return s;
}

static std::string packBits(const BitTable& t, uint32_t start, uint32_t count) {
    std::string s;
    const uint32_t bytes = (count + 3) / 4;      // по 4 бита на hex-символ
    s.resize(bytes);
    for (uint32_t i = 0; i < bytes; ++i) {
        uint8_t nib = 0;
        for (uint32_t k = 0; k < 4; ++k) {
            const uint32_t idx = i * 4 + k;
            if (idx < count && t.get(uint16_t(start + idx))) nib |= uint8_t(1u << k);
        }
        s[i] = kHex[nib];
    }
    return s;
}

static int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static void unpackRegs(RegTable& t, uint32_t start, uint32_t count, const std::string& s) {
    for (uint32_t i = 0; i < count && (i * 4 + 3) < s.size(); ++i) {
        const int a = hexDigit(s[i * 4]), b = hexDigit(s[i * 4 + 1]);
        const int c = hexDigit(s[i * 4 + 2]), d = hexDigit(s[i * 4 + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0) continue;
        t.set(uint16_t(start + i), uint16_t((a << 12) | (b << 8) | (c << 4) | d));
    }
}

static void unpackBits(BitTable& t, uint32_t start, uint32_t count, const std::string& s) {
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t bi = i / 4;
        if (bi >= s.size()) break;
        const int nib = hexDigit(s[bi]);
        if (nib < 0) continue;
        t.set(uint16_t(start + i), ((nib >> (i % 4)) & 1) != 0);
    }
}

// Найти непрерывные диапазоны объявленных адресов.
template <class T>
static void collectRanges(const T& tbl, std::vector<std::pair<uint32_t, uint32_t>>& out) {
    uint32_t runStart = 0, runLen = 0;
    for (uint32_t a = 0; a < 65536; ++a) {
        if (tbl.defined(uint16_t(a))) {
            if (!runLen) runStart = a;
            ++runLen;
        } else if (runLen) {
            out.push_back({runStart, runLen});
            runLen = 0;
        }
    }
    if (runLen) out.push_back({runStart, runLen});
}

// ===========================================================================
//                          Сохранение проекта
// ===========================================================================
static js::Val bindJson(const IecBinding& bd) {
    js::Val b = js::Val::obj();
    b.set("table", int(bd.table));
    b.set("address", int(bd.address));
    b.set("format", int(bd.format));
    b.set("order", int(bd.order));
    b.set("scale", bd.scale);
    b.set("offset", bd.offset);
    return b;
}

static void bindFromJson(const js::Val& b, IecBinding& bd) {
    if (!b.isObj()) return;
    bd.enabled = true;
    bd.table   = Table(b["table"].asInt(TBL_HOLDING));
    bd.address = uint16_t(b["address"].asInt(0));
    bd.format  = formatOf(b["format"]);
    bd.order   = orderOf(b["order"]);
    bd.scale   = b["scale"].asNum(1.0);
    bd.offset  = b["offset"].asNum(0.0);
    if (bd.scale == 0.0) bd.scale = 1.0;
}

static js::Val serialLink(const LinkConfig& l) {
    js::Val v = js::Val::obj();
    v.set("id", l.id);
    v.set("name", l.name);
    v.set("kind", int(l.kind));
    v.set("mode", int(l.mode));
    v.set("role", int(l.role));
    v.set("enabled", l.enabled);
    v.set("autoStart", l.autoStart);
    // Протокол пишется словом, а не числом: файл читают глазами, и «iec104»
    // понятнее, чем «1». Старые файлы без этого поля читаются как Modbus.
    v.set("protocol", l.protocol == PROTO_IEC104 ? "iec104"
                      : l.protocol == PROTO_IEC101 ? "iec101"
                      : l.protocol == PROTO_MBUS   ? "mbus"
                      : l.protocol == PROTO_BACNET ? "bacnet"
                      : l.protocol == PROTO_EIP    ? "enip" : "modbus");

    if (l.protocol == PROTO_BACNET) {
        js::Val bo = js::Val::obj();
        bo.set("broadcast", l.bacnet.broadcast);
        bo.set("broadcastPort", int(l.bacnet.broadcastPort));
        bo.set("pollMs", int(l.bacnet.pollMs));
        bo.set("useCov", l.bacnet.useCov);
        bo.set("covLifetimeS", int(l.bacnet.covLifetimeS));
        bo.set("covProcessId", double(l.bacnet.covProcessId));
        v.set("bacnet", bo);
    }

    if (l.protocol == PROTO_EIP) {
        js::Val eo = js::Val::obj();
        eo.set("pollMs", int(l.eip.pollMs));
        eo.set("packRequests", l.eip.packRequests);
        eo.set("maxPacked", int(l.eip.maxPacked));
        eo.set("useRoute", l.eip.useRoute);
        eo.set("udpIdentity", l.eip.udpIdentity);
        eo.set("inactivityS", int(l.eip.inactivityS));
        eo.set("broadcast", l.eip.broadcast);
        v.set("enip", eo);
    }

    if (l.protocol == PROTO_MBUS) {
        js::Val mo = js::Val::obj();
        mo.set("pollMs", int(l.mbus.pollMs));
        mo.set("initOnStart", l.mbus.initOnStart);
        v.set("mbus", mo);
    }

    if (l.protocol == PROTO_IEC104 || l.protocol == PROTO_IEC101) {
        js::Val ie = js::Val::obj();
        ie.set("commonAddress", int(l.iec.commonAddress));
        ie.set("originator", int(l.iec.originator));
        ie.set("k", int(l.iec.t104.k));
        ie.set("w", int(l.iec.t104.w));
        ie.set("t0", int(l.iec.t104.t0));
        ie.set("t1", int(l.iec.t104.t1));
        ie.set("t2", int(l.iec.t104.t2));
        ie.set("t3", int(l.iec.t104.t3));
        ie.set("interrogationMs", int(l.iec.interrogationMs));
        ie.set("timeSync", l.iec.timeSync);
        ie.set("timeSyncMs", int(l.iec.timeSyncMs));
        // Поля 101: канальный адрес и размеры полей ASDU. У 104 они не
        // используются, но пишутся всегда — так настройки не теряются при
        // переключении протокола туда и обратно.
        ie.set("linkAddress", int(l.iec.linkAddress));
        ie.set("linkAddrSize", int(l.iec.linkAddrSize));
        ie.set("cotSize", int(l.iec.cotSize));
        ie.set("caSize", int(l.iec.caSize));
        ie.set("ioaSize", int(l.iec.ioaSize));
        ie.set("class2PollMs", int(l.iec.class2PollMs));
        v.set("iec", ie);
    }

    // Modbus Plus: адаптер, маршрут и тип пути. Маршрут пишется строкой
    // «8.3.0.0.0» — так его и видит пользователь, и файл читаем глазами.
    js::Val mp = js::Val::obj();
    mp.set("adapter", l.mbplus.adapter);
    mp.set("route", mbPlusRouteText(l.mbplus.route));
    mp.set("slavePath", int(l.mbplus.slavePath));
    mp.set("virtualNode", int(l.mbplus.virtualNode));
    mp.set("netHost", l.mbplus.netHost);
    mp.set("netPort", int(l.mbplus.netPort));
    mp.set("programPath", l.mbplus.programPath);
    mp.set("unitId", int(l.mbplus.unitId));
    v.set("mbplus", mp);

    js::Val s = js::Val::obj();
    s.set("port", l.serial.port);
    s.set("baud", int(l.serial.baud));
    s.set("dataBits", int(l.serial.dataBits));
    s.set("parity", int(l.serial.parity));
    s.set("stopBits", int(l.serial.stopBits));
    s.set("flow", int(l.serial.flow));
    s.set("rtsToggle", l.serial.rtsToggle);
    s.set("t35Us", int(l.serial.t35Us));
    v.set("serial", s);

    js::Val n = js::Val::obj();
    n.set("host", l.net.host);
    n.set("port", int(l.net.port));
    n.set("maxClients", l.net.maxClients);
    n.set("noDelay", l.net.noDelay);
    n.set("keepAlive", l.net.keepAlive);
    v.set("net", n);

    v.set("responseTimeoutMs", int(l.responseTimeoutMs));
    v.set("interFrameDelayMs", int(l.interFrameDelayMs));
    v.set("reconnectMs", int(l.reconnectMs));
    v.set("retries", l.retries);
    if (l.maxRegsPerRequest) v.set("maxRegsPerRequest", int(l.maxRegsPerRequest));
    return v;
}

static js::Val serialDevice(SlaveDevice& d) {
    std::lock_guard g(d.mtx);
    js::Val v = js::Val::obj();
    v.set("id", d.id);
    v.set("name", d.name);
    v.set("unitId", int(d.unitId));
    v.set("linkId", d.linkId);
    v.set("enabled", d.enabled);
    // Протокол устройства и его адресация. Сейчас адресация Modbus — это
    // unitId выше; у 104 и BACnet она будет своя, и лежать ей рядом с
    // именем протокола, а не вперемешку с общими полями.
    v.set("protocol", "modbus");
    v.set("strictAddress", d.strictAddress);
    v.set("allowBroadcast", d.allowBroadcast);
    v.set("exceptionStatus", int(d.exceptionStatus));
    v.set("serverIdString", d.serverIdString);
    v.set("runIndicator", d.runIndicator);
    v.set("fifoPointer", int(d.fifoPointer));

    js::Val ident = js::Val::obj();
    for (const auto& kv : d.deviceIdent) {
        char key[8];
        std::snprintf(key, sizeof(key), "%u", unsigned(kv.first));
        ident.set(key, kv.second);
    }
    v.set("ident", ident);

    // Листы: какие таблицы у устройства заведены. Пустой лист в файле виден
    // только этим списком — объявленных адресов в нём нет.
    js::Val sheets = js::Val::arr();
    for (int ti = 0; ti < TBL_COUNT; ++ti)
        if (d.sheetExists(Table(ti))) sheets.push(ti);
    v.set("sheets", sheets);

    // Свойства значений: тип, порядок байт, пояснение. Пишутся только те
    // адреса, у которых они отличаются от «одно слово без знака».
    js::Val cells = js::Val::arr();
    for (int ti = 0; ti < TBL_COUNT; ++ti) {
        for (const auto& kv : d.cells.table(Table(ti))) {
            js::Val c = js::Val::obj();
            c.set("table", ti);
            c.set("addr", int(kv.first));
            if (kv.second.format != FMT_UNSIGNED) c.set("format", int(kv.second.format));
            if (kv.second.order != BO_BIG)        c.set("order", int(kv.second.order));
            if (!kv.second.comment.empty())       c.set("comment", kv.second.comment);
            cells.push(c);
        }
    }
    v.set("cells", cells);

    js::Val blocks = js::Val::arr();
    for (int ti = 0; ti < TBL_COUNT; ++ti) {
        const Table t = Table(ti);
        std::vector<std::pair<uint32_t, uint32_t>> ranges;
        if (SlaveDevice::isBitTable(t)) collectRanges(d.bits(t), ranges);
        else                            collectRanges(d.regs(t), ranges);
        for (const auto& r : ranges) {
            js::Val b = js::Val::obj();
            b.set("table", ti);
            b.set("start", int(r.first));
            b.set("count", int(r.second));
            b.set("data", SlaveDevice::isBitTable(t)
                              ? packBits(d.bits(t), r.first, r.second)
                              : packRegs(d.regs(t), r.first, r.second));
            blocks.push(b);
        }
    }
    v.set("blocks", blocks);

    js::Val sims = js::Val::arr();
    for (const SimEntry& s : d.sims) {
        js::Val e = js::Val::obj();
        e.set("enabled", s.enabled);
        e.set("table", int(s.table));
        e.set("address", int(s.address));
        e.set("count", int(s.count));
        e.set("kind", int(s.kind));
        e.set("format", int(s.format));
        e.set("order", int(s.order));
        e.set("min", s.minValue);
        e.set("max", s.maxValue);
        e.set("step", s.step);
        e.set("periodMs", int(s.periodMs));
        e.set("cycleMs", int(s.cycleMs));
        e.set("srcTable", int(s.srcTable));
        e.set("srcAddress", int(s.srcAddress));
        sims.push(e);
    }
    v.set("sims", sims);

    // Точки МЭК 60870-5. Пишутся, только если они есть: у модбасовского
    // устройства в файле не должно появляться ни одного лишнего поля.
    if (!d.iecPoints.empty()) {
        js::Val pts = js::Val::arr();
        for (const IecPoint& p : d.iecPoints.all()) {
            js::Val e = js::Val::obj();
            e.set("ioa", double(p.ioa));
            e.set("type", int(p.type));
            if (!p.name.empty()) e.set("name", p.name);
            if (p.group) e.set("group", int(p.group));
            e.set("spontaneous", p.spontaneous);
            e.set("acceptCommands", p.acceptCommands);
            if (p.bind.enabled) {
                js::Val b = js::Val::obj();
                b.set("table", int(p.bind.table));
                b.set("address", int(p.bind.address));
                b.set("format", int(p.bind.format));
                b.set("order", int(p.bind.order));
                b.set("scale", p.bind.scale);
                b.set("offset", p.bind.offset);
                e.set("bind", b);
            } else {
                // Значение своё — его и сохраняем: иначе после открытия проекта
                // точка была бы пустой, а она может быть единственным, что этот
                // прибор отдаёт.
                e.set("kind", int(p.value.kind));
                e.set("i", double(p.value.i));
                e.set("f", double(p.value.f));
                if (p.value.transient) e.set("transient", true);
                e.set("quality", int(p.quality));
            }
            pts.push(e);
        }
        v.set("iecPoints", pts);
        v.set("iecCommonAddress", int(d.iecCommonAddress));
    }

    // M-Bus: вторичный адрес и записи. Пишется только то, что задано, —
    // модбасовский проект от этого не меняется ни на строчку.
    if (!d.mbusRecords.empty() || d.mbus.id || d.mbus.secondary) {
        js::Val mo = js::Val::obj();
        mo.set("id", double(d.mbus.id));
        mo.set("man", d.mbus.man);
        mo.set("version", int(d.mbus.version));
        mo.set("medium", int(d.mbus.medium));
        mo.set("status", int(d.mbus.status));
        mo.set("secondary", d.mbus.secondary);
        v.set("mbus", mo);

        js::Val recs = js::Val::arr();
        for (const MbusRecord& r : d.mbusRecords.all()) {
            js::Val e = js::Val::obj();
            if (!r.name.empty()) e.set("name", r.name);
            e.set("dc", int(r.dataCode));
            if (r.function) e.set("fn", int(r.function));
            if (r.storage)  e.set("storage", double(r.storage));
            if (r.tariff)   e.set("tariff", int(r.tariff));
            if (r.subunit)  e.set("subunit", int(r.subunit));
            e.set("vif", int(r.vif));
            if (!r.vife.empty()) {
                std::string hx;
                for (uint8_t b : r.vife) { hx += kHex[b >> 4]; hx += kHex[b & 0x0F]; }
                e.set("vife", hx);
            }
            if (r.acceptWrite) e.set("acceptWrite", true);
            if (r.bind.enabled) {
                js::Val b = js::Val::obj();
                b.set("table", int(r.bind.table));
                b.set("address", int(r.bind.address));
                b.set("format", int(r.bind.format));
                b.set("order", int(r.bind.order));
                b.set("scale", r.bind.scale);
                b.set("offset", r.bind.offset);
                e.set("bind", b);
            } else {
                e.set("value", r.value);
                if (!r.text.empty()) e.set("text", r.text);
            }
            recs.push(e);
        }
        v.set("mbusRecords", recs);
    }

    // BACnet: объект Device и точки. Как и у M-Bus — только если задано.
    if (!d.bacObjects.empty() || d.bacnet.instance != 1 || !d.bacnet.ip.empty()) {
        js::Val bo = js::Val::obj();
        bo.set("instance", double(d.bacnet.instance));
        bo.set("vendorName", d.bacnet.vendorName);
        bo.set("vendorId", int(d.bacnet.vendorId));
        bo.set("modelName", d.bacnet.modelName);
        if (!d.bacnet.description.empty()) bo.set("description", d.bacnet.description);
        if (!d.bacnet.ip.empty()) {
            bo.set("ip", d.bacnet.ip);
            bo.set("port", int(d.bacnet.port));
            if (d.bacnet.net) bo.set("net", int(d.bacnet.net));
            if (!d.bacnet.mac.empty()) {
                std::string hx;
                for (uint8_t b : d.bacnet.mac) { hx += kHex[b >> 4]; hx += kHex[b & 0x0F]; }
                bo.set("mac", hx);
            }
            bo.set("maxApdu", double(d.bacnet.maxApdu));
        }
        if (d.bacnet.readObjects) bo.set("readObjects", true);
        v.set("bacnet", bo);

        js::Val objs = js::Val::arr();
        for (const BacObject& o : d.bacObjects.all()) {
            js::Val e = js::Val::obj();
            e.set("type", int(o.type));
            e.set("instance", double(o.instance));
            e.set("name", o.name);
            if (!o.description.empty()) e.set("description", o.description);
            if (bacIsAnalog(o.type)) {
                e.set("units", int(o.units));
                e.set("covIncrement", double(o.covIncrement));
            }
            if (o.commandable) e.set("commandable", true);
            if (!o.acceptWrite) e.set("acceptWrite", false);
            if (o.outOfService) e.set("outOfService", true);
            if (bacIsBinary(o.type)) {
                e.set("activeText", o.activeText);
                e.set("inactiveText", o.inactiveText);
            }
            if (bacIsMultistate(o.type)) {
                e.set("states", double(o.states));
                if (!o.stateText.empty()) {
                    js::Val st = js::Val::arr();
                    for (const std::string& t : o.stateText) st.push(t);
                    e.set("stateText", st);
                }
            }
            e.set("relinquishDefault", o.relinquishDefault);
            if (o.bind.enabled) e.set("bind", bindJson(o.bind));
            else                e.set("value", o.value);
            objs.push(e);
        }
        v.set("bacObjects", objs);
    }

    // EtherNet/IP: паспорт прибора, сборки и точки. Как и у остальных — только
    // если задано: обычное модбасовское устройство в файле не меняется.
    if (!d.eipPoints.empty() || !d.eipAssemblies.empty() || !d.eipnet.host.empty()) {
        const EipDeviceInfo& ei = d.eipnet;
        js::Val eo = js::Val::obj();
        eo.set("vendor", int(ei.id.vendor));
        eo.set("deviceType", int(ei.id.deviceType));
        eo.set("productCode", int(ei.id.productCode));
        eo.set("major", int(ei.id.major));
        eo.set("minor", int(ei.id.minor));
        eo.set("status", int(ei.id.status));
        eo.set("serial", double(ei.id.serial));
        eo.set("product", ei.id.product);
        eo.set("state", int(ei.id.state));
        if (!ei.host.empty()) {
            eo.set("host", ei.host);
            eo.set("port", int(ei.port));
        }
        if (ei.useRoute) eo.set("useRoute", true);
        eo.set("slot", int(ei.slot));
        if (ei.readTags) eo.set("readTags", true);
        v.set("enip", eo);

        if (!d.eipAssemblies.empty()) {
            js::Val asms = js::Val::arr();
            for (const EipAssembly& a : d.eipAssemblies) {
                js::Val e = js::Val::obj();
                e.set("instance", int(a.instance));
                e.set("size", int(a.size));
                if (a.writable) e.set("writable", true);
                if (!a.name.empty()) e.set("name", a.name);
                asms.push(e);
            }
            v.set("enipAssemblies", asms);
        }

        js::Val pts = js::Val::arr();
        for (const EipPoint& pt : d.eipPoints.all()) {
            js::Val e = js::Val::obj();
            e.set("kind", pt.kind == EIP_ASSEMBLY ? "assembly"
                          : pt.kind == EIP_TAG ? "tag" : "attr");
            e.set("name", pt.name);
            if (pt.kind == EIP_ATTR) {
                e.set("class", int(pt.cls));
                e.set("instance", double(pt.instance));
                e.set("attr", int(pt.attr));
            } else if (pt.kind == EIP_ASSEMBLY) {
                e.set("asmInstance", int(pt.asmInstance));
                e.set("offset", int(pt.asmOffset));
            }
            e.set("type", int(pt.type));
            if (pt.bit >= 0) e.set("bit", pt.bit);
            if (pt.writable) e.set("writable", true);
            if (pt.bind.enabled) e.set("bind", bindJson(pt.bind));
            else                 e.set("value", pt.value);
            pts.push(e);
        }
        v.set("enipPoints", pts);
    }

    js::Val f = js::Val::obj();
    f.set("enabled", d.fault.enabled);
    f.set("responseDelayMs", int(d.fault.responseDelayMs));
    f.set("jitterMs", int(d.fault.jitterMs));
    f.set("dropPercent", int(d.fault.dropPercent));
    f.set("corruptPercent", int(d.fault.corruptPercent));
    f.set("forcedException", int(d.fault.forcedException));
    f.set("forcedFcMask", double(d.fault.forcedFcMask));
    f.set("listenOnly", d.fault.listenOnly);
    v.set("fault", f);

    js::Val files = js::Val::arr();
    for (const auto& kv : d.fileRecords) {
        js::Val fr = js::Val::obj();
        fr.set("file", int(kv.first));
        std::string data;
        data.resize(kv.second.size() * 4);
        for (size_t i = 0; i < kv.second.size(); ++i) {
            const uint16_t x = kv.second[i];
            data[i * 4 + 0] = kHex[(x >> 12) & 0xF];
            data[i * 4 + 1] = kHex[(x >> 8) & 0xF];
            data[i * 4 + 2] = kHex[(x >> 4) & 0xF];
            data[i * 4 + 3] = kHex[x & 0xF];
        }
        fr.set("data", data);
        files.push(fr);
    }
    v.set("fileRecords", files);
    return v;
}

static js::Val serialPoll(const PollDef& p) {
    js::Val v = js::Val::obj();
    v.set("id", p.id);
    v.set("name", p.name);
    v.set("linkId", p.linkId);
    v.set("unitId", int(p.unitId));
    v.set("fc", int(p.fc));
    v.set("address", int(p.address));
    v.set("quantity", int(p.quantity));
    v.set("periodMs", int(p.periodMs));
    v.set("enabled", p.enabled);
    v.set("mode", int(p.mode));
    v.set("traceChanges", p.traceChanges);
    v.set("sub1", int(p.sub1));
    v.set("sub2", int(p.sub2));
    v.set("format", int(p.format));
    v.set("order", int(p.order));
    // Пояснения к точкам — только непустые, по адресу.
    if (!p.comments.empty()) {
        js::Val cs = js::Val::arr();
        for (const auto& kv : p.comments) {
            if (kv.second.empty()) continue;
            js::Val c = js::Val::obj();
            c.set("addr", int(kv.first));
            c.set("comment", kv.second);
            cs.push(c);
        }
        v.set("comments", cs);
    }
    // Собственный вид значений — только там, где он задан.
    if (!p.cells.empty()) {
        js::Val cl = js::Val::arr();
        for (const auto& kv : p.cells) {
            js::Val c = js::Val::obj();
            c.set("addr", int(kv.first));
            c.set("format", int(kv.second.format));
            c.set("order", int(kv.second.order));
            cl.push(c);
        }
        v.set("cells", cl);
    }
    return v;
}

// Определение записи. Значения храним строкой hex — как и содержимое таблиц:
// компактно и читаемо глазами.
static js::Val serialWrite(const WriteDef& w) {
    js::Val v = js::Val::obj();
    v.set("id", w.id);
    v.set("name", w.name);
    v.set("linkId", w.linkId);
    v.set("unitId", int(w.unitId));
    v.set("fc", int(w.fc));
    v.set("address", int(w.address));
    v.set("quantity", int(w.quantity));
    v.set("enabled", w.enabled);
    v.set("periodic", w.periodic);
    v.set("periodMs", int(w.periodMs));
    v.set("andMask", int(w.andMask));
    v.set("orMask", int(w.orMask));
    v.set("readAddress", int(w.readAddress));
    v.set("readQuantity", int(w.readQuantity));
    v.set("format", int(w.format));
    v.set("order", int(w.order));
    if (w.isBitFc()) {
        std::string b;
        b.reserve(w.bits.size());
        for (uint8_t x : w.bits) b += x ? '1' : '0';
        v.set("bits", b);
    } else {
        static const char* kHex = "0123456789ABCDEF";
        std::string h;
        h.reserve(w.regs.size() * 4);
        for (uint16_t x : w.regs) {
            h += kHex[(x >> 12) & 0xF]; h += kHex[(x >> 8) & 0xF];
            h += kHex[(x >> 4) & 0xF];  h += kHex[x & 0xF];
        }
        v.set("values", h);
    }
    // Пояснения и собственный вид значений — как у определения опроса, но по
    // номеру регистра от начала записи ("index"), а не по адресу.
    if (!w.comments.empty()) {
        js::Val cs = js::Val::arr();
        for (const auto& kv : w.comments) {
            if (kv.second.empty()) continue;
            js::Val c = js::Val::obj();
            c.set("index", int(kv.first));
            c.set("comment", kv.second);
            cs.push(c);
        }
        v.set("comments", cs);
    }
    if (!w.cells.empty()) {
        js::Val cl = js::Val::arr();
        for (const auto& kv : w.cells) {
            js::Val c = js::Val::obj();
            c.set("index", int(kv.first));
            c.set("format", int(kv.second.format));
            c.set("order", int(kv.second.order));
            cl.push(c);
        }
        v.set("cells", cl);
    }
    return v;
}

bool saveProjectFile(const Project& p, const std::string& path, std::string& err) {
    Project& proj = const_cast<Project&>(p);
    js::Val root = js::Val::obj();
    root.set("format", "MBVSim project");
    root.set("version", kSchemaVersion);
    root.set("title", p.title);

    std::lock_guard g(proj.cfgMtx);

    // Во второй версии схемы список каналов называется channels: канал — это
    // среда связи, а «link» читалось как «связь вообще». Старое имя читается
    // по-прежнему, см. загрузку.
    js::Val channels = js::Val::arr();
    for (const auto& l : proj.links) channels.push(serialLink(l));
    root.set("channels", channels);

    js::Val devs = js::Val::arr();
    for (auto& d : proj.devices) devs.push(serialDevice(*d));
    root.set("devices", devs);

    js::Val polls = js::Val::arr();
    for (const auto& q : proj.polls) polls.push(serialPoll(q));
    root.set("polls", polls);

    js::Val writes = js::Val::arr();
    for (const auto& q : proj.writes) writes.push(serialWrite(q));
    root.set("writes", writes);

    return writeWholeFile(path, root.dump(2), err);
}

// ===========================================================================
//                           Загрузка проекта
// ===========================================================================
bool loadProjectFile(Project& p, const std::string& path, std::string& err) {
    std::string text;
    if (!readWholeFile(path, text, err)) return false;

    js::Val root;
    std::string jerr;
    if (!js::Val::parse(text, root, jerr)) {
        err = "Файл повреждён или это не проект MBVSim: " + jerr;
        return false;
    }
    if (!root.isObj() || root["format"].asStr() != "MBVSim project") {
        err = "Это не файл проекта MBVSim.";
        return false;
    }

    // Версия схемы. Файл от более новой программы читать нельзя: молча
    // потерять половину настроек хуже, чем честно отказаться.
    const int ver = int(root["version"].asInt(1));
    if (ver > kSchemaVersion) {
        char b[192];
        std::snprintf(b, sizeof(b),
                      "Файл сделан более новой версией программы (схема %d, эта программа знает %d). "
                      "Обновите MBVSim.", ver, kSchemaVersion);
        err = b;
        return false;
    }

    std::lock_guard g(p.cfgMtx);
    p.links.clear();
    p.devices.clear();
    p.polls.clear();
    p.pollStates.clear();
    p.writes.clear();
    p.writeStates.clear();
    p.traffic.clear();
    p.title = root["title"].asStr("Проект");

    // Схема 1 называла каналы links, схема 2 — channels. Читаем оба имени:
    // старые файлы обязаны открываться.
    const js::Val& channels = root["channels"].isArr() ? root["channels"] : root["links"];
    for (size_t i = 0; i < channels.size(); ++i) {
        const js::Val& v = channels[i];
        LinkConfig l;
        l.id = int(v["id"].asInt(int(i) + 1));
        l.name = v["name"].asStr("Канал");
        l.kind = LinkKind(v["kind"].asInt(LINK_SERIAL));
        l.mode = Mode(v["mode"].asInt(MODE_RTU));
        l.role = Role(v["role"].asInt(ROLE_SLAVE));
        l.enabled = v["enabled"].asBool(true);
        l.autoStart = v["autoStart"].asBool(false);

        const js::Val& s = v["serial"];
        l.serial.port = s["port"].asStr("COM1");
        l.serial.baud = uint32_t(s["baud"].asInt(9600));
        l.serial.dataBits = uint8_t(s["dataBits"].asInt(8));
        l.serial.parity = Parity(s["parity"].asInt(PAR_EVEN));
        l.serial.stopBits = StopBits(s["stopBits"].asInt(STOP_1));
        l.serial.flow = FlowCtl(s["flow"].asInt(FLOW_NONE));
        l.serial.rtsToggle = s["rtsToggle"].asBool(false);
        l.serial.t35Us = uint32_t(s["t35Us"].asInt(0));

        // Протокол канала. Файлы схем 1 и 2 этого поля либо не имеют, либо
        // имеют со значением «modbus» — и то и другое читается как Modbus.
        {
            const std::string pn = v["protocol"].asStr("modbus");
            l.protocol = (pn == "iec104") ? PROTO_IEC104
                       : (pn == "iec101") ? PROTO_IEC101
                       : (pn == "mbus")   ? PROTO_MBUS
                       : (pn == "bacnet") ? PROTO_BACNET
                       : (pn == "enip") ? PROTO_EIP : PROTO_MODBUS;
        }
        {
            const js::Val& bo = v["bacnet"];
            l.bacnet.broadcast    = bo["broadcast"].asStr("255.255.255.255");
            l.bacnet.broadcastPort = uint16_t(bo["broadcastPort"].asInt(47808));
            l.bacnet.pollMs       = uint32_t(bo["pollMs"].asInt(5000));
            l.bacnet.useCov       = bo["useCov"].asBool(false);
            l.bacnet.covLifetimeS = uint32_t(bo["covLifetimeS"].asInt(300));
            l.bacnet.covProcessId = uint32_t(bo["covProcessId"].asNum(1));
            if (l.bacnet.pollMs < 100) l.bacnet.pollMs = 100;
            if (l.bacnet.covLifetimeS < 10) l.bacnet.covLifetimeS = 10;
        }
        {
            const js::Val& eo = v["enip"];
            l.eip.pollMs       = uint32_t(eo["pollMs"].asInt(1000));
            l.eip.packRequests = eo["packRequests"].asBool(true);
            l.eip.maxPacked    = uint32_t(eo["maxPacked"].asInt(8));
            l.eip.useRoute     = eo["useRoute"].asBool(false);
            l.eip.udpIdentity  = eo["udpIdentity"].asBool(true);
            l.eip.inactivityS  = uint16_t(eo["inactivityS"].asInt(120));
            l.eip.broadcast    = eo["broadcast"].asStr("255.255.255.255");
            if (l.eip.pollMs < 50) l.eip.pollMs = 50;
            if (l.eip.maxPacked < 1) l.eip.maxPacked = 1;
            if (l.eip.maxPacked > 32) l.eip.maxPacked = 32;
        }
        {
            const js::Val& mo = v["mbus"];
            l.mbus.pollMs      = uint32_t(mo["pollMs"].asInt(10000));
            l.mbus.initOnStart = mo["initOnStart"].asBool(true);
            if (l.mbus.pollMs < 100) l.mbus.pollMs = 100;
        }
        {
            const js::Val& ie = v["iec"];
            l.iec.commonAddress = uint16_t(ie["commonAddress"].asInt(1));
            l.iec.originator    = uint8_t(ie["originator"].asInt(0));
            l.iec.t104.k  = uint16_t(ie["k"].asInt(12));
            l.iec.t104.w  = uint16_t(ie["w"].asInt(8));
            l.iec.t104.t0 = uint16_t(ie["t0"].asInt(30));
            l.iec.t104.t1 = uint16_t(ie["t1"].asInt(15));
            l.iec.t104.t2 = uint16_t(ie["t2"].asInt(10));
            l.iec.t104.t3 = uint16_t(ie["t3"].asInt(20));
            l.iec.interrogationMs = uint32_t(ie["interrogationMs"].asInt(60000));
            l.iec.timeSync   = ie["timeSync"].asBool(false);
            l.iec.timeSyncMs = uint32_t(ie["timeSyncMs"].asInt(3600000));
            l.iec.linkAddress  = uint16_t(ie["linkAddress"].asInt(1));
            const long long las = ie["linkAddrSize"].asInt(1);
            l.iec.linkAddrSize = uint8_t((las >= 0 && las <= 2) ? las : 1);
            l.iec.cotSize = uint8_t(ie["cotSize"].asInt(2));
            l.iec.caSize  = uint8_t(ie["caSize"].asInt(2));
            l.iec.ioaSize = uint8_t(ie["ioaSize"].asInt(3));
            l.iec.class2PollMs = uint32_t(ie["class2PollMs"].asInt(1000));
            // Несогласованные размеры в файле — не повод падать: берём те, что
            // закреплены за 104, и говорим об этом при запуске канала.
            {
                iec::Params pr{l.iec.cotSize, l.iec.caSize, l.iec.ioaSize};
                if (!pr.valid()) { l.iec.cotSize = 2; l.iec.caSize = 2; l.iec.ioaSize = 3; }
            }
            // Несогласованные параметры в файле — не повод падать: берём
            // значения по умолчанию и говорим об этом при запуске канала.
            if (!l.iec.t104.check().empty()) l.iec.t104 = iec::T104Params{};
        }

        const js::Val& mp = v["mbplus"];
        l.mbplus.adapter = int(mp["adapter"].asInt(0));
        // В 1.7.x виртуальных сетей было две, и у общей был свой номер −2.
        // Сеть осталась одна: любое отрицательное значение — она.
        if (l.mbplus.adapter < 0) l.mbplus.adapter = kMbPlusVirtualAdapter;
        l.mbplus.programPath = mp["programPath"].asBool(false);
        l.mbplus.unitId = uint8_t(mp["unitId"].asInt(1));
        {
            // Поле появилось в 1.5.2. В файлах постарше его нет — берём первый
            // путь: это то же, что делал прежний код, только теперь явно.
            const int sp = int(mp["slavePath"].asInt(1));
            l.mbplus.slavePath = uint8_t(mbPlusSlavePathValid(sp) ? sp : 1);
            // Поле появилось в 1.6.0 вместе с виртуальной сетью; в файлах
            // постарше его нет — первый узел не хуже любого другого.
            const int vn = int(mp["virtualNode"].asInt(1));
            l.mbplus.virtualNode = uint8_t((vn >= 1 && vn <= 64) ? vn : 1);
            // Адрес виртуальной сети. В 1.7.x поля звались segmentHost и
            // segmentPort — читаем и их, чтобы файлы тех версий открывались
            // без правки руками.
            l.mbplus.netHost = mp["netHost"].asStr(mp["segmentHost"].asStr("127.0.0.1"));
            const long long np = mp["netPort"].asInt(mp["segmentPort"].asInt(5010));
            l.mbplus.netPort = uint16_t((np >= 1 && np <= 65535) ? np : 5010);
        }
        {
            // Испорченный или отсутствующий маршрут не должен ронять загрузку:
            // канал просто останется с маршрутом по умолчанию.
            std::string rerr;
            uint8_t r[5] = {1, 0, 0, 0, 0};
            const std::string rt = mp["route"].asStr("1.0.0.0.0");
            if (mbPlusRouteParse(rt, r, rerr)) std::memcpy(l.mbplus.route, r, sizeof(r));
        }

        const js::Val& n = v["net"];
        l.net.host = n["host"].asStr("0.0.0.0");
        l.net.port = uint16_t(n["port"].asInt(502));
        l.net.maxClients = int(n["maxClients"].asInt(32));
        l.net.noDelay = n["noDelay"].asBool(true);
        l.net.keepAlive = n["keepAlive"].asBool(true);

        l.responseTimeoutMs = uint32_t(v["responseTimeoutMs"].asInt(1000));
        l.interFrameDelayMs = uint32_t(v["interFrameDelayMs"].asInt(0));
        l.reconnectMs = uint32_t(v["reconnectMs"].asInt(3000));
        l.retries = int(v["retries"].asInt(0));
        {
            const long long m = v["maxRegsPerRequest"].asInt(0);
            l.maxRegsPerRequest = uint16_t(m < 0 ? 0 : (m > 125 ? 125 : m));
        }
        p.links.push_back(l);
    }

    const js::Val& devs = root["devices"];
    for (size_t i = 0; i < devs.size(); ++i) {
        const js::Val& v = devs[i];
        auto d = std::make_unique<SlaveDevice>();
        d->id = int(v["id"].asInt(int(i) + 1));
        d->name = v["name"].asStr("Устройство");
        d->unitId = uint8_t(v["unitId"].asInt(1));
        d->linkId = int(v["linkId"].asInt(-1));
        d->enabled = v["enabled"].asBool(true);
        d->strictAddress = v["strictAddress"].asBool(false);
        d->allowBroadcast = v["allowBroadcast"].asBool(true);
        d->exceptionStatus = uint8_t(v["exceptionStatus"].asInt(0));
        d->serverIdString = v["serverIdString"].asStr("MBVSim");
        d->runIndicator = v["runIndicator"].asBool(true);
        d->fifoPointer = uint16_t(v["fifoPointer"].asInt(0));

        const js::Val& ident = v["ident"];
        if (ident.isObj()) {
            d->deviceIdent.clear();
            for (const auto& kv : ident.fields())
                d->deviceIdent[uint8_t(std::strtoul(kv.first.c_str(), nullptr, 10))] =
                    kv.second.asStr();
        }

        const js::Val& blocks = v["blocks"];
        for (size_t b = 0; b < blocks.size(); ++b) {
            const js::Val& bv = blocks[b];
            const Table t = Table(bv["table"].asInt(TBL_HOLDING));
            const uint32_t start = uint32_t(bv["start"].asInt(0));
            const uint32_t count = uint32_t(bv["count"].asInt(0));
            if (count == 0 || start + count > 65536) continue;
            const std::string data = bv["data"].asStr();
            if (SlaveDevice::isBitTable(t)) {
                d->bits(t).define(start, count, true);
                unpackBits(d->bits(t), start, count, data);
            } else {
                d->regs(t).define(start, count, true);
                unpackRegs(d->regs(t), start, count, data);
            }
        }

        // Листы и свойства значений появились в схеме 6 (версия 2.5.0). В файлах
        // прежних схем списка листов нет, и лист там — это таблица, в которой
        // есть объявленные адреса.
        for (int ti = 0; ti < TBL_COUNT; ++ti)
            if (d->definedCount(Table(ti))) d->sheetCreate(Table(ti));
        const js::Val& sheets = v["sheets"];
        for (size_t si = 0; si < sheets.size(); ++si) {
            const int ti = sheets[si].asInt(-1);
            if (ti >= 0 && ti < TBL_COUNT) d->sheetCreate(Table(ti));
        }
        const js::Val& cells = v["cells"];
        for (size_t ci = 0; ci < cells.size(); ++ci) {
            const js::Val& cv = cells[ci];
            const int ti = cv["table"].asInt(-1);
            const int addr = cv["addr"].asInt(-1);
            if (ti < 0 || ti >= TBL_COUNT || addr < 0 || addr > 65535) continue;
            CellMeta c;
            const int f = cv["format"].asInt(FMT_UNSIGNED);
            const int o = cv["order"].asInt(BO_BIG);
            c.format  = (f >= 0 && f < FMT_COUNT) ? Format(f) : FMT_UNSIGNED;
            c.order   = (o >= 0 && o < BO_COUNT) ? ByteOrder(o) : BO_BIG;
            c.comment = cv["comment"].asStr("");
            d->cells.set(Table(ti), uint16_t(addr), c);
        }

        const js::Val& sims = v["sims"];
        for (size_t si = 0; si < sims.size(); ++si) {
            const js::Val& sv = sims[si];
            SimEntry s;
            s.enabled = sv["enabled"].asBool(true);
            s.table = Table(sv["table"].asInt(TBL_HOLDING));
            s.address = uint16_t(sv["address"].asInt(0));
            s.count = uint16_t(sv["count"].asInt(1));
            s.kind = SimKind(sv["kind"].asInt(SIM_INCREMENT));
            s.format = formatOf(sv["format"]);
            s.order = orderOf(sv["order"]);
            s.minValue = sv["min"].asNum(0);
            s.maxValue = sv["max"].asNum(65535);
            s.step = sv["step"].asNum(1);
            s.periodMs = uint32_t(sv["periodMs"].asInt(1000));
            // Поля появились в 1.9.0 вместе с починкой волн. В файлах постарше
            // их нет: период волны там был равен такту, и волна стояла на
            // месте, — берём 10 с, при которых она наконец поедет.
            s.cycleMs = uint32_t(sv["cycleMs"].asInt(10000));
            if (!s.cycleMs) s.cycleMs = 10000;
            s.srcTable = Table(sv["srcTable"].asInt(s.table));
            s.srcAddress = uint16_t(sv["srcAddress"].asInt(0));
            d->sims.push_back(s);
        }

        const js::Val& f = v["fault"];
        d->fault.enabled = f["enabled"].asBool(false);
        d->fault.responseDelayMs = uint32_t(f["responseDelayMs"].asInt(0));
        d->fault.jitterMs = uint32_t(f["jitterMs"].asInt(0));
        d->fault.dropPercent = uint8_t(f["dropPercent"].asInt(0));
        d->fault.corruptPercent = uint8_t(f["corruptPercent"].asInt(0));
        d->fault.forcedException = uint8_t(f["forcedException"].asInt(0));
        d->fault.forcedFcMask = uint32_t(f["forcedFcMask"].asNum(0));
        d->fault.listenOnly = f["listenOnly"].asBool(false);

        // Точки МЭК появились в схеме 3 (версия 2.0.0). В файлах постарше их
        // нет, и список просто остаётся пустым.
        d->iecCommonAddress = uint16_t(v["iecCommonAddress"].asInt(1));
        const js::Val& pts = v["iecPoints"];
        for (size_t pi = 0; pi < pts.size(); ++pi) {
            const js::Val& pv = pts[pi];
            IecPoint p;
            p.ioa  = uint32_t(pv["ioa"].asInt(1));
            p.type = uint8_t(pv["type"].asInt(iec::M_SP_NA_1));
            p.name = pv["name"].asStr("");
            p.group = uint8_t(pv["group"].asInt(0));
            p.spontaneous = pv["spontaneous"].asBool(true);
            p.acceptCommands = pv["acceptCommands"].asBool(false);
            const js::Val& b = pv["bind"];
            if (b.isObj()) {
                p.bind.enabled = true;
                p.bind.table   = Table(b["table"].asInt(TBL_HOLDING));
                p.bind.address = uint16_t(b["address"].asInt(0));
                p.bind.format  = formatOf(b["format"]);
                p.bind.order   = orderOf(b["order"]);
                p.bind.scale   = b["scale"].asNum(1.0);
                p.bind.offset  = b["offset"].asNum(0.0);
                if (p.bind.scale == 0.0) p.bind.scale = 1.0;
            } else {
                p.value.kind      = iec::Value::Kind(pv["kind"].asInt(iec::Value::V_NONE));
                p.value.i         = int32_t(pv["i"].asInt(0));
                p.value.f         = float(pv["f"].asNum(0.0));
                p.value.transient = pv["transient"].asBool(false);
                p.quality         = uint8_t(pv["quality"].asInt(iec::QB_NT));
            }
            d->iecPoints.set(p);
        }

        // M-Bus появился в схеме 4 (версия 2.3.0).
        {
            const js::Val& mo = v["mbus"];
            if (mo.isObj()) {
                d->mbus.id        = uint32_t(mo["id"].asNum(0)) % 100000000u;
                d->mbus.man       = mo["man"].asStr("MBV");
                if (!mbus::manValid(d->mbus.man)) d->mbus.man = "MBV";
                d->mbus.version   = uint8_t(mo["version"].asInt(1));
                d->mbus.medium    = uint8_t(mo["medium"].asInt(0x04));
                d->mbus.status    = uint8_t(mo["status"].asInt(0));
                d->mbus.secondary = mo["secondary"].asBool(false);
            }
            const js::Val& recs = v["mbusRecords"];
            for (size_t ri = 0; ri < recs.size(); ++ri) {
                const js::Val& e = recs[ri];
                MbusRecord r;
                r.name     = e["name"].asStr("");
                r.dataCode = uint8_t(e["dc"].asInt(mbus::DC_INT32) & 0x0F);
                r.function = uint8_t(e["fn"].asInt(0) & 3);
                r.storage  = uint32_t(e["storage"].asNum(0));
                r.tariff   = uint16_t(e["tariff"].asInt(0));
                r.subunit  = uint16_t(e["subunit"].asInt(0));
                r.vif      = uint8_t(e["vif"].asInt(0x03) & 0x7F);
                const std::string hx = e["vife"].asStr("");
                for (size_t k = 0; k + 1 < hx.size() && r.vife.size() < 10; k += 2) {
                    const int a = hexDigit(hx[k]), b2 = hexDigit(hx[k + 1]);
                    if (a < 0 || b2 < 0) break;
                    r.vife.push_back(uint8_t((a << 4) | b2));
                }
                r.acceptWrite = e["acceptWrite"].asBool(false);
                const js::Val& b = e["bind"];
                if (b.isObj()) {
                    r.bind.enabled = true;
                    r.bind.table   = Table(b["table"].asInt(TBL_HOLDING));
                    r.bind.address = uint16_t(b["address"].asInt(0));
                    r.bind.format  = formatOf(b["format"]);
                    r.bind.order   = orderOf(b["order"]);
                    r.bind.scale   = b["scale"].asNum(1.0);
                    r.bind.offset  = b["offset"].asNum(0.0);
                    if (r.bind.scale == 0.0) r.bind.scale = 1.0;
                } else {
                    r.value = e["value"].asNum(0.0);
                    r.text  = e["text"].asStr("");
                }
                d->mbusRecords.add(r);
            }
        }

        // BACnet появился в схеме 5 (версия 2.5.0).
        {
            const js::Val& bo = v["bacnet"];
            if (bo.isObj()) {
                BacDeviceInfo& bi = d->bacnet;
                bi.instance    = uint32_t(bo["instance"].asNum(1));
                if (bi.instance >= bac::INSTANCE_MAX) bi.instance = 1;
                bi.vendorName  = bo["vendorName"].asStr("SubUwU");
                bi.vendorId    = uint16_t(bo["vendorId"].asInt(0));
                bi.modelName   = bo["modelName"].asStr("MBVSim");
                bi.description = bo["description"].asStr("");
                bi.ip          = bo["ip"].asStr("");
                bi.port        = uint16_t(bo["port"].asInt(bac::DEFAULT_PORT));
                bi.net         = uint16_t(bo["net"].asInt(0));
                const std::string hx = bo["mac"].asStr("");
                for (size_t k = 0; k + 1 < hx.size() && bi.mac.size() < 8; k += 2) {
                    const int a = hexDigit(hx[k]), b2 = hexDigit(hx[k + 1]);
                    if (a < 0 || b2 < 0) break;
                    bi.mac.push_back(uint8_t((a << 4) | b2));
                }
                bi.maxApdu     = uint32_t(bo["maxApdu"].asNum(1476));
                if (bi.maxApdu < 50) bi.maxApdu = 50;
                bi.readObjects = bo["readObjects"].asBool(false);
            }
            const js::Val& objs = v["bacObjects"];
            for (size_t oi = 0; oi < objs.size(); ++oi) {
                const js::Val& e = objs[oi];
                BacObject o;
                o.type        = uint16_t(e["type"].asInt(bac::OT_ANALOG_VALUE));
                o.instance    = uint32_t(e["instance"].asNum(1));
                o.name        = e["name"].asStr("");
                o.description = e["description"].asStr("");
                o.units       = uint16_t(e["units"].asInt(bac::UNITS_NONE));
                o.covIncrement = float(e["covIncrement"].asNum(0.0));
                o.commandable = e["commandable"].asBool(false);
                o.acceptWrite = e["acceptWrite"].asBool(true);
                o.outOfService = e["outOfService"].asBool(false);
                o.activeText  = e["activeText"].asStr("Вкл");
                o.inactiveText = e["inactiveText"].asStr("Откл");
                o.states      = uint32_t(e["states"].asNum(3));
                const js::Val& st = e["stateText"];
                for (size_t k = 0; k < st.size(); ++k) o.stateText.push_back(st[k].asStr(""));
                o.relinquishDefault = e["relinquishDefault"].asNum(0.0);
                bindFromJson(e["bind"], o.bind);
                o.value = e["value"].asNum(o.relinquishDefault);
                if (!bacSupportedType(o.type) || o.instance >= bac::INSTANCE_MAX) continue;
                if (o.name.empty()) o.name = bac::objIdText(bac::objId(o.type, o.instance));
                d->bacObjects.add(o);
            }
        }

        // EtherNet/IP появился в схеме 7 (версия 2.8.0).
        {
            const js::Val& eo = v["enip"];
            if (eo.isObj()) {
                EipDeviceInfo& ei = d->eipnet;
                ei.id.vendor      = uint16_t(eo["vendor"].asInt(0));
                ei.id.deviceType  = uint16_t(eo["deviceType"].asInt(0x0C));
                ei.id.productCode = uint16_t(eo["productCode"].asInt(1));
                ei.id.major       = uint8_t(eo["major"].asInt(1));
                ei.id.minor       = uint8_t(eo["minor"].asInt(0));
                ei.id.status      = uint16_t(eo["status"].asInt(0x0030));
                ei.id.serial      = uint32_t(eo["serial"].asNum(0));
                ei.id.product     = eo["product"].asStr("MBVSim");
                ei.id.state       = uint8_t(eo["state"].asInt(3));
                ei.host           = eo["host"].asStr("");
                ei.port           = uint16_t(eo["port"].asInt(eip::TCP_PORT));
                ei.useRoute       = eo["useRoute"].asBool(false);
                ei.slot           = uint8_t(eo["slot"].asInt(0));
                ei.readTags       = eo["readTags"].asBool(false);
                if (ei.id.product.size() > 255) ei.id.product.resize(255);
            }
            const js::Val& asms = v["enipAssemblies"];
            for (size_t ai = 0; ai < asms.size(); ++ai) {
                const js::Val& e = asms[ai];
                EipAssembly a;
                a.instance = uint16_t(e["instance"].asInt(0));
                a.size     = uint16_t(e["size"].asInt(0));
                a.writable = e["writable"].asBool(false);
                a.name     = e["name"].asStr("");
                if (!eipAssemblyCheck(d->eipAssemblies, a, -1).empty()) continue;
                d->eipAssemblies.push_back(a);
            }
            const js::Val& pts = v["enipPoints"];
            for (size_t pi = 0; pi < pts.size(); ++pi) {
                const js::Val& e = pts[pi];
                EipPoint pt;
                const std::string kind = e["kind"].asStr("attr");
                pt.kind = (kind == "assembly") ? EIP_ASSEMBLY
                          : (kind == "tag") ? EIP_TAG : EIP_ATTR;
                pt.name        = e["name"].asStr("");
                pt.cls         = uint16_t(e["class"].asInt(0x64));
                pt.instance    = uint32_t(e["instance"].asNum(1));
                pt.attr        = uint16_t(e["attr"].asInt(1));
                pt.asmInstance = uint16_t(e["asmInstance"].asInt(100));
                pt.asmOffset   = uint16_t(e["offset"].asInt(0));
                pt.type        = uint16_t(e["type"].asInt(eip::T_DINT));
                pt.bit         = e["bit"].asInt(-1);
                pt.writable    = e["writable"].asBool(false);
                bindFromJson(e["bind"], pt.bind);
                pt.value       = e["value"].asNum(0.0);
                // Негодную точку молча пропускаем: лучше потерять одну строку,
                // чем открыть проект с адресом, которого не бывает.
                if (!eipPointCheck(d->eipPoints, d->eipAssemblies, pt, -1).empty()) continue;
                d->eipPoints.add(pt);
            }
        }

        const js::Val& files = v["fileRecords"];
        for (size_t fi = 0; fi < files.size(); ++fi) {
            const js::Val& fv = files[fi];
            const uint16_t num = uint16_t(fv["file"].asInt(0));
            const std::string data = fv["data"].asStr();
            std::vector<uint16_t> rec;
            for (size_t k = 0; k + 3 < data.size(); k += 4) {
                const int a = hexDigit(data[k]), b2 = hexDigit(data[k + 1]);
                const int c = hexDigit(data[k + 2]), e = hexDigit(data[k + 3]);
                if (a < 0 || b2 < 0 || c < 0 || e < 0) break;
                rec.push_back(uint16_t((a << 12) | (b2 << 8) | (c << 4) | e));
            }
            if (!rec.empty()) d->fileRecords[num] = rec;
        }

        p.devices.push_back(std::move(d));
    }

    const js::Val& polls = root["polls"];
    for (size_t i = 0; i < polls.size(); ++i) {
        const js::Val& v = polls[i];
        PollDef q;
        q.id = int(v["id"].asInt(int(i) + 1));
        q.name = v["name"].asStr("Опрос");
        q.linkId = int(v["linkId"].asInt(0));
        q.unitId = uint8_t(v["unitId"].asInt(1));
        q.fc = uint8_t(v["fc"].asInt(FC_READ_HOLDING));
        // Опрос функцией 23 из прежних проектов читается как опрос функцией
        // 03: те же регистры хранения, но без записи нуля в первый из них.
        if (q.fc == FC_RW_MULTI_REGS) q.fc = FC_READ_HOLDING;
        q.address = uint16_t(v["address"].asInt(0));
        q.quantity = uint16_t(v["quantity"].asInt(10));
        q.periodMs = uint32_t(v["periodMs"].asInt(1000));
        q.enabled = v["enabled"].asBool(true);
        // Старые файлы полей не содержат — там был только циклический опрос,
        // и умолчания дают ровно прежнее поведение.
        q.mode = ExchangeMode(v["mode"].asInt(XM_POLL));
        if (q.mode > XM_INTERROGATION) q.mode = XM_POLL;
        q.traceChanges = v["traceChanges"].asBool(false);
        q.sub1 = uint16_t(v["sub1"].asInt(0));
        q.sub2 = uint16_t(v["sub2"].asInt(0));
        q.format = formatOf(v["format"]);
        q.order = orderOf(v["order"]);
        const js::Val& cs = v["comments"];
        for (size_t k = 0; k < cs.size(); ++k) {
            const int addr = cs[k]["addr"].asInt(-1);
            if (addr < 0 || addr > 65535) continue;
            q.setComment(uint16_t(addr), cs[k]["comment"].asStr(""));
        }
        const js::Val& cl = v["cells"];
        for (size_t k = 0; k < cl.size(); ++k) {
            const int addr = cl[k]["addr"].asInt(-1);
            const int f = cl[k]["format"].asInt(FMT_UNSIGNED);
            const int o = cl[k]["order"].asInt(BO_BIG);
            if (addr < 0 || addr > 65535 || f < 0 || f >= FMT_COUNT || o < 0 || o >= BO_COUNT)
                continue;
            PollDef::Cell c;
            c.format = Format(f);
            c.order  = ByteOrder(o);
            q.cells[uint16_t(addr)] = c;
        }
        q.pruneCells();
        p.polls.push_back(q);
        p.pollStates.push_back(std::make_shared<PollState>());
    }

    const js::Val& writes = root["writes"];
    for (size_t i = 0; i < writes.size(); ++i) {
        const js::Val& v = writes[i];
        WriteDef w;
        w.id = int(v["id"].asInt(int(i) + 1));
        w.name = v["name"].asStr("Запись");
        w.linkId = int(v["linkId"].asInt(0));
        w.unitId = uint8_t(v["unitId"].asInt(1));
        w.fc = uint8_t(v["fc"].asInt(FC_WRITE_MULTI_REGS));
        w.address = uint16_t(v["address"].asInt(0));
        w.quantity = uint16_t(v["quantity"].asInt(1));
        w.enabled = v["enabled"].asBool(true);
        w.periodic = v["periodic"].asBool(false);
        w.periodMs = uint32_t(v["periodMs"].asInt(1000));
        w.andMask = uint16_t(v["andMask"].asInt(0xFFFF));
        w.orMask = uint16_t(v["orMask"].asInt(0));
        w.readAddress = uint16_t(v["readAddress"].asInt(0));
        w.readQuantity = uint16_t(v["readQuantity"].asInt(0));
        w.format = formatOf(v["format"]);
        w.order = orderOf(v["order"]);
        {
            const js::Val& cs = v["comments"];
            for (size_t k = 0; k < cs.size(); ++k) {
                const int at = cs[k]["index"].asInt(-1);
                const std::string text = cs[k]["comment"].asStr("");
                if (at < 0 || at > 65535 || text.empty()) continue;
                w.comments[uint16_t(at)] = text;
            }
            const js::Val& cl = v["cells"];
            for (size_t k = 0; k < cl.size(); ++k) {
                const int addr = cl[k]["index"].asInt(-1);
                const int f = cl[k]["format"].asInt(FMT_UNSIGNED);
                const int o = cl[k]["order"].asInt(BO_BIG);
                if (addr < 0 || addr > 65535 || f < 0 || f >= FMT_COUNT || o < 0 || o >= BO_COUNT)
                    continue;
                PollDef::Cell c;
                c.format = Format(f);
                c.order  = ByteOrder(o);
                w.cells[uint16_t(addr)] = c;
            }
        }
        w.normalize();          // заодно убирает вид значений вне диапазона
        const std::string bits = v["bits"].asStr("");
        for (size_t k = 0; k < bits.size() && k < w.bits.size(); ++k)
            w.bits[k] = (bits[k] == '1') ? 1 : 0;
        const std::string hex = v["values"].asStr("");
        auto nib = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            return -1;
        };
        for (size_t k = 0; k * 4 + 3 < hex.size() && k < w.regs.size(); ++k) {
            const int a = nib(hex[k * 4]), b = nib(hex[k * 4 + 1]);
            const int c = nib(hex[k * 4 + 2]), e = nib(hex[k * 4 + 3]);
            if (a < 0 || b < 0 || c < 0 || e < 0) break;
            w.regs[k] = uint16_t((a << 12) | (b << 8) | (c << 4) | e);
        }
        p.writes.push_back(w);
        p.writeStates.push_back(std::make_shared<WriteState>());
    }

    p.bumpIds();
    p.fileName = path;
    p.dirty = false;
    return true;
}

// ===========================================================================
//                                  CSV
// ===========================================================================
bool exportDeviceCsv(const SlaveDevice& dev, const std::string& path, std::string& err) {
    SlaveDevice& d = const_cast<SlaveDevice&>(dev);
    std::string out = "Таблица;Адрес;Значение;Hex\n";
    char line[128];
    std::lock_guard g(d.mtx);
    for (int ti = 0; ti < TBL_COUNT; ++ti) {
        const Table t = Table(ti);
        for (uint32_t a = 0; a < 65536; ++a) {
            if (SlaveDevice::isBitTable(t)) {
                if (!d.bits(t).defined(uint16_t(a))) continue;
                const int v = d.bits(t).get(uint16_t(a)) ? 1 : 0;
                std::snprintf(line, sizeof(line), "%s;%u;%d;%d\n", tablePrefix(t), a, v, v);
            } else {
                if (!d.regs(t).defined(uint16_t(a))) continue;
                const uint16_t v = d.regs(t).get(uint16_t(a));
                std::snprintf(line, sizeof(line), "%s;%u;%u;%04X\n", tablePrefix(t), a, v, v);
            }
            out += line;
        }
    }
    // BOM, чтобы Excel открыл UTF-8 корректно.
    return writeWholeFile(path, std::string("\xEF\xBB\xBF") + out, err);
}

bool importDeviceCsv(SlaveDevice& d, const std::string& path, std::string& err, int& imported) {
    imported = 0;
    std::string text;
    if (!readWholeFile(path, text, err)) return false;
    if (text.size() >= 3 && uint8_t(text[0]) == 0xEF) text.erase(0, 3);

    std::istringstream ss(text);
    std::string line;
    bool first = true;
    std::lock_guard g(d.mtx);

    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;
        if (first) {
            first = false;
            // Пропускаем заголовок, если он есть.
            if (line.find("Адрес") != std::string::npos || line.find("Address") != std::string::npos)
                continue;
        }
        // Разделитель — ; или , или табуляция.
        std::vector<std::string> f;
        std::string cur;
        for (char c : line) {
            if (c == ';' || c == ',' || c == '\t') { f.push_back(cur); cur.clear(); }
            else cur += c;
        }
        f.push_back(cur);
        if (f.size() < 2) continue;

        Table t = TBL_HOLDING;
        size_t addrIdx = 0, valIdx = 1;
        if (f.size() >= 3) {
            const std::string& p0 = f[0];
            if (p0 == "0x" || p0 == "0X") t = TBL_COIL;
            else if (p0 == "1x" || p0 == "1X") t = TBL_DISCRETE;
            else if (p0 == "3x" || p0 == "3X") t = TBL_INPUT;
            else if (p0 == "4x" || p0 == "4X") t = TBL_HOLDING;
            else { addrIdx = 0; valIdx = 1; goto parse; }
            addrIdx = 1;
            valIdx = 2;
        }
    parse:
        {
            char* e = nullptr;
            const long a = std::strtol(f[addrIdx].c_str(), &e, 0);
            if (e == f[addrIdx].c_str() || a < 0 || a > 65535) continue;
            const std::string& vs = f[valIdx];
            const long long v = std::strtoll(vs.c_str(), &e, 0);
            if (e == vs.c_str()) continue;
            if (SlaveDevice::isBitTable(t)) {
                d.bits(t).set(uint16_t(a), v != 0);
                d.bits(t).define(uint32_t(a), 1);
            } else {
                d.regs(t).set(uint16_t(a), uint16_t(v & 0xFFFF));
                d.regs(t).define(uint32_t(a), 1);
            }
            ++imported;
        }
    }
    if (imported == 0) {
        err = "В файле не найдено ни одной строки вида «адрес;значение».";
        return false;
    }
    return true;
}

bool exportTrafficText(const TrafficLog& log, const std::string& path, bool decode,
                       std::string& err) {
    std::vector<TrafficEntry> snap;
    const_cast<TrafficLog&>(log).snapshot(snap, 1000000);
    std::string out = "# Журнал обмена MBVSim\n";
    for (const auto& e : snap) {
        out += TrafficLog::formatEntry(e, decode);
        out += '\n';
    }
    return writeWholeFile(path, std::string("\xEF\xBB\xBF") + out, err);
}

// ===========================================================================
//        Импорт конфигураций Modbus Poll (.mbp) и Modbus Slave (.mbs)
// ===========================================================================
// Формат обеих программ закрытый, поэтому разбор восстановлен по образцам.
// Структура, на которую он опирается, устойчива и легко проверяется:
//
//   заголовок: u32 версия (7002 = Modbus Poll 7.0.02, 6102 = Modbus Slave 6.1.02)
//              далее несколько служебных полей
//   ... область данных (у Modbus Slave — значения регистров) ...
//   на каждое окно определения:
//       WINDOWPLACEMENT — стандартная структура Windows, узнаётся однозначно:
//           u32 length = 44, u32 flags, u32 showCmd,
//           POINT ptMinPosition, POINT ptMaxPosition (обычно -1,-1),
//           RECT rcNormalPosition
//       затем геометрия таблицы:
//           Modbus Slave: u32 ncols, u32 nrows, u32 colWidth[ncols], u32 rowHeight[nrows]
//           Modbus Poll:  u32 ?, slaveId, funcIndex, quantity, address, scanRate,
//                         затем u32 rowHeight[quantity]
//       число строк таблицы равно Quantity — это и есть опорная величина.
//   в хвосте файла — тройка (slaveId, funcIndex, address).
//
// Код функции хранится индексом выпадающего списка: 0→01, 1→02, 2→03, 3→04, 4→23.
//
// Разбор принимает результат, только если он проходит проверки: количество из
// полей совпало с числом строк таблицы, Unit ID в диапазоне 1…247, адрес не
// выходит за 65535. Что не удалось восстановить — честно перечисляется в отчёте.

namespace {

inline uint32_t rdU32(const std::string& d, size_t o) {
    if (o + 4 > d.size()) return 0;
    return uint32_t(uint8_t(d[o])) | (uint32_t(uint8_t(d[o + 1])) << 8) |
           (uint32_t(uint8_t(d[o + 2])) << 16) | (uint32_t(uint8_t(d[o + 3])) << 24);
}
inline int32_t rdI32(const std::string& d, size_t o) { return int32_t(rdU32(d, o)); }

// Индекс в выпадающем списке функций -> код функции Modbus.
uint8_t funcFromIndex(uint32_t idx) {
    switch (idx) {
        case 0: return FC_READ_COILS;
        case 1: return FC_READ_DISCRETE_INPUTS;
        case 2: return FC_READ_HOLDING;
        case 3: return FC_READ_INPUT;
        // Пятая строка списка в Modbus Poll — чтение/запись регистров (23).
        // Опросом она здесь не выполняется (см. загрузку проекта): читаем те
        // же регистры хранения функцией 03.
        case 4: return FC_READ_HOLDING;
        default: return 0;
    }
}

Table tableFromFunc(uint8_t fc) {
    switch (fc) {
        case FC_READ_COILS:           return TBL_COIL;
        case FC_READ_DISCRETE_INPUTS: return TBL_DISCRETE;
        case FC_READ_INPUT:           return TBL_INPUT;
        default:                      return TBL_HOLDING;
    }
}

struct WindowRec {
    size_t   offset   = 0;    // смещение поля length = 44
    size_t   afterRect = 0;   // смещение сразу за rcNormalPosition
    int32_t  rect[4]  = {0, 0, 0, 0};
    uint32_t quantity = 0;    // число строк таблицы
    uint32_t slaveId  = 0;
    uint8_t  fc       = 0;
    uint32_t address  = 0;
    uint32_t scanRate = 0;
    bool     fieldsOk = false;  // поля определения прочитаны и прошли проверку
};

// Поиск структур WINDOWPLACEMENT.
std::vector<WindowRec> findWindows(const std::string& d) {
    std::vector<WindowRec> out;
    if (d.size() < 48) return out;
    for (size_t o = 0; o + 44 <= d.size(); o += 4) {
        if (rdU32(d, o) != 44) continue;
        const uint32_t flags = rdU32(d, o + 4);
        const uint32_t show  = rdU32(d, o + 8);
        if (flags > 3 || show > 11) continue;
        bool ptsOk = true;
        for (int i = 0; i < 4; ++i) {
            const uint32_t v = rdU32(d, o + 12 + 4 * i);
            if (v != 0xFFFFFFFFu && v > 20000) { ptsOk = false; break; }
        }
        if (!ptsOk) continue;
        WindowRec w;
        for (int i = 0; i < 4; ++i) w.rect[i] = rdI32(d, o + 28 + 4 * i);
        if (w.rect[2] <= w.rect[0] || w.rect[3] <= w.rect[1]) continue;
        if (w.rect[2] - w.rect[0] > 20000 || w.rect[3] - w.rect[1] > 20000) continue;
        w.offset = o;
        w.afterRect = o + 44;
        out.push_back(w);
    }
    return out;
}

// Длина серии одинаковых правдоподобных высот строк начиная со смещения p.
uint32_t runOfRowHeights(const std::string& d, size_t p, uint32_t& height) {
    const uint32_t v = rdU32(d, p);
    if (v < 20 || v > 10000) return 0;
    uint32_t n = 1;
    while (p + 4 * size_t(n) + 4 <= d.size() && rdU32(d, p + 4 * size_t(n)) == v) ++n;
    height = v;
    return n;
}

// Разбор геометрии таблицы в стиле Modbus Slave: ncols, nrows, ширины, высоты.
bool parseGridSlave(const std::string& d, size_t after, uint32_t& quantity) {
    for (int extra = 0; extra < 8; ++extra) {
        const size_t p = after + 4u * unsigned(extra);
        const uint32_t nc = rdU32(d, p), nr = rdU32(d, p + 4);
        if (nc < 1 || nc > 40 || nr < 1 || nr > 65536) continue;
        if (p + 8 + 4ull * (nc + nr) > d.size()) continue;
        const uint32_t w0 = rdU32(d, p + 8);
        if (w0 < 20 || w0 > 10000) continue;
        bool ok = true;
        for (uint32_t i = 1; i < nc && ok; ++i) ok = (rdU32(d, p + 8 + 4ull * i) == w0);
        if (!ok) continue;
        const uint32_t h0 = rdU32(d, p + 8 + 4ull * nc);
        if (h0 < 20 || h0 > 10000) continue;
        for (uint32_t i = 1; i < nr && ok; ++i) ok = (rdU32(d, p + 8 + 4ull * (nc + i)) == h0);
        if (!ok) continue;
        quantity = nr;
        return true;
    }
    return false;
}

// Разбор в стиле Modbus Poll: поля определения, затем высоты строк.
// Принимается, только если количество из полей совпало с числом строк.
bool parseGridPoll(const std::string& d, size_t after, WindowRec& w) {
    for (int extra = 0; extra < 16; ++extra) {
        const size_t p = after + 4u * unsigned(extra);
        uint32_t h = 0;
        const uint32_t rows = runOfRowHeights(d, p, h);
        if (rows < 2) continue;

        w.quantity = rows;
        // Поля определения идут непосредственно перед серией высот.
        if (extra >= 5) {
            const size_t f = p - 4 * 5;
            const uint32_t slave = rdU32(d, f);
            const uint32_t fidx  = rdU32(d, f + 4);
            const uint32_t qty   = rdU32(d, f + 8);
            const uint32_t addr  = rdU32(d, f + 12);
            const uint32_t scan  = rdU32(d, f + 16);
            const uint8_t  fc    = funcFromIndex(fidx);
            if (qty == rows && slave >= 1 && slave <= 247 && fc != 0 && addr <= 65535 &&
                scan >= 1 && scan <= 600000) {
                w.slaveId = slave;
                w.fc = fc;
                w.address = addr;
                w.scanRate = scan;
                w.fieldsOk = true;
            }
        }
        return true;
    }
    return false;
}

// Тройка (slaveId, funcIndex, address) в хвосте файла.
bool parseTrailer(const std::string& d, uint32_t& slaveId, uint8_t& fc, uint32_t& address) {
    size_t last = d.size() & ~size_t(3);
    while (last >= 4 && rdU32(d, last - 4) == 0) last -= 4;
    if (last < 12) return false;
    // Ищем в последних 16 значениях пару «допустимый Unit ID + индекс функции».
    const size_t from = (last > 64) ? last - 64 : 0;
    for (size_t p = last; p >= from + 8; p -= 4) {
        const uint32_t s = rdU32(d, p - 8);
        const uint32_t f = rdU32(d, p - 4);
        const uint8_t code = funcFromIndex(f);
        if (s >= 1 && s <= 247 && code != 0) {
            slaveId = s;
            fc = code;
            address = rdU32(d, p);   // следом обычно адрес; 0 — тоже допустимо
            if (address > 65535) address = 0;
            return true;
        }
        if (p < 8) break;
    }
    return false;
}

}  // namespace

// ---------------------------------------------------------------------------
// Разбор текстовой выгрузки: строки вида «4x;100;1234» или «Alias;00000;123».
static bool importTextTable(Project& p, const std::string& text, ImportReport& rep) {
    std::istringstream ss(text);
    std::string line;
    SlaveDevice* dev = nullptr;
    int values = 0;

    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.empty()) continue;

        std::vector<std::string> f;
        std::string cur;
        for (char c : line) {
            if (c == ';' || c == ',' || c == '\t') { f.push_back(cur); cur.clear(); }
            else cur += c;
        }
        f.push_back(cur);
        if (f.size() < 2) continue;

        char* e = nullptr;
        const long addr = std::strtol(f[f.size() - 2].c_str(), &e, 0);
        if (e == f[f.size() - 2].c_str()) continue;
        const long long val = std::strtoll(f.back().c_str(), &e, 0);
        if (e == f.back().c_str()) continue;
        if (addr < 0 || addr > 65535) continue;

        if (!dev) {
            p.addDefaultDevice(p.links.empty() ? -1 : p.links.front().id);
            dev = p.devices.back().get();
            dev->name = "Импорт";
            ++rep.devices;
        }
        std::lock_guard g(dev->mtx);
        dev->holding.set(uint16_t(addr), uint16_t(val & 0xFFFF));
        dev->holding.define(uint32_t(addr), 1);
        ++values;
    }
    if (values) {
        rep.blocks = 1;
        rep.recognized = true;
        char b[160];
        std::snprintf(b, sizeof(b), "Из текстовой выгрузки прочитано значений: %d.", values);
        rep.note = b;
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
bool importModbusToolFile(Project& p, const std::string& path, ImportReport& rep,
                          std::string& err) {
    std::string data;
    if (!readWholeFile(path, data, err)) return false;
    if (data.size() < 64) { err = "Файл слишком мал или пуст."; return false; }

    // Текстовая выгрузка?
    size_t printable = 0;
    const size_t probe = std::min<size_t>(data.size(), 512);
    for (size_t i = 0; i < probe; ++i) {
        const uint8_t c = uint8_t(data[i]);
        if (c == '\t' || c == '\r' || c == '\n' || (c >= 32 && c < 127) || c >= 0xC0) ++printable;
    }
    if (probe && printable * 100 / probe > 92) {
        if (importTextTable(p, data, rep)) return true;
        err = "Это текстовый файл, но строк вида «адрес;значение» в нём не найдено.";
        return false;
    }

    // Тип определяем по расширению, а не по содержимому: у обеих программ
    // одинаковая структура окон, различается только роль.
    auto endsWith = [&](const char* ext) {
        const size_t n = std::strlen(ext);
        if (path.size() < n) return false;
        for (size_t i = 0; i < n; ++i) {
            char a = path[path.size() - n + i], b = ext[i];
            if (a >= 'A' && a <= 'Z') a = char(a - 'A' + 'a');
            if (a != b) return false;
        }
        return true;
    };
    const bool isSlave = endsWith(".mbs");
    const bool isPoll  = endsWith(".mbp");
    if (!isSlave && !isPoll) {
        err = "Ожидался файл .mbp (Modbus Poll) или .mbs (Modbus Slave).";
        return false;
    }

    const uint32_t version = rdU32(data, 0);

    auto windows = findWindows(data);
    if (windows.empty()) {
        char v[32];
        std::snprintf(v, sizeof(v), "%u", version);
        err = std::string("В файле не найдено ни одного определения. Версия в заголовке: ") + v +
              ".\n\nФормат Modbus Poll/Slave закрытый и меняется между выпусками. "
              "Обходной путь: в исходной программе выполните экспорт в CSV или текст "
              "и импортируйте выгрузку — она читается точно.";
        return false;
    }

    // Общие для файла Unit ID / функция / адрес из хвоста.
    uint32_t tailSlave = 0, tailAddr = 0;
    uint8_t  tailFc = 0;
    const bool haveTail = parseTrailer(data, tailSlave, tailFc, tailAddr);

    for (auto& w : windows) {
        if (isPoll) {
            if (!parseGridPoll(data, w.afterRect, w)) parseGridSlave(data, w.afterRect, w.quantity);
        } else {
            if (!parseGridSlave(data, w.afterRect, w.quantity)) parseGridPoll(data, w.afterRect, w);
        }
        if (!w.fieldsOk && haveTail) {
            w.slaveId = tailSlave;
            w.fc = tailFc;
            w.address = tailAddr;
        }
        if (w.slaveId < 1 || w.slaveId > 247) w.slaveId = 1;
        if (w.fc == 0) w.fc = FC_READ_HOLDING;
        if (w.quantity < 1 || w.quantity > 65535) w.quantity = 10;
        if (w.scanRate < 10 || w.scanRate > 600000) w.scanRate = 1000;
    }

    // ---- создаём канал под импортированные определения
    p.addDefaultLink();
    LinkConfig& link = p.links.back();
    link.name = isSlave ? "Импорт Modbus Slave" : "Импорт Modbus Poll";
    link.role = isSlave ? ROLE_SLAVE : ROLE_MASTER;
    link.autoStart = false;
    if (isSlave) {
        link.kind = LINK_TCP_SERVER;
        link.mode = MODE_TCP;
        link.net.host = "0.0.0.0";
    } else {
        link.kind = LINK_TCP_CLIENT;
        link.mode = MODE_TCP;
        link.net.host = "127.0.0.1";
    }
    link.net.port = 502;
    ++rep.links;

    for (const auto& w : windows) {
        if (isSlave) {
            SlaveDevice* dev = p.deviceFor(link.id, uint8_t(w.slaveId));
            if (!dev) {
                p.addDefaultDevice(link.id);
                dev = p.devices.back().get();
                dev->unitId = uint8_t(w.slaveId);
                char nm[64];
                std::snprintf(nm, sizeof(nm), "Устройство %u", unsigned(w.slaveId));
                dev->name = nm;
                ++rep.devices;
            }
            std::lock_guard g(dev->mtx);
            const Table t = tableFromFunc(w.fc);
            uint32_t cnt = w.quantity;
            if (w.address + cnt > 65536) cnt = 65536 - w.address;
            dev->defineBlock(t, w.address, cnt);
            ++rep.blocks;
        } else {
            p.addDefaultPoll(link.id);
            PollDef& q = p.polls.back();
            q.unitId = uint8_t(w.slaveId);
            q.fc = w.fc;
            q.address = uint16_t(w.address);
            const uint32_t maxQ = (w.fc == FC_READ_COILS || w.fc == FC_READ_DISCRETE_INPUTS)
                                      ? 2000u : 125u;
            q.quantity = uint16_t(w.quantity > maxQ ? maxQ : w.quantity);
            q.periodMs = w.scanRate;
            char nm[80];
            std::snprintf(nm, sizeof(nm), "FC%02u  адрес %u x%u", unsigned(w.fc),
                          unsigned(w.address), unsigned(q.quantity));
            q.name = nm;
            ++rep.polls;
        }
    }

    p.bumpIds();
    rep.recognized = true;

    // ---- отчёт: что восстановлено, а что нет
    bool allFields = true;
    bool anyClamped = false;
    for (const auto& w : windows) {
        if (!w.fieldsOk) allFields = false;
        const uint32_t maxQ = (w.fc == FC_READ_COILS || w.fc == FC_READ_DISCRETE_INPUTS)
                                  ? 2000u : 125u;
        if (!isSlave && w.quantity > maxQ) anyClamped = true;
    }
    std::string note;
    {
        char b[300];
        std::snprintf(b, sizeof(b), "Файл %s, версия %u. Определений найдено: %u.",
                      isSlave ? "Modbus Slave (.mbs)" : "Modbus Poll (.mbp)",
                      version, unsigned(windows.size()));
        note = b;
    }
    if (!allFields && haveTail)
        note += " Unit ID, функция и адрес взяты из общей записи файла — "
                "если определений несколько, проверьте их по отдельности.";
    if (!allFields && !haveTail)
        note += " Unit ID, функцию и адрес восстановить не удалось — подставлены значения "
                "по умолчанию, проверьте их.";
    if (anyClamped)
        note += " Количество у некоторых опросов превышало предел одного запроса Modbus "
                "и было уменьшено.";
    note += isSlave
        ? " Настройки COM-порта и сети в файле хранятся отдельно и не восстанавливаются — "
          "задайте их в свойствах канала."
        : " Настройки порта, формат отображения и параметры записи в файле хранятся "
          "отдельно и не восстанавливаются — проверьте свойства канала.";
    rep.note = note;
    return true;
}

}  // namespace mb
