#include "mbuscodec.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace mb {
namespace mbus {

// ============================================================ Поле CI ======
const char* ciName(uint8_t ci) {
    switch (ci) {
        case CI_APP_RESET:       return "сброс прикладного уровня";
        case CI_DATA_SEND:       return "отправка данных";
        case CI_SELECT:          return "выбор по вторичному адресу";
        case CI_SYNC_ACTION:     return "синхронизация";
        case CI_DATA_SEND_M2:    return "отправка данных (режим 2)";
        case CI_SELECT_M2:       return "выбор (режим 2)";
        case CI_RSP_ERROR:       return "ответ: ошибка прикладного уровня";
        case CI_RSP_ALARM:       return "ответ: тревога";
        case CI_RSP_VARIABLE:    return "ответ: переменная структура";
        case CI_RSP_FIXED:       return "ответ: постоянная структура";
        case CI_RSP_VARIABLE_M2: return "ответ: переменная структура (режим 2)";
        case CI_RSP_FIXED_M2:    return "ответ: постоянная структура (режим 2)";
        default: break;
    }
    if (ciBaud(ci)) return "смена скорости";
    return "неизвестный CI";
}

uint32_t ciBaud(uint8_t ci) {
    static const uint32_t rates[8] = {300, 600, 1200, 2400, 4800, 9600, 19200, 38400};
    if (ci < CI_BAUD_300 || ci > CI_BAUD_38400) return 0;
    return rates[ci - CI_BAUD_300];
}

// ============================================================ BCD ==========
uint64_t bcdDecode(const uint8_t* p, size_t n, bool& ok) {
    ok = true;
    uint64_t v = 0;
    for (size_t i = n; i-- > 0;) {
        const uint8_t hi = uint8_t(p[i] >> 4), lo = uint8_t(p[i] & 0x0F);
        if (hi > 9 || lo > 9) ok = false;
        v = v * 100 + uint64_t(hi % 10) * 10 + uint64_t(lo % 10);
    }
    return v;
}

void bcdEncode(uint64_t v, uint8_t* out, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        const uint8_t lo = uint8_t(v % 10); v /= 10;
        const uint8_t hi = uint8_t(v % 10); v /= 10;
        out[i] = uint8_t((hi << 4) | lo);
    }
}

// ============================================================ Заголовок ====
bool parseHeader(const uint8_t* p, size_t n, Header& h, std::string& err) {
    if (n < kHeaderLen) { err = "заголовок короче 12 октетов"; return false; }
    bool ok = false;
    h.id = uint32_t(bcdDecode(p, 4, ok));
    if (!ok) { err = "номер прибора не в BCD"; return false; }
    h.man       = uint16_t(p[4] | (p[5] << 8));
    h.version   = p[6];
    h.medium    = p[7];
    h.access    = p[8];
    h.status    = p[9];
    h.signature = uint16_t(p[10] | (p[11] << 8));
    return true;
}

void buildHeader(const Header& h, uint8_t out[kHeaderLen]) {
    bcdEncode(h.id, out, 4);
    out[4]  = uint8_t(h.man & 0xFF);
    out[5]  = uint8_t(h.man >> 8);
    out[6]  = h.version;
    out[7]  = h.medium;
    out[8]  = h.access;
    out[9]  = h.status;
    out[10] = uint8_t(h.signature & 0xFF);
    out[11] = uint8_t(h.signature >> 8);
}

// ============================================================ Выбор ========
bool selectionFromMask(const std::string& mask, Selection& s) {
    if (mask.size() != 8) return false;
    uint8_t nib[8];
    for (int i = 0; i < 8; ++i) {
        const char c = mask[size_t(i)];
        if (c >= '0' && c <= '9')      nib[i] = uint8_t(c - '0');
        else if (c == 'F' || c == 'f') nib[i] = 0x0F;
        else return false;
    }
    // В строке старшая цифра первая, на линии младший октет первый.
    for (int b = 0; b < 4; ++b) {
        const int hiDigit = 7 - (b * 2 + 1);   // позиция в строке
        const int loDigit = 7 - (b * 2);
        s.id[b] = uint8_t((nib[hiDigit] << 4) | nib[loDigit]);
    }
    return true;
}

std::string selectionMask(const Selection& s) {
    std::string r(8, '0');
    for (int b = 0; b < 4; ++b) {
        const uint8_t hi = uint8_t(s.id[b] >> 4), lo = uint8_t(s.id[b] & 0x0F);
        r[size_t(7 - (b * 2 + 1))] = hi > 9 ? 'F' : char('0' + hi);
        r[size_t(7 - (b * 2))]     = lo > 9 ? 'F' : char('0' + lo);
    }
    return r;
}

