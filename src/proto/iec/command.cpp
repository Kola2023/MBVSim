#include "command.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace mb {
namespace iec {

uint8_t commandTypeFor(uint8_t t) {
    switch (t) {
        case M_SP_NA_1: case M_SP_TB_1: return C_SC_NA_1;
        case M_DP_NA_1: case M_DP_TB_1: return C_DC_NA_1;
        case M_ST_NA_1: case M_ST_TB_1: return C_RC_NA_1;
        case M_ME_NA_1: case M_ME_TD_1: return C_SE_NA_1;
        case M_ME_NB_1: case M_ME_TE_1: return C_SE_NB_1;
        case M_ME_NC_1: case M_ME_TF_1: return C_SE_NC_1;
        default: return 0;
    }
}

const char* commandValueHint(uint8_t t) {
    switch (t) {
        case C_SC_NA_1: return "0 — отключить, 1 — включить";
        case C_DC_NA_1: return "1 — отключить, 2 — включить";
        case C_RC_NA_1: return "1 — шаг вниз, 2 — шаг вверх";
        case C_SE_NA_1: return "нормализованное: от -1 до 0.99997";
        case C_SE_NB_1: return "целое: от -32768 до 32767";
        case C_SE_NC_1: return "число с плавающей запятой";
        default:        return "";
    }
}

namespace {

std::string lower(std::string s) {
    // Кириллица в UTF-8 — два байта; сравниваем целыми словами, так что
    // «понижать» регистр достаточно у латиницы, а русские слова задаём как есть.
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    return s;
}

bool toNumber(const std::string& t, double& v) {
    std::string s = t;
    for (char& c : s) if (c == ',') c = '.';
    char* e = nullptr;
    v = std::strtod(s.c_str(), &e);
    return e && e != s.c_str() && *e == 0 && std::isfinite(v);
}

}  // namespace

bool commandValueParse(uint8_t t, const std::string& text, int32_t& iv, float& fv,
                       std::string& err) {
    std::string s = lower(text);
    while (!s.empty() && (s.back() == ' ')) s.pop_back();
    while (!s.empty() && (s.front() == ' ')) s.erase(s.begin());
    iv = 0;
    fv = 0.0f;
    double v = 0;

    if (t == C_SC_NA_1) {
        if (s == "1" || s == "on" || s == "вкл" || s == "включить") { iv = 1; return true; }
        if (s == "0" || s == "off" || s == "откл" || s == "отключить") { iv = 0; return true; }
        err = "однопозиционная команда: 0 или 1";
        return false;
    }
    if (t == C_DC_NA_1) {
        if (s == "2" || s == "on" || s == "вкл" || s == "включить") { iv = 2; return true; }
        if (s == "1" || s == "off" || s == "откл" || s == "отключить") { iv = 1; return true; }
        err = "двухпозиционная команда: 1 — отключить, 2 — включить";
        return false;
    }
    if (t == C_RC_NA_1) {
        if (s == "2" || s == "вверх" || s == "up") { iv = 2; return true; }
        if (s == "1" || s == "вниз" || s == "down") { iv = 1; return true; }
        err = "пошаговая команда: 1 — вниз, 2 — вверх";
        return false;
    }
    if (!toNumber(s, v)) { err = "нужно число"; return false; }
    if (t == C_SE_NA_1) {
        if (v < -1.0 || v > 32767.0 / 32768.0) {
            err = "нормализованное значение — от -1 до 0.99997";
            return false;
        }
        iv = int32_t(std::lround(v * 32768.0));
        if (iv > 32767) iv = 32767;
        return true;
    }
    if (t == C_SE_NB_1) {
        if (v < -32768.0 || v > 32767.0 || v != std::floor(v)) {
            err = "масштабированное значение — целое от -32768 до 32767";
            return false;
        }
        iv = int32_t(v);
        return true;
    }
    if (t == C_SE_NC_1) {
        fv = float(v);
        return true;
    }
    err = "этот тип не команда";
    return false;
}

Asdu CommandRunner::make(bool select) const {
    Asdu a;
    a.type          = cur_.type;
    a.cause         = COT_ACTIVATION;
    a.originator    = originator_;
    a.commonAddress = cur_.commonAddress;
    Object o;
    o.ioa       = cur_.ioa;
    o.select    = select;
    o.qualifier = cur_.qualifier;
    switch (cur_.type) {
        case C_SC_NA_1: o.value.kind = Value::V_SINGLE;     o.value.i = cur_.intValue ? 1 : 0; break;
        case C_DC_NA_1: o.value.kind = Value::V_DOUBLE;     o.value.i = cur_.intValue & 3; break;
        case C_RC_NA_1: o.value.kind = Value::V_STEP;       o.value.i = cur_.intValue & 3; break;
        case C_SE_NA_1: o.value.kind = Value::V_NORMALIZED; o.value.i = cur_.intValue; break;
        case C_SE_NB_1: o.value.kind = Value::V_SCALED;     o.value.i = cur_.intValue; break;
        case C_SE_NC_1: o.value.kind = Value::V_FLOAT;      o.value.f = cur_.floatValue; break;
        default: break;
    }
    a.objects.push_back(o);
    return a;
}

void CommandRunner::finish(int state, const std::string& text) {
    q_.report(cur_.id, state, text);
    if (state == PCS_OK) {
        lastId_ = cur_.id;
        lastType_ = cur_.type;
        lastIoa_ = cur_.ioa;
    }
    active_ = false;
    selecting_ = false;
}

bool CommandRunner::next(Asdu& out, uint8_t originator, uint64_t nowUs) {
    if (active_) return false;
    ProtoCommand c;
    if (!q_.take(c)) return false;
    if (c.kind != PCMD_IEC_COMMAND || !typeIsCommand(c.type)) {
        q_.report(c.id, PCS_FAILED, "это не команда МЭК");
        return false;
    }
    cur_ = c;
    originator_ = originator;
    active_ = true;
    selecting_ = c.selectFirst;
    deadlineUs_ = nowUs + timeoutUs_;
    out = make(selecting_);
    q_.report(c.id, PCS_SENT, selecting_ ? "выбор отправлен, ждём подтверждения"
                                         : "отправлено, ждём подтверждения");
    return true;
}

bool CommandRunner::onReply(const Asdu& a, Asdu& send, bool& haveSend, uint64_t nowUs) {
    haveSend = false;
    if (!typeIsCommand(a.type)) return false;
    const uint32_t ioa = a.objects.empty() ? 0 : a.objects[0].ioa;

    // Завершение уже подтверждённой команды.
    if (!active_ && lastId_ && a.cause == COT_ACT_TERM && a.type == lastType_ &&
        ioa == lastIoa_ && nowUs <= lastUntilUs_) {
        q_.report(lastId_, PCS_OK, "выполнено: станция прислала завершение (ACT_TERM)");
        lastId_ = 0;
        return true;
    }
    if (!active_ || a.type != cur_.type || ioa != cur_.ioa) return false;

    char b[160];
    if (a.negative) {
        std::snprintf(b, sizeof(b), "отказ станции: %s", causeName(a.cause));
        finish(PCS_FAILED, b);
        return true;
    }
    if (a.cause == COT_ACT_CON) {
        if (selecting_) {
            // Выбор подтверждён — теперь исполнение.
            selecting_ = false;
            deadlineUs_ = nowUs + timeoutUs_;
            send = make(false);
            haveSend = true;
            q_.report(cur_.id, PCS_SENT, "выбор подтверждён, исполнение отправлено");
            return true;
        }
        lastUntilUs_ = nowUs + timeoutUs_;
        finish(PCS_OK, "принято станцией (ACT_CON)");
        return true;
    }
    if (a.cause == COT_ACT_TERM) {
        finish(PCS_OK, "выполнено (ACT_TERM)");
        return true;
    }
    std::snprintf(b, sizeof(b), "станция ответила причиной «%s»", causeName(a.cause));
    finish(PCS_FAILED, b);
    return true;
}

bool CommandRunner::tick(uint64_t nowUs) {
    if (!active_ || nowUs < deadlineUs_) return false;
    char b[96];
    std::snprintf(b, sizeof(b), "нет подтверждения за %u с",
                  unsigned(timeoutUs_ / 1000000ull));
    finish(PCS_FAILED, b);
    return true;
}

void CommandRunner::abort(const std::string& why) {
    if (active_) finish(PCS_FAILED, why);
    q_.failAll(why);
}

}  // namespace iec
}  // namespace mb
