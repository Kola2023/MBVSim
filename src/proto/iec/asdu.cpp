#include "asdu.h"

#include <cmath>
#include <cstdio>
#include <cstring>
#include <ctime>

namespace mb {
namespace iec {

// =============================================================== Типы ========
const char* typeName(uint8_t t) {
    switch (t) {
        case M_SP_NA_1: return "M_SP_NA_1 одноэлементная";
        case M_DP_NA_1: return "M_DP_NA_1 двухэлементная";
        case M_ST_NA_1: return "M_ST_NA_1 положение отпайки";
        case M_ME_NA_1: return "M_ME_NA_1 измерение, норм.";
        case M_ME_NB_1: return "M_ME_NB_1 измерение, масшт.";
        case M_ME_NC_1: return "M_ME_NC_1 измерение, float";
        case M_SP_TB_1: return "M_SP_TB_1 одноэлементная + время";
        case M_DP_TB_1: return "M_DP_TB_1 двухэлементная + время";
        case M_ST_TB_1: return "M_ST_TB_1 отпайка + время";
        case M_ME_TD_1: return "M_ME_TD_1 измерение норм. + время";
        case M_ME_TE_1: return "M_ME_TE_1 измерение масшт. + время";
        case M_ME_TF_1: return "M_ME_TF_1 измерение float + время";
        case M_EI_NA_1: return "M_EI_NA_1 окончание инициализации";
        case C_SC_NA_1: return "C_SC_NA_1 команда однопозиционная";
        case C_DC_NA_1: return "C_DC_NA_1 команда двухпозиционная";
        case C_RC_NA_1: return "C_RC_NA_1 команда пошаговая";
        case C_SE_NA_1: return "C_SE_NA_1 уставка, норм.";
        case C_SE_NB_1: return "C_SE_NB_1 уставка, масшт.";
        case C_SE_NC_1: return "C_SE_NC_1 уставка, float";
        case C_SC_TA_1: return "C_SC_TA_1 команда однопоз. + время";
        case C_DC_TA_1: return "C_DC_TA_1 команда двухпоз. + время";
        case C_RC_TA_1: return "C_RC_TA_1 команда пошаговая + время";
        case C_SE_TA_1: return "C_SE_TA_1 уставка норм. + время";
        case C_SE_TB_1: return "C_SE_TB_1 уставка масшт. + время";
        case C_SE_TC_1: return "C_SE_TC_1 уставка float + время";
        case C_IC_NA_1: return "C_IC_NA_1 общий опрос";
        case C_CI_NA_1: return "C_CI_NA_1 опрос счётчиков";
        case C_RD_NA_1: return "C_RD_NA_1 чтение";
        case C_CS_NA_1: return "C_CS_NA_1 синхронизация времени";
        case C_TS_NA_1: return "C_TS_NA_1 тестовая команда";
        case C_RP_NA_1: return "C_RP_NA_1 сброс процесса";
        default:        return "неизвестный тип";
    }
}

int elementSize(uint8_t t) {
    switch (t) {
        case M_SP_NA_1: return 1;      // SIQ
        case M_DP_NA_1: return 1;      // DIQ
        case M_ST_NA_1: return 2;      // VTI + QDS
        case M_ME_NA_1: return 3;      // NVA + QDS
        case M_ME_NB_1: return 3;      // SVA + QDS
        case M_ME_NC_1: return 5;      // IEEE 754 + QDS
        case M_SP_TB_1: return 1 + 7;
        case M_DP_TB_1: return 1 + 7;
        case M_ST_TB_1: return 2 + 7;
        case M_ME_TD_1: return 3 + 7;
        case M_ME_TE_1: return 3 + 7;
        case M_ME_TF_1: return 5 + 7;
        case M_EI_NA_1: return 1;      // COI
        case C_SC_NA_1: return 1;      // SCO
        case C_DC_NA_1: return 1;      // DCO
        case C_RC_NA_1: return 1;      // RCO
        case C_SE_NA_1: return 3;      // NVA + QOS
        case C_SE_NB_1: return 3;      // SVA + QOS
        case C_SE_NC_1: return 5;      // float + QOS
        case C_SC_TA_1: return 1 + 7;
        case C_DC_TA_1: return 1 + 7;
        case C_RC_TA_1: return 1 + 7;
        case C_SE_TA_1: return 3 + 7;
        case C_SE_TB_1: return 3 + 7;
        case C_SE_TC_1: return 5 + 7;
        case C_IC_NA_1: return 1;      // QOI
        case C_CI_NA_1: return 1;      // QCC
        case C_RD_NA_1: return 0;      // адрес и всё
        case C_CS_NA_1: return 7;      // CP56Time2a
        case C_TS_NA_1: return 2;      // FBP
        case C_RP_NA_1: return 1;      // QRP
        default:        return -1;     // тип неизвестен
    }
}

bool typeHasTime(uint8_t t) {
    switch (t) {
        case M_SP_TB_1: case M_DP_TB_1: case M_ST_TB_1:
        case M_ME_TD_1: case M_ME_TE_1: case M_ME_TF_1:
        case C_SC_TA_1: case C_DC_TA_1: case C_RC_TA_1:
        case C_SE_TA_1: case C_SE_TB_1: case C_SE_TC_1:
        case C_CS_NA_1:
            return true;
        default:
            return false;
    }
}

bool typeIsCommand(uint8_t t) { return t >= 45 && t <= 127; }

const char* causeName(uint8_t c) {
    switch (c) {
        case COT_PERIODIC:     return "периодически";
        case COT_BACKGROUND:   return "фоновый опрос";
        case COT_SPONTANEOUS:  return "спорадически";
        case COT_INITIALIZED:  return "инициализация";
        case COT_REQUEST:      return "запрошено";
        case COT_ACTIVATION:   return "активация";
        case COT_ACT_CON:      return "подтверждение активации";
        case COT_DEACTIVATION: return "деактивация";
        case COT_DEACT_CON:    return "подтверждение деактивации";
        case COT_ACT_TERM:     return "завершение активации";
        case COT_RETREM:       return "возврат, дистанционная команда";
        case COT_RETLOC:       return "возврат, местная команда";
        case COT_FILE:         return "передача файла";
        case COT_REQCOGEN:     return "ответ на опрос счётчиков";
        case COT_UNKNOWN_TYPE: return "неизвестный тип";
        case COT_UNKNOWN_COT:  return "неизвестная причина";
        case COT_UNKNOWN_CA:   return "неизвестный общий адрес";
        case COT_UNKNOWN_IOA:  return "неизвестный адрес объекта";
        default: break;
    }
    if (c == COT_INTROGEN) return "ответ на общий опрос";
    if (c > COT_INTROGEN && c <= 36) return "ответ на опрос группы";
    return "причина не описана";
}

// ============================================================ Качество =======
std::string qualityText(uint8_t q) {
    if (!(q & (QB_OV | QB_BL | QB_SB | QB_NT | QB_IV))) return "достоверно";
    std::string s;
    auto add = [&s](const char* t) { if (!s.empty()) s += ", "; s += t; };
    if (q & QB_IV) add("недостоверно");
    if (q & QB_NT) add("не актуально");
    if (q & QB_SB) add("замещено");
    if (q & QB_BL) add("блокировано");
    if (q & QB_OV) add("переполнение");
    return s;
}

TagQuality toTagQuality(uint8_t q) {
    // IV и NT говорят прямо: верить нельзя. SB — значение поставил человек, это
    // не отказ, но и не измерение. OV и BL — значение есть, но с оговоркой.
    if (q & (QB_IV | QB_NT)) return TagQuality::bad(QR_DEVICE_FLAG);
    if (q & QB_SB)           return TagQuality::uncertain(QR_SUBSTITUTED);
    if (q & (QB_OV | QB_BL)) return TagQuality::uncertain(QR_DEVICE_FLAG);
    return TagQuality::ok();
}

// ======================================================== Метка времени ======
void Time56::encode(uint8_t out[7]) const {
    out[0] = uint8_t(ms & 0xFF);
    out[1] = uint8_t(ms >> 8);
    out[2] = uint8_t((minute & 0x3F) | (invalid ? 0x80 : 0));
    out[3] = uint8_t((hour & 0x1F) | (summer ? 0x80 : 0));
    out[4] = uint8_t((day & 0x1F) | uint8_t((dayOfWeek & 0x07) << 5));
    out[5] = uint8_t(month & 0x0F);
    out[6] = uint8_t(year & 0x7F);
}

Time56 Time56::decode(const uint8_t in[7]) {
    Time56 t;
    t.ms        = uint16_t(in[0] | (uint16_t(in[1]) << 8));
    t.minute    = in[2] & 0x3F;
    t.invalid   = (in[2] & 0x80) != 0;
    t.hour      = in[3] & 0x1F;
    t.summer    = (in[3] & 0x80) != 0;
    t.day       = in[4] & 0x1F;
    t.dayOfWeek = uint8_t((in[4] >> 5) & 0x07);
    t.month     = in[5] & 0x0F;
    t.year      = in[6] & 0x7F;
    t.valid     = true;
    return t;
}

// Перевод в секунды эпохи и обратно считаем сами. timegm есть не везде, а
// mktime смотрит на часовой пояс машины — в протоколе время передаётся как
// местное время станции, и подмешивать сюда пояс контейнера нельзя.
static int64_t daysFromCivil(int y, unsigned m, unsigned d) {
    y -= m <= 2;
    const int64_t era = (y >= 0 ? y : y - 399) / 400;
    const unsigned yoe = unsigned(y - era * 400);
    const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + int64_t(doe) - 719468;
}

static void civilFromDays(int64_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = unsigned(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t yy = int64_t(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp + (mp < 10 ? 3 : -9);
    y = int(yy + (m <= 2));
}

Time56 Time56::fromUnixMicros(uint64_t us) {
    Time56 t;
    const int64_t totalMs = int64_t(us / 1000);
    const int64_t days    = totalMs / 86400000 - (totalMs % 86400000 < 0 ? 1 : 0);
    int64_t rem           = totalMs - days * 86400000;
    int y = 1970; unsigned mo = 1, dd = 1;
    civilFromDays(days, y, mo, dd);
    t.hour   = uint8_t(rem / 3600000); rem %= 3600000;
    t.minute = uint8_t(rem / 60000);   rem %= 60000;
    t.ms     = uint16_t(rem);
    t.day    = uint8_t(dd);
    t.month  = uint8_t(mo);
    t.year   = uint8_t((y >= 2000 ? y - 2000 : 0) % 100);
    // День недели: 1 — понедельник, как в стандарте.
    const int64_t dow = ((days % 7) + 7 + 3) % 7;   // 1970-01-01 — четверг
    t.dayOfWeek = uint8_t(dow + 1);
    t.valid  = true;
    return t;
}

uint64_t Time56::toUnixMicros() const {
    if (!valid) return 0;
    const int64_t days = daysFromCivil(2000 + int(year), month ? month : 1, day ? day : 1);
    const int64_t msec = days * 86400000ll + int64_t(hour) * 3600000ll +
                         int64_t(minute) * 60000ll + int64_t(ms);
    return msec < 0 ? 0 : uint64_t(msec) * 1000ull;
}

std::string Time56::text() const {
    if (!valid) return "";
    char b[64];
    std::snprintf(b, sizeof(b), "%02u.%02u.%04u %02u:%02u:%02u.%03u%s",
                  unsigned(day), unsigned(month), unsigned(2000 + year),
                  unsigned(hour), unsigned(minute), unsigned(ms / 1000),
                  unsigned(ms % 1000), invalid ? " (метка недостоверна)" : "");
    return b;
}

// ============================================================ Значение =======
double Value::asDouble() const {
    switch (kind) {
        case V_NORMALIZED: return double(i) / 32768.0;
        case V_FLOAT:      return double(f);
        case V_NONE:       return 0.0;
        default:           return double(i);
    }
}

std::string Value::text() const {
    char b[64];
    switch (kind) {
        case V_SINGLE: return i ? "вкл" : "выкл";
        case V_DOUBLE:
            switch (i) {
                case 0: return "промежуточное";
                case 1: return "выкл";
                case 2: return "вкл";
                default: return "неопределённое";
            }
        case V_STEP:
            std::snprintf(b, sizeof(b), "%d%s", i, transient ? " (в движении)" : "");
            return b;
        case V_NORMALIZED:
            std::snprintf(b, sizeof(b), "%.5f", double(i) / 32768.0);
            return b;
        case V_SCALED:
            std::snprintf(b, sizeof(b), "%d", i);
            return b;
        case V_FLOAT:
            std::snprintf(b, sizeof(b), "%g", double(f));
            return b;
        default:
            return "—";
    }
}

// ============================================================== Разбор =======
namespace {

inline uint32_t getLe(const uint8_t* p, int n) {
    uint32_t v = 0;
    for (int i = 0; i < n; ++i) v |= uint32_t(p[i]) << (8 * i);
    return v;
}
inline void putLe(uint8_t* p, int n, uint32_t v) {
    for (int i = 0; i < n; ++i) p[i] = uint8_t((v >> (8 * i)) & 0xFF);
}

float floatFromLe(const uint8_t* p) {
    uint32_t u = getLe(p, 4);
    float f;
    std::memcpy(&f, &u, 4);
    return f;
}
void floatToLe(uint8_t* p, float f) {
    uint32_t u;
    std::memcpy(&u, &f, 4);
    putLe(p, 4, u);
}

// Разбор одного элемента без адреса. Возвращает, сколько байт съел, или -1.
int readElement(uint8_t type, const uint8_t* p, size_t n, Object& o) {
    const int need = elementSize(type);
    if (need < 0 || size_t(need) > n) return -1;
    const uint8_t* q = p;

    switch (type) {
        case M_SP_NA_1:
        case M_SP_TB_1:
            o.value.kind = Value::V_SINGLE;
            o.value.i    = (q[0] & 0x01) ? 1 : 0;
            o.quality    = uint8_t(q[0] & (QB_BL | QB_SB | QB_NT | QB_IV));
            q += 1;
            break;
        case M_DP_NA_1:
        case M_DP_TB_1:
            o.value.kind = Value::V_DOUBLE;
            o.value.i    = q[0] & 0x03;
            o.quality    = uint8_t(q[0] & (QB_BL | QB_SB | QB_NT | QB_IV));
            q += 1;
            break;
        case M_ST_NA_1:
        case M_ST_TB_1: {
            const uint8_t vti = q[0];
            int v = vti & 0x7F;
            if (v & 0x40) v -= 128;              // семибитное со знаком
            o.value.kind      = Value::V_STEP;
            o.value.i         = v;
            o.value.transient = (vti & 0x80) != 0;
            o.quality         = q[1];
            q += 2;
            break;
        }
        case M_ME_NA_1:
        case M_ME_TD_1:
            o.value.kind = Value::V_NORMALIZED;
            o.value.i    = int16_t(getLe(q, 2));
            o.quality    = q[2];
            q += 3;
            break;
        case M_ME_NB_1:
        case M_ME_TE_1:
            o.value.kind = Value::V_SCALED;
            o.value.i    = int16_t(getLe(q, 2));
            o.quality    = q[2];
            q += 3;
            break;
        case M_ME_NC_1:
        case M_ME_TF_1:
            o.value.kind = Value::V_FLOAT;
            o.value.f    = floatFromLe(q);
            o.quality    = q[4];
            q += 5;
            break;
        case M_EI_NA_1:
            o.qualifier = q[0];
            q += 1;
            break;

        // --- команды
        case C_SC_NA_1:
        case C_SC_TA_1:
            o.value.kind = Value::V_SINGLE;
            o.value.i    = (q[0] & 0x01) ? 1 : 0;
            o.qualifier  = uint8_t((q[0] >> 2) & 0x1F);
            o.select     = (q[0] & 0x80) != 0;
            q += 1;
            break;
        case C_DC_NA_1:
        case C_DC_TA_1:
            o.value.kind = Value::V_DOUBLE;
            o.value.i    = q[0] & 0x03;
            o.qualifier  = uint8_t((q[0] >> 2) & 0x1F);
            o.select     = (q[0] & 0x80) != 0;
            q += 1;
            break;
        case C_RC_NA_1:
        case C_RC_TA_1:
            o.value.kind = Value::V_STEP;
            o.value.i    = q[0] & 0x03;          // 1 — шаг вниз, 2 — вверх
            o.qualifier  = uint8_t((q[0] >> 2) & 0x1F);
            o.select     = (q[0] & 0x80) != 0;
            q += 1;
            break;
        case C_SE_NA_1:
        case C_SE_TA_1:
            o.value.kind = Value::V_NORMALIZED;
            o.value.i    = int16_t(getLe(q, 2));
            o.qualifier  = uint8_t(q[2] & 0x7F);
            o.select     = (q[2] & 0x80) != 0;
            q += 3;
            break;
        case C_SE_NB_1:
        case C_SE_TB_1:
            o.value.kind = Value::V_SCALED;
            o.value.i    = int16_t(getLe(q, 2));
            o.qualifier  = uint8_t(q[2] & 0x7F);
            o.select     = (q[2] & 0x80) != 0;
            q += 3;
            break;
        case C_SE_NC_1:
        case C_SE_TC_1:
            o.value.kind = Value::V_FLOAT;
            o.value.f    = floatFromLe(q);
            o.qualifier  = uint8_t(q[4] & 0x7F);
            o.select     = (q[4] & 0x80) != 0;
            q += 5;
            break;
        case C_IC_NA_1:
        case C_CI_NA_1:
        case C_RP_NA_1:
            o.qualifier = q[0];
            q += 1;
            break;
        case C_TS_NA_1:
            o.value.kind = Value::V_SCALED;
            o.value.i    = int16_t(getLe(q, 2));
            q += 2;
            break;
        case C_CS_NA_1:
            // Время у этого типа и есть значение — читается ниже общим кодом.
            break;
        case C_RD_NA_1:
            break;
        default:
            return -1;
    }

    if (typeHasTime(type)) {
        const size_t used = size_t(q - p);
        if (n - used < 7) return -1;
        o.time = Time56::decode(q);
        q += 7;
    }
    return int(q - p);
}

int writeElement(uint8_t type, const Object& o, uint8_t* p, size_t cap) {
    const int need = elementSize(type);
    if (need < 0 || size_t(need) > cap) return -1;
    uint8_t* q = p;

    auto qds = [&o]() { return uint8_t(o.quality & (QB_OV | QB_BL | QB_SB | QB_NT | QB_IV)); };

    switch (type) {
        case M_SP_NA_1:
        case M_SP_TB_1:
            q[0] = uint8_t((o.value.i ? 0x01 : 0x00) |
                           (o.quality & (QB_BL | QB_SB | QB_NT | QB_IV)));
            q += 1;
            break;
        case M_DP_NA_1:
        case M_DP_TB_1:
            q[0] = uint8_t((o.value.i & 0x03) |
                           (o.quality & (QB_BL | QB_SB | QB_NT | QB_IV)));
            q += 1;
            break;
        case M_ST_NA_1:
        case M_ST_TB_1:
            q[0] = uint8_t((o.value.i & 0x7F) | (o.value.transient ? 0x80 : 0));
            q[1] = qds();
            q += 2;
            break;
        case M_ME_NA_1:
        case M_ME_TD_1:
            putLe(q, 2, uint32_t(int16_t(o.value.i)));
            q[2] = qds();
            q += 3;
            break;
        case M_ME_NB_1:
        case M_ME_TE_1:
            putLe(q, 2, uint32_t(int16_t(o.value.i)));
            q[2] = qds();
            q += 3;
            break;
        case M_ME_NC_1:
        case M_ME_TF_1:
            floatToLe(q, o.value.f);
            q[4] = qds();
            q += 5;
            break;
        case M_EI_NA_1:
            q[0] = o.qualifier;
            q += 1;
            break;

        case C_SC_NA_1:
        case C_SC_TA_1:
            q[0] = uint8_t((o.value.i ? 0x01 : 0x00) |
                           uint8_t((o.qualifier & 0x1F) << 2) | (o.select ? 0x80 : 0));
            q += 1;
            break;
        case C_DC_NA_1:
        case C_DC_TA_1:
        case C_RC_NA_1:
        case C_RC_TA_1:
            q[0] = uint8_t((o.value.i & 0x03) |
                           uint8_t((o.qualifier & 0x1F) << 2) | (o.select ? 0x80 : 0));
            q += 1;
            break;
        case C_SE_NA_1:
        case C_SE_TA_1:
        case C_SE_NB_1:
        case C_SE_TB_1:
            putLe(q, 2, uint32_t(int16_t(o.value.i)));
            q[2] = uint8_t((o.qualifier & 0x7F) | (o.select ? 0x80 : 0));
            q += 3;
            break;
        case C_SE_NC_1:
        case C_SE_TC_1:
            floatToLe(q, o.value.f);
            q[4] = uint8_t((o.qualifier & 0x7F) | (o.select ? 0x80 : 0));
            q += 5;
            break;
        case C_IC_NA_1:
        case C_CI_NA_1:
        case C_RP_NA_1:
            q[0] = o.qualifier;
            q += 1;
            break;
        case C_TS_NA_1:
            putLe(q, 2, uint32_t(int16_t(o.value.i)));
            q += 2;
            break;
        case C_CS_NA_1:
        case C_RD_NA_1:
            break;
        default:
            return -1;
    }

    if (typeHasTime(type)) {
        if (cap - size_t(q - p) < 7) return -1;
        o.time.encode(q);
        q += 7;
    }
    return int(q - p);
}

}  // namespace

bool parse(const uint8_t* p, size_t n, const Params& pr, Asdu& out, std::string& err) {
    out = Asdu{};
    err.clear();
    if (!pr.valid()) { err = "Недопустимые длины полей ASDU"; return false; }

    const size_t headLen = size_t(2 + pr.cotSize + pr.caSize);
    if (n < headLen) { err = "ASDU короче заголовка"; return false; }

    out.type       = p[0];
    const uint8_t vsq = p[1];
    out.sequence   = (vsq & 0x80) != 0;
    const uint8_t count = uint8_t(vsq & 0x7F);

    const uint8_t cot = p[2];
    out.cause      = uint8_t(cot & 0x3F);
    out.negative   = (cot & 0x40) != 0;
    out.test       = (cot & 0x80) != 0;
    out.originator = (pr.cotSize == 2) ? p[3] : 0;
    out.commonAddress = uint16_t(getLe(p + 2 + pr.cotSize, pr.caSize));

    const int esz = elementSize(out.type);
    if (esz < 0) {
        char b[96];
        std::snprintf(b, sizeof(b), "Тип %u не поддерживается", unsigned(out.type));
        err = b;
        return false;
    }

    const uint8_t* q   = p + headLen;
    const uint8_t* end = p + n;
    uint32_t baseIoa   = 0;

    for (uint8_t k = 0; k < count; ++k) {
        Object o;
        if (out.sequence) {
            // Адрес передан один раз, дальше объекты идут подряд.
            if (k == 0) {
                if (size_t(end - q) < pr.ioaSize) { err = "Обрыв на адресе объекта"; return false; }
                baseIoa = getLe(q, pr.ioaSize);
                q += pr.ioaSize;
            }
            o.ioa = baseIoa + k;
        } else {
            if (size_t(end - q) < pr.ioaSize) { err = "Обрыв на адресе объекта"; return false; }
            o.ioa = getLe(q, pr.ioaSize);
            q += pr.ioaSize;
        }

        const int used = readElement(out.type, q, size_t(end - q), o);
        if (used < 0) { err = "Обрыв внутри объекта информации"; return false; }
        q += used;
        out.objects.push_back(o);
    }

    // Лишние байты — не ошибка разбора, но и молчать о них нельзя: это верный
    // признак того, что длины полей заданы неверно.
    if (q != end) {
        char b[96];
        std::snprintf(b, sizeof(b), "Лишних байт в ASDU: %d", int(end - q));
        err = b;
        return false;
    }
    return true;
}

int build(const Asdu& a, const Params& pr, uint8_t* out, size_t cap, std::string& err) {
    err.clear();
    if (!pr.valid()) { err = "Недопустимые длины полей ASDU"; return -1; }
    if (a.objects.size() > 127) { err = "В одном ASDU не больше 127 объектов"; return -1; }
    if (elementSize(a.type) < 0) { err = "Тип объекта не поддерживается"; return -1; }

    const size_t headLen = size_t(2 + pr.cotSize + pr.caSize);
    if (cap < headLen) { err = "Буфер меньше заголовка ASDU"; return -1; }

    // В последовательном виде адреса должны идти подряд — иначе получатель
    // прочитает не то, о чём мы думали.
    if (a.sequence && a.objects.size() > 1) {
        for (size_t i = 1; i < a.objects.size(); ++i) {
            if (a.objects[i].ioa != a.objects[0].ioa + i) {
                err = "Последовательный ASDU требует подряд идущих адресов";
                return -1;
            }
        }
    }

    out[0] = a.type;
    out[1] = uint8_t((a.objects.size() & 0x7F) | (a.sequence ? 0x80 : 0));
    out[2] = uint8_t((a.cause & 0x3F) | (a.negative ? 0x40 : 0) | (a.test ? 0x80 : 0));
    if (pr.cotSize == 2) out[3] = a.originator;
    putLe(out + 2 + pr.cotSize, pr.caSize, a.commonAddress);

    uint8_t* q = out + headLen;
    uint8_t* end = out + (cap < kMaxAsdu ? cap : kMaxAsdu);

    for (size_t i = 0; i < a.objects.size(); ++i) {
        const Object& o = a.objects[i];
        if (!a.sequence || i == 0) {
            if (size_t(end - q) < pr.ioaSize) { err = "ASDU не вмещает объекты"; return -1; }
            putLe(q, pr.ioaSize, o.ioa);
            q += pr.ioaSize;
        }
        const int used = writeElement(a.type, o, q, size_t(end - q));
        if (used < 0) { err = "ASDU не вмещает объекты"; return -1; }
        q += used;
    }
    return int(q - out);
}

int objectsPerAsdu(uint8_t type, const Params& pr, bool sequence) {
    const int esz = elementSize(type);
    if (esz < 0 || !pr.valid()) return 0;
    const int head = 2 + pr.cotSize + pr.caSize;
    const int room = int(kMaxAsdu) - head;
    int n = 0;
    if (sequence) {
        if (room <= pr.ioaSize) return 0;
        n = esz ? (room - pr.ioaSize) / esz : 127;
    } else {
        const int per = pr.ioaSize + esz;
        n = per ? room / per : 127;
    }
    if (n > 127) n = 127;
    return n < 0 ? 0 : n;
}

std::string describe(const Asdu& a) {
    char b[256];
    std::string s = typeName(a.type);
    std::snprintf(b, sizeof(b), ", %s%s%s, станция %u, объектов %u",
                  causeName(a.cause),
                  a.negative ? " (отрицательное)" : "",
                  a.test ? " (тест)" : "",
                  unsigned(a.commonAddress), unsigned(a.objects.size()));
    s += b;

    // Первые объекты показываем целиком: чаще всего их один-два, и именно они
    // отвечают на вопрос «что пришло».
    const size_t show = a.objects.size() < 3 ? a.objects.size() : 3;
    for (size_t i = 0; i < show; ++i) {
        const Object& o = a.objects[i];
        std::snprintf(b, sizeof(b), "; IOA %u = %s", unsigned(o.ioa), o.value.text().c_str());
        s += b;
        if (o.quality) { s += " ["; s += qualityText(o.quality); s += "]"; }
        if (o.time.valid) { s += " "; s += o.time.text(); }
        if (typeIsCommand(a.type)) {
            std::snprintf(b, sizeof(b), " (QU %u%s)", unsigned(o.qualifier),
                          o.select ? ", выбор" : "");
            s += b;
        }
    }
    if (show < a.objects.size()) s += "; …";
    return s;
}

}  // namespace iec
}  // namespace mb