Selection selectionExact(uint32_t id, uint16_t man, uint8_t version, uint8_t medium) {
    Selection s;
    bcdEncode(id, s.id, 4);
    s.man = man;
    s.version = version;
    s.medium = medium;
    return s;
}

void buildSelection(const Selection& s, uint8_t out[kSelectionLen]) {
    std::memcpy(out, s.id, 4);
    out[4] = uint8_t(s.man & 0xFF);
    out[5] = uint8_t(s.man >> 8);
    out[6] = s.version;
    out[7] = s.medium;
}

bool parseSelection(const uint8_t* p, size_t n, Selection& s) {
    if (n < kSelectionLen) return false;
    std::memcpy(s.id, p, 4);
    s.man     = uint16_t(p[4] | (p[5] << 8));
    s.version = p[6];
    s.medium  = p[7];
    return true;
}

bool selectionMatches(const Selection& s, uint32_t id, uint16_t man, uint8_t version,
                      uint8_t medium) {
    uint8_t mine[4];
    bcdEncode(id, mine, 4);
    for (int b = 0; b < 4; ++b) {
        const uint8_t hi = uint8_t(s.id[b] >> 4), lo = uint8_t(s.id[b] & 0x0F);
        if (hi != 0x0F && hi != (mine[b] >> 4))   return false;
        if (lo != 0x0F && lo != (mine[b] & 0x0F)) return false;
    }
    if (s.man != 0xFFFF && s.man != man)       return false;
    if (s.version != 0xFF && s.version != version) return false;
    if (s.medium != 0xFF && s.medium != medium)   return false;
    return true;
}

// ============================================ Изготовитель и среда =========
bool manValid(const std::string& t) {
    if (t.size() != 3) return false;
    for (char c : t)
        if (c < 'A' || c > 'Z') return false;
    return true;
}

uint16_t manEncode(const std::string& t) {
    if (!manValid(t)) return 0;
    return uint16_t(((t[0] - 64) << 10) | ((t[1] - 64) << 5) | (t[2] - 64));
}

std::string manDecode(uint16_t code) {
    std::string r(3, '?');
    const int c[3] = {(code >> 10) & 0x1F, (code >> 5) & 0x1F, code & 0x1F};
    for (int i = 0; i < 3; ++i)
        if (c[i] >= 1 && c[i] <= 26) r[size_t(i)] = char(64 + c[i]);
    return r;
}

const char* mediumName(uint8_t m) {
    switch (m) {
        case 0x00: return "Прочее";
        case 0x01: return "Нефть";
        case 0x02: return "Электричество";
        case 0x03: return "Газ";
        case 0x04: return "Тепло (обратка)";
        case 0x05: return "Пар";
        case 0x06: return "Горячая вода";
        case 0x07: return "Вода";
        case 0x08: return "Распределитель тепла";
        case 0x09: return "Сжатый воздух";
        case 0x0A: return "Холод (обратка)";
        case 0x0B: return "Холод (подача)";
        case 0x0C: return "Тепло (подача)";
        case 0x0D: return "Тепло/холод";
        case 0x0E: return "Шина/система";
        case 0x0F: return "Неизвестная среда";
        case 0x16: return "Холодная вода";
        case 0x17: return "Двойная вода";
        case 0x18: return "Давление";
        case 0x19: return "АЦП";
        default:   return "Зарезервировано";
    }
}

// ============================================================ DIF ==========
int dataCodeLen(uint8_t dc) {
    static const int len[16] = {0, 1, 2, 3, 4, 4, 6, 8, 0, 1, 2, 3, 4, -1, 6, 0};
    return len[dc & 0x0F];
}

const char* dataCodeName(uint8_t dc) {
    switch (dc & 0x0F) {
        case DC_NONE:     return "нет данных";
        case DC_INT8:     return "целое 8 бит";
        case DC_INT16:    return "целое 16 бит";
        case DC_INT24:    return "целое 24 бита";
        case DC_INT32:    return "целое 32 бита";
        case DC_REAL32:   return "float 32 бита";
        case DC_INT48:    return "целое 48 бит";
        case DC_INT64:    return "целое 64 бита";
        case DC_SELECT:   return "выбор для чтения";
        case DC_BCD2:     return "BCD 2 цифры";
        case DC_BCD4:     return "BCD 4 цифры";
        case DC_BCD6:     return "BCD 6 цифр";
        case DC_BCD8:     return "BCD 8 цифр";
        case DC_VARIABLE: return "переменная длина";
        case DC_BCD12:    return "BCD 12 цифр";
        default:          return "особый";
    }
}

bool dataCodeIsBcd(uint8_t dc) {
    dc &= 0x0F;
    return dc == DC_BCD2 || dc == DC_BCD4 || dc == DC_BCD6 || dc == DC_BCD8 || dc == DC_BCD12;
}

bool dataCodeIsInt(uint8_t dc) {
    dc &= 0x0F;
    return (dc >= DC_INT8 && dc <= DC_INT32) || dc == DC_INT48 || dc == DC_INT64;
}

const char* functionName(uint8_t fn) {
    switch (fn & 3) {
        case FN_INST:  return "текущее";
        case FN_MAX:   return "максимум";
        case FN_MIN:   return "минимум";
        default:       return "при ошибке";
    }
}

// ============================================================ VIF ==========
namespace {

const char* durationUnit(uint8_t nn) {
    static const char* u[4] = {"с", "мин", "ч", "сут"};
    return u[nn & 3];
}

VifInfo num(const char* q, const char* u, int e) {
    VifInfo v;
    v.kind = VK_NUMBER;
    v.quantity = q;
    v.unit = u;
    v.exp10 = e;
    return v;
}

}  // namespace

// Показываемое = число × 10^exp10. Для каждой группы: множитель стандарта
// (например, 10^(n-3) Вт·ч) плюс перевод в показываемую единицу (Вт·ч → кВт·ч,
// ещё -3).
VifInfo vifInfo(uint8_t vif) {
    vif &= 0x7F;
    const int n  = vif & 0x07;     // три младших бита
    const int nn = vif & 0x03;     // два младших бита

    if (vif <= 0x07) return num("Энергия", "кВт·ч", n - 3 - 3);
    if (vif <= 0x0F) return num("Энергия", "ГДж", n - 9);
    if (vif <= 0x17) return num("Объём", "м³", n - 6);
    if (vif <= 0x1F) return num("Масса", "т", n - 3 - 3);
    if (vif <= 0x27) {
        VifInfo v;
        v.kind = VK_DURATION;
        v.quantity = (vif <= 0x23) ? "Время включения" : "Время работы";
        v.unit = durationUnit(uint8_t(nn));
        return v;
    }
    if (vif <= 0x2F) return num("Мощность", "кВт", n - 3 - 3);
    if (vif <= 0x37) return num("Мощность", "ГДж/ч", n - 9);
    if (vif <= 0x3F) return num("Расход", "м³/ч", n - 6);
    if (vif <= 0x47) return num("Расход", "м³/мин", n - 7);
    if (vif <= 0x4F) return num("Расход", "м³/с", n - 9);
    if (vif <= 0x57) return num("Массовый расход", "т/ч", n - 3 - 3);
    if (vif <= 0x5B) return num("Температура подачи", "°C", nn - 3);
    if (vif <= 0x5F) return num("Температура обратки", "°C", nn - 3);
    if (vif <= 0x63) return num("Разность температур", "K", nn - 3);
    if (vif <= 0x67) return num("Наружная температура", "°C", nn - 3);
    if (vif <= 0x6B) return num("Давление", "бар", nn - 3);

    VifInfo v;
    switch (vif) {
        case VIF_DATE:     v.kind = VK_DATE;     v.quantity = "Дата"; return v;
        case VIF_DATETIME: v.kind = VK_DATETIME; v.quantity = "Дата и время"; return v;
        case 0x6E: v.kind = VK_PLAIN; v.quantity = "Единицы РКО"; v.unit = "ед."; return v;
        case VIF_FABRICATION: v.kind = VK_PLAIN; v.quantity = "Заводской номер"; return v;
        case VIF_ENH_ID:      v.kind = VK_PLAIN; v.quantity = "Идентификация"; return v;
        case VIF_BUS_ADDRESS: v.kind = VK_PLAIN; v.quantity = "Адрес на шине"; return v;
        default: break;
    }
    if (vif >= 0x70 && vif <= 0x77) {
        v.kind = VK_DURATION;
        v.quantity = (vif <= 0x73) ? "Период усреднения" : "Давность значения";
        v.unit = durationUnit(uint8_t(nn));
        return v;
    }
    v.kind = VK_UNKNOWN;
    switch (vif) {
        case VIF_PLAIN_TEXT: v.quantity = "Величина с единицей текстом"; break;
        case VIF_EXT_FB:     v.quantity = "Расширение FB"; break;
        case VIF_EXT_FD:     v.quantity = "Расширение FD"; break;
        case VIF_ANY:        v.quantity = "Любая величина"; break;
        case VIF_MFR:        v.quantity = "Код изготовителя"; break;
        default:             v.quantity = "Зарезервировано"; break;
    }
    return v;
}

namespace {

std::string pow10Text(int e) {
    if (e >= 0) {
        std::string s = "1";
        for (int i = 0; i < e; ++i) s += '0';
        return s;
    }
    std::string s = "0.";
    for (int i = 1; i < -e; ++i) s += '0';
    return s + "1";
}

}  // namespace

std::string vifResolution(uint8_t vif) {
    const VifInfo v = vifInfo(vif);
    if (v.kind == VK_DURATION) return std::string("1 ") + v.unit;
    if (v.kind != VK_NUMBER)   return "";
    return pow10Text(v.exp10) + " " + v.unit;
}

const std::vector<VifChoice>& vifChoices() {
    static const std::vector<VifChoice> list = {
        {0x03, "Энергия, шаг 1 Вт·ч"},
        {0x04, "Энергия, шаг 10 Вт·ч"},
        {0x05, "Энергия, шаг 100 Вт·ч"},
        {0x06, "Энергия, шаг 1 кВт·ч"},
        {0x07, "Энергия, шаг 10 кВт·ч"},
        {0x0E, "Энергия, шаг 1 МДж"},
        {0x0F, "Энергия, шаг 10 МДж"},
        {0x13, "Объём, шаг 1 л"},
        {0x14, "Объём, шаг 10 л"},
        {0x15, "Объём, шаг 100 л"},
        {0x16, "Объём, шаг 1 м³"},
        {0x1B, "Масса, шаг 1 кг"},
        {0x1E, "Масса, шаг 1 т"},
        {0x22, "Время включения, ч"},
        {0x23, "Время включения, сут"},
        {0x26, "Время работы, ч"},
        {0x27, "Время работы, сут"},
        {0x2B, "Мощность, шаг 1 Вт"},
        {0x2C, "Мощность, шаг 10 Вт"},
        {0x2D, "Мощность, шаг 100 Вт"},
        {0x2E, "Мощность, шаг 1 кВт"},
        {0x3B, "Расход, шаг 1 л/ч"},
        {0x3C, "Расход, шаг 10 л/ч"},
        {0x3E, "Расход, шаг 1 м³/ч"},
        {0x53, "Массовый расход, шаг 1 кг/ч"},
        {0x58, "Температура подачи, шаг 0.001 °C"},
        {0x59, "Температура подачи, шаг 0.01 °C"},
        {0x5A, "Температура подачи, шаг 0.1 °C"},
        {0x5B, "Температура подачи, шаг 1 °C"},
        {0x5C, "Температура обратки, шаг 0.001 °C"},
        {0x5D, "Температура обратки, шаг 0.01 °C"},
        {0x5E, "Температура обратки, шаг 0.1 °C"},
        {0x5F, "Температура обратки, шаг 1 °C"},
        {0x60, "Разность температур, шаг 0.001 K"},
        {0x61, "Разность температур, шаг 0.01 K"},
        {0x62, "Разность температур, шаг 0.1 K"},
        {0x65, "Наружная температура, шаг 0.01 °C"},
        {0x66, "Наружная температура, шаг 0.1 °C"},
        {0x68, "Давление, шаг 0.001 бар"},
        {0x69, "Давление, шаг 0.01 бар"},
        {0x6A, "Давление, шаг 0.1 бар"},
        {0x6C, "Дата (тип G)"},
        {0x6D, "Дата и время (тип F)"},
        {0x6E, "Единицы РКО"},
        {0x74, "Давность значения, с"},
        {0x78, "Заводской номер"},
        {0x7A, "Адрес на шине"},
    };
    return list;
}

// ============================================================ Время ========
bool decodeTypeG(const uint8_t* p, DateTime& t) {
    t.day   = p[0] & 0x1F;
    t.month = p[1] & 0x0F;
    const int yy = ((p[0] >> 5) & 0x07) | (((p[1] >> 4) & 0x0F) << 3);
    t.year   = (yy < 81 ? 2000 : 1900) + yy;
    t.hour   = 0;
    t.minute = 0;
    t.invalid = false;
    t.summer  = false;
    return t.day >= 1 && t.day <= 31 && t.month >= 1 && t.month <= 12;
}

bool decodeTypeF(const uint8_t* p, DateTime& t) {
    t.minute  = p[0] & 0x3F;
    t.invalid = (p[0] & 0x80) != 0;
    t.hour    = p[1] & 0x1F;
    t.summer  = (p[1] & 0x80) != 0;
    const int hy = (p[1] >> 5) & 0x03;
    t.day   = p[2] & 0x1F;
    t.month = p[3] & 0x0F;
    const int yy = ((p[2] >> 5) & 0x07) | (((p[3] >> 4) & 0x0F) << 3);
    // Сотни лет: старые приборы оставляют эти биты нулевыми и имеют в виду
    // XXI век для малых лет; новые ставят их явно. Понимаем оба варианта.
    t.year = hy ? (1900 + 100 * hy + yy) : ((yy < 81 ? 2000 : 1900) + yy);
    return t.minute <= 59 && t.hour <= 23 && t.day >= 1 && t.day <= 31 &&
           t.month >= 1 && t.month <= 12;
}

void encodeTypeG(const DateTime& t, uint8_t out[2]) {
    const int yy = t.year % 100;
    out[0] = uint8_t((t.day & 0x1F) | ((yy & 0x07) << 5));
    out[1] = uint8_t((t.month & 0x0F) | (((yy >> 3) & 0x0F) << 4));
}

void encodeTypeF(const DateTime& t, uint8_t out[4]) {
    const int yy = t.year % 100;
    out[0] = uint8_t((t.minute & 0x3F) | (t.invalid ? 0x80 : 0));
    // Биты сотен лет оставлены нулевыми — так пишут почти все приборы, и так
    // их поймёт и старый, и новый разборщик.
    out[1] = uint8_t((t.hour & 0x1F) | (t.summer ? 0x80 : 0));
    out[2] = uint8_t((t.day & 0x1F) | ((yy & 0x07) << 5));
    out[3] = uint8_t((t.month & 0x0F) | (((yy >> 3) & 0x0F) << 4));
}

DateTime dateTimeFromUnix(int64_t unixSec) {
    const time_t tt = time_t(unixSec);
    struct tm tm;
    std::memset(&tm, 0, sizeof(tm));
#ifdef _WIN32
    localtime_s(&tm, &tt);
#else
    localtime_r(&tt, &tm);
#endif
    DateTime d;
    d.year   = tm.tm_year + 1900;
    d.month  = tm.tm_mon + 1;
    d.day    = tm.tm_mday;
    d.hour   = tm.tm_hour;
    d.minute = tm.tm_min;
    d.summer = tm.tm_isdst > 0;
    return d;
}

int64_t dateTimeToUnix(const DateTime& d) {
    struct tm tm;
    std::memset(&tm, 0, sizeof(tm));
    tm.tm_year = d.year - 1900;
    tm.tm_mon  = d.month - 1;
    tm.tm_mday = d.day;
    tm.tm_hour = d.hour;
    tm.tm_min  = d.minute;
    tm.tm_isdst = -1;
    return int64_t(mktime(&tm));
}

std::string dateTimeText(const DateTime& t, bool withTime) {
    char b[48];
    if (withTime)
        std::snprintf(b, sizeof(b), "%04d-%02d-%02d %02d:%02d%s", t.year, t.month, t.day,
                      t.hour, t.minute, t.invalid ? " (недостоверно)" : "");
    else
        std::snprintf(b, sizeof(b), "%04d-%02d-%02d", t.year, t.month, t.day);
    return b;
}

// ============================================================ Числа ========
bool decodeNumber(uint8_t dc, const std::vector<uint8_t>& d, double& raw) {
    dc &= 0x0F;
    const int len = dataCodeLen(dc);
    if (len <= 0 || d.size() < size_t(len)) return false;

    if (dc == DC_REAL32) {
        uint32_t u = uint32_t(d[0]) | (uint32_t(d[1]) << 8) | (uint32_t(d[2]) << 16) |
                     (uint32_t(d[3]) << 24);
        float f;
        std::memcpy(&f, &u, 4);
        raw = double(f);
        return true;
    }
    if (dataCodeIsInt(dc)) {
        uint64_t u = 0;
        for (int i = len; i-- > 0;) u = (u << 8) | d[size_t(i)];
        // Знак: целые M-Bus — дополнительный код своей длины.
        const int bits = len * 8;
        int64_t s;
        if (bits < 64 && (u >> (bits - 1)) & 1) s = int64_t(u | (~uint64_t(0) << bits));
        else                                     s = int64_t(u);
        raw = double(s);
        return true;
    }
    if (dataCodeIsBcd(dc)) {
        // Отрицательное BCD: старшая тетрада старшего октета равна F. Так
        // приборы передают отрицательные температуры; читаем это, а сами
        // так не пишем — для знака есть целые.
        std::vector<uint8_t> c(d.begin(), d.begin() + len);
        bool neg = false;
        if ((c[size_t(len - 1)] >> 4) == 0x0F) { neg = true; c[size_t(len - 1)] &= 0x0F; }
        bool ok = false;
        const uint64_t v = bcdDecode(c.data(), size_t(len), ok);
        if (!ok) return false;
        raw = neg ? -double(v) : double(v);
        return true;
    }
    return false;
}

bool encodeNumber(uint8_t dc, double raw, std::vector<uint8_t>& d, std::string& err) {
    dc &= 0x0F;
    const int len = dataCodeLen(dc);
    d.clear();
    if (!std::isfinite(raw)) { err = "значение не число"; return false; }

    if (dc == DC_REAL32) {
        const float f = float(raw);
        uint32_t u;
        std::memcpy(&u, &f, 4);
        for (int i = 0; i < 4; ++i) d.push_back(uint8_t(u >> (8 * i)));
        return true;
    }
    if (dataCodeIsInt(dc)) {
        const double r = std::round(raw);
        const int bits = len * 8;
        const double lim = std::ldexp(1.0, bits - 1);
        if (r < -lim || r > lim - 1) {
            err = std::string("значение не влезает в ") + dataCodeName(dc);
            return false;
        }
        const uint64_t u = uint64_t(int64_t(r));
        for (int i = 0; i < len; ++i) d.push_back(uint8_t(u >> (8 * i)));
        return true;
    }
    if (dataCodeIsBcd(dc)) {
        const double r = std::round(raw);
        if (r < 0) { err = "отрицательное значение в BCD не кодируется — выберите целое"; return false; }
        const double lim = std::pow(10.0, len * 2);
        if (r >= lim) {
            err = std::string("значение не влезает в ") + dataCodeName(dc);
            return false;
        }
        d.resize(size_t(len));
        bcdEncode(uint64_t(r), d.data(), size_t(len));
        return true;
    }
    err = std::string("кодировка «") + dataCodeName(dc) + "» числа не несёт";
    return false;
}

// ============================================================ Записи =======
bool sameKey(const Record& a, const Record& b) {
    return a.vif == b.vif && a.vife == b.vife && a.function == b.function &&
           a.storage == b.storage && a.tariff == b.tariff && a.subunit == b.subunit;
}

namespace {

// Расшифровать данные записи по VIF и коду данных.
void decodeValue(Record& r) {
    r.kind = Record::V_NONE;
    const uint8_t dc = r.dataCode & 0x0F;
    if (dc == DC_NONE || dc == DC_SELECT) return;

    const VifInfo vi = vifInfo(r.vif);
    if (vi.kind == VK_DATE && dc == DC_INT16 && r.data.size() >= 2) {
        if (decodeTypeG(r.data.data(), r.time)) { r.kind = Record::V_DATE; return; }
    }
    if (vi.kind == VK_DATETIME && dc == DC_INT32 && r.data.size() >= 4) {
        if (decodeTypeF(r.data.data(), r.time)) { r.kind = Record::V_DATETIME; return; }
    }
    if (dc == DC_VARIABLE) {
        // Строка: байты как пришли. Остальные виды переменной длины
        // показываются шестнадцатерично — их раскладку мы не сверяли.
        if (!r.text.empty()) { r.kind = Record::V_TEXT; return; }
        r.kind = Record::V_RAW;
        return;
    }
    double raw = 0;
    if (decodeNumber(dc, r.data, raw)) {
        r.number = raw;
        r.kind = Record::V_NUMBER;
        return;
    }
    r.kind = Record::V_RAW;
}

}  // namespace

bool parseRecords(const uint8_t* p, size_t n, std::vector<Record>& out, bool& more,
                  std::vector<uint8_t>& mfr, std::string& err) {
    more = false;
    size_t i = 0;
    while (i < n) {
        const uint8_t dif = p[i++];

        if ((dif & 0x0F) == 0x0F) {
            if (dif == DIF_MFR_DATA || dif == DIF_MORE_FOLLOWS) {
                more = (dif == DIF_MORE_FOLLOWS);
                mfr.assign(p + i, p + n);
                return true;
            }
            if (dif == DIF_IDLE_FILLER || dif == DIF_GLOBAL_READOUT) continue;
            char b[64];
            std::snprintf(b, sizeof(b), "особый DIF %02Xh не поддержан", dif);
            err = b;
            return false;
        }

        Record r;
        r.dataCode = uint8_t(dif & 0x0F);
        r.function = uint8_t((dif >> 4) & 0x03);
        r.storage  = (dif >> 6) & 0x01;
        bool ext = (dif & 0x80) != 0;
        int k = 0;
        while (ext) {
            if (i >= n) { err = "запись оборвана на DIFE"; return false; }
            if (k >= 10) { err = "больше 10 DIFE"; return false; }
            const uint8_t dife = p[i++];
            // Десять DIFE дают номер архива в 41 бит, а поле записи — 32 бита.
            // Сдвиг на 32 и больше не определён (на x86 он заворачивается и
            // портит младшие биты номера), поэтому старшие DIFE, которым в
            // поле нет места, пропускаем: у настоящих счётчиков их не бывает.
            if (1 + 4 * k < 32) r.storage |= uint32_t(dife & 0x0F) << (1 + 4 * k);
            if (2 * k < 16)     r.tariff  |= uint16_t(((dife >> 4) & 0x03) << (2 * k));
            if (k < 16)         r.subunit |= uint16_t(((dife >> 6) & 0x01) << k);
            ext = (dife & 0x80) != 0;
            ++k;
        }

        // VIF
        if (r.dataCode != DC_SPECIAL) {
            if (i >= n) { err = "запись оборвана перед VIF"; return false; }
            const uint8_t vif = p[i++];
            r.vif = uint8_t(vif & 0x7F);
            bool vext = (vif & 0x80) != 0;
            if (r.vif == VIF_PLAIN_TEXT) {
                if (i >= n) { err = "нет длины текстовой единицы"; return false; }
                const size_t len = p[i++];
                if (i + len > n) { err = "текстовая единица длиннее кадра"; return false; }
                r.plainUnit.assign(reinterpret_cast<const char*>(p + i), len);
                i += len;
            }
            int vk = 0;
            while (vext) {
                if (i >= n) { err = "запись оборвана на VIFE"; return false; }
                if (vk >= 10) { err = "больше 10 VIFE"; return false; }
                const uint8_t vife = p[i++];
                r.vife.push_back(vife);
                vext = (vife & 0x80) != 0;
                ++vk;
            }
            if ((r.vif == VIF_EXT_FB || r.vif == VIF_EXT_FD) && r.vife.empty()) {
                err = "таблица расширения VIF без кода величины";
                return false;
            }
        }

        // Данные
        int len = dataCodeLen(r.dataCode);
        if (r.dataCode == DC_VARIABLE) {
            if (i >= n) { err = "нет длины данных переменной длины"; return false; }
            const uint8_t lvar = p[i++];
            if (lvar <= 0xBF) {
                len = lvar;
                if (i + size_t(len) > n) { err = "строка длиннее кадра"; return false; }
                r.text.assign(reinterpret_cast<const char*>(p + i), size_t(len));
            } else if (lvar >= 0xC0 && lvar <= 0xEF) {
                len = lvar & 0x0F;
            } else {
                char b[64];
                std::snprintf(b, sizeof(b), "длина LVAR %02Xh не поддержана", lvar);
                err = b;
                return false;
            }
        }
        if (len < 0) len = 0;
        if (i + size_t(len) > n) { err = "данные записи длиннее кадра"; return false; }
        r.data.assign(p + i, p + i + len);
        i += size_t(len);

        decodeValue(r);
        out.push_back(std::move(r));
    }
    return true;
}

bool parseResponse(uint8_t ci, const uint8_t* p, size_t n, Telegram& t, std::string& err) {
    t = Telegram();
    t.ci = ci;
    if (ci != CI_RSP_VARIABLE) {
        char b[96];
        std::snprintf(b, sizeof(b), "CI %02Xh (%s) не поддержан", ci, ciName(ci));
        err = b;
        return false;
    }
    if (!parseHeader(p, n, t.header, err)) return false;
    return parseRecords(p + kHeaderLen, n - kHeaderLen, t.records, t.moreFollows, t.mfrData,
                        err);
}

bool encodeRecord(const Record& r, std::vector<uint8_t>& out, std::string& err) {
    // DIF и DIFE: сколько расширений нужно, чтобы уместить номер хранения,
    // тариф и подъединицу.
    uint32_t st  = r.storage >> 1;
    uint32_t tar = r.tariff;
    uint32_t sub = r.subunit;
    int need = 0;
    while (st || tar || sub) {
        ++need;
        st >>= 4; tar >>= 2; sub >>= 1;
        if (need > 10) { err = "номер хранения, тариф или подъединица слишком велики"; return false; }
    }
    uint8_t dif = uint8_t((r.dataCode & 0x0F) | ((r.function & 3) << 4) |
                          ((r.storage & 1) << 6) | (need ? 0x80 : 0));
    out.push_back(dif);
    st = r.storage >> 1; tar = r.tariff; sub = r.subunit;
    for (int k = 0; k < need; ++k) {
        uint8_t e = uint8_t((st & 0x0F) | ((tar & 3) << 4) | ((sub & 1) << 6));
        if (k + 1 < need) e |= 0x80;
        out.push_back(e);
        st >>= 4; tar >>= 2; sub >>= 1;
    }

    // VIF и VIFE
    out.push_back(uint8_t((r.vif & 0x7F) | (r.vife.empty() ? 0 : 0x80)));
    if ((r.vif & 0x7F) == VIF_PLAIN_TEXT) {
        if (r.plainUnit.size() > 0xFF) { err = "текстовая единица длиннее 255"; return false; }
        out.push_back(uint8_t(r.plainUnit.size()));
        out.insert(out.end(), r.plainUnit.begin(), r.plainUnit.end());
    }
    for (size_t k = 0; k < r.vife.size(); ++k) {
        uint8_t e = uint8_t(r.vife[k] & 0x7F);
        if (k + 1 < r.vife.size()) e |= 0x80;
        out.push_back(e);
    }

    // Данные
    const uint8_t dc = r.dataCode & 0x0F;
    if (dc == DC_VARIABLE) {
        if (r.text.size() > 0xBF) { err = "строка длиннее 191 символа"; return false; }
        out.push_back(uint8_t(r.text.size()));
        out.insert(out.end(), r.text.begin(), r.text.end());
        return true;
    }
    const int len = dataCodeLen(dc);
    if (int(r.data.size()) != len) { err = "длина данных не совпадает с DIF"; return false; }
    out.insert(out.end(), r.data.begin(), r.data.end());
    return true;
}

// ============================================================ Текст ========
namespace {

std::string fmtNumber(double v, int decimals) {
    char b[64];
    if (decimals < 0) decimals = 0;
    if (decimals > 9) decimals = 9;
    std::snprintf(b, sizeof(b), "%.*f", decimals, v);
    return b;
}

std::string hexBytes(const std::vector<uint8_t>& d) {
    std::string s;
    char b[4];
    for (size_t i = 0; i < d.size(); ++i) {
        std::snprintf(b, sizeof(b), i ? " %02X" : "%02X", d[i]);
        s += b;
    }
    return s;
}

}  // namespace

double recordValue(const Record& r) {
    const VifInfo vi = vifInfo(r.vif);
    if (vi.kind == VK_NUMBER) return r.number * std::pow(10.0, vi.exp10);
    return r.number;
}

std::string recordValueText(const Record& r) {
    switch (r.kind) {
        case Record::V_DATE:     return dateTimeText(r.time, false);
        case Record::V_DATETIME: return dateTimeText(r.time, true);
        case Record::V_TEXT:     return "«" + r.text + "»";
        case Record::V_RAW:      return r.data.empty() ? std::string("—") : hexBytes(r.data);
        case Record::V_NONE:     return "—";
        default: break;
    }
    const VifInfo vi = vifInfo(r.vif);
    if ((r.dataCode & 0x0F) == DC_REAL32) {
        char b[48];
        std::snprintf(b, sizeof(b), "%g", recordValue(r));
        return b;
    }
    if (vi.kind == VK_NUMBER) return fmtNumber(recordValue(r), -vi.exp10);
    return fmtNumber(r.number, 0);
}

std::string recordName(const Record& r) {
    const VifInfo vi = vifInfo(r.vif);
    std::string s = vi.quantity;
    char b[48];
    if (r.vif == VIF_EXT_FB || r.vif == VIF_EXT_FD) {
        std::snprintf(b, sizeof(b), " %02Xh", r.vife.empty() ? 0 : (r.vife[0] & 0x7F));
        s += b;
    } else if (vi.kind == VK_UNKNOWN && r.vif != VIF_PLAIN_TEXT) {
        std::snprintf(b, sizeof(b), " (VIF %02Xh)", r.vif);
        s += b;
    }
    if (r.vif == VIF_PLAIN_TEXT && !r.plainUnit.empty()) s += ", " + r.plainUnit;
    else if (vi.unit && *vi.unit) s += std::string(", ") + vi.unit;
    if (!r.vife.empty() && r.vif != VIF_EXT_FB && r.vif != VIF_EXT_FD) s += " (+VIFE)";
    return s;
}

std::string recordAttrs(const Record& r) {
    std::string s;
    char b[48];
    auto add = [&](const std::string& t) {
        if (!s.empty()) s += ", ";
        s += t;
    };
    if (r.storage) { std::snprintf(b, sizeof(b), "архив %u", unsigned(r.storage)); add(b); }
    if (r.tariff)  { std::snprintf(b, sizeof(b), "тариф %u", unsigned(r.tariff)); add(b); }
    if (r.subunit) { std::snprintf(b, sizeof(b), "подъединица %u", unsigned(r.subunit)); add(b); }
    if (r.function) add(functionName(r.function));
    return s;
}

std::string telegramText(const Telegram& t) {
    char b[160];
    std::snprintf(b, sizeof(b), "№ %08u, %s, в.%u, %s, доступ %u, состояние %02Xh",
                  unsigned(t.header.id), manDecode(t.header.man).c_str(),
                  unsigned(t.header.version), mediumName(t.header.medium),
                  unsigned(t.header.access), unsigned(t.header.status));
    std::string s = b;
    std::snprintf(b, sizeof(b), "; записей %u", unsigned(t.records.size()));
    s += b;
    // Отметку продолжения — в начало: длинная расшифровка в мониторе
    // обрезается, а это самое важное, что есть в хвосте телеграммы.
    if (t.moreFollows) s += ", будет ещё телеграмма";
    size_t shown = 0;
    for (const Record& r : t.records) {
        if (shown == 6) { s += "; …"; break; }
        s += (shown ? "; " : ": ");
        s += recordName(r) + " = " + recordValueText(r);
        const std::string a = recordAttrs(r);
        if (!a.empty()) s += " [" + a + "]";
        ++shown;
    }
    if (!t.mfrData.empty()) {
        std::snprintf(b, sizeof(b), "; данных изготовителя %u октетов",
                      unsigned(t.mfrData.size()));
        s += b;
    }
    return s;
}

}  // namespace mbus
}  // namespace mb
