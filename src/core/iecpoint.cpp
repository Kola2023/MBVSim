#include "iecpoint.h"

#include "datamodel.h"
#include "traffic.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace mb {

// ======================================================== Список точек =======
void IecPointTable::sort() {
    std::sort(pts_.begin(), pts_.end(),
              [](const IecPoint& a, const IecPoint& b) { return a.ioa < b.ioa; });
}

size_t IecPointTable::set(const IecPoint& p) {
    auto it = std::lower_bound(pts_.begin(), pts_.end(), p.ioa,
                               [](const IecPoint& x, uint32_t ioa) { return x.ioa < ioa; });
    if (it != pts_.end() && it->ioa == p.ioa) {
        *it = p;
        return size_t(it - pts_.begin());
    }
    it = pts_.insert(it, p);
    return size_t(it - pts_.begin());
}

IecPoint* IecPointTable::find(uint32_t ioa) {
    auto it = std::lower_bound(pts_.begin(), pts_.end(), ioa,
                               [](const IecPoint& x, uint32_t a) { return x.ioa < a; });
    return (it != pts_.end() && it->ioa == ioa) ? &*it : nullptr;
}

const IecPoint* IecPointTable::find(uint32_t ioa) const {
    return const_cast<IecPointTable*>(this)->find(ioa);
}

bool IecPointTable::remove(uint32_t ioa) {
    auto it = std::lower_bound(pts_.begin(), pts_.end(), ioa,
                               [](const IecPoint& x, uint32_t a) { return x.ioa < a; });
    if (it == pts_.end() || it->ioa != ioa) return false;
    pts_.erase(it);
    return true;
}

// ====================================================== Привязка и типы ======
uint8_t iecTypeForBinding(const IecBinding& b) {
    if (SlaveDevice::isBitTable(b.table)) return iec::M_SP_NA_1;
    return (b.format == FMT_FLOAT || b.format == FMT_DOUBLE) ? iec::M_ME_NC_1
                                                             : iec::M_ME_NB_1;
}

// Какому роду значения соответствует тип точки: бит, число со шкалой или float.
// Нужно в двух местах — при проверке привязки и при чтении, — поэтому вынесено.
static iec::Value::Kind kindForType(uint8_t type) {
    switch (type) {
        case iec::M_SP_NA_1: case iec::M_SP_TB_1:
        case iec::C_SC_NA_1: case iec::C_SC_TA_1:
            return iec::Value::V_SINGLE;
        case iec::M_DP_NA_1: case iec::M_DP_TB_1:
        case iec::C_DC_NA_1: case iec::C_DC_TA_1:
            return iec::Value::V_DOUBLE;
        case iec::M_ST_NA_1: case iec::M_ST_TB_1:
        case iec::C_RC_NA_1: case iec::C_RC_TA_1:
            return iec::Value::V_STEP;
        case iec::M_ME_NA_1: case iec::M_ME_TD_1:
        case iec::C_SE_NA_1: case iec::C_SE_TA_1:
            return iec::Value::V_NORMALIZED;
        case iec::M_ME_NB_1: case iec::M_ME_TE_1:
        case iec::C_SE_NB_1: case iec::C_SE_TB_1:
            return iec::Value::V_SCALED;
        case iec::M_ME_NC_1: case iec::M_ME_TF_1:
        case iec::C_SE_NC_1: case iec::C_SE_TC_1:
            return iec::Value::V_FLOAT;
        default:
            return iec::Value::V_NONE;
    }
}

std::string iecBindingCheck(const IecPoint& p) {
    if (!p.bind.enabled) return "";
    const iec::Value::Kind k = kindForType(p.type);
    if (k == iec::Value::V_NONE)
        return "Этот тип объекта значения не несёт — привязывать нечего";

    const bool bitTable = SlaveDevice::isBitTable(p.bind.table);
    const bool bitValue = (k == iec::Value::V_SINGLE || k == iec::Value::V_DOUBLE);

    if (bitTable && !bitValue)
        return "Измерение нельзя взять из таблицы битов";
    if (!bitTable && k == iec::Value::V_SINGLE)
        return "";   // одноэлементную из регистра брать можно: ноль или не ноль
    if (bitTable && k == iec::Value::V_DOUBLE)
        return "";   // двухэлементная берётся из двух соседних битов
    return "";
}

// ==================================================== Чтение и запись ========
// Прочитать сырое число из таблицы устройства по привязке.
double bindingRead(const SlaveDevice& d, const IecBinding& b, bool& ok) {
    ok = true;
    if (SlaveDevice::isBitTable(b.table))
        return d.bits(b.table).get(uint16_t(b.address)) ? 1.0 : 0.0;

    const int rn = formatRegCount(b.format);
    if (rn < 1 || rn > 4) { ok = false; return 0.0; }
    uint16_t r[4] = {0, 0, 0, 0};
    for (int i = 0; i < rn; ++i) {
        const uint32_t a = b.address + uint32_t(i);
        if (a > 0xFFFF) { ok = false; return 0.0; }
        r[i] = d.regs(b.table).get(uint16_t(a));
    }
    return regsToValue(r, b.format, b.order);
}

void bindingWrite(SlaveDevice& d, const IecBinding& b, double raw) {
    if (SlaveDevice::isBitTable(b.table)) {
        d.bits(b.table).set(uint16_t(b.address), raw != 0.0);
        return;
    }
    const int rn = formatRegCount(b.format);
    uint16_t r[4] = {0, 0, 0, 0};
    valueToRegs(raw, b.format, b.order, r);
    for (int i = 0; i < rn && (b.address + i) <= 0xFFFF; ++i)
        d.regs(b.table).set(uint16_t(b.address + i), r[i]);
}

iec::Value iecReadValue(const SlaveDevice& d, const IecPoint& p, uint8_t& quality,
                        uint64_t& timeUs) {
    iec::Value v;
    const iec::Value::Kind k = kindForType(p.type);

    if (!p.bind.enabled) {
        quality = p.quality;
        timeUs  = p.timeUs;
        return p.value;
    }

    bool ok = false;
    const double raw = bindingRead(d, p.bind, ok);
    const double num = raw * p.bind.scale + p.bind.offset;

    v.kind = k;
    switch (k) {
        case iec::Value::V_SINGLE:
            v.i = (num != 0.0) ? 1 : 0;
            break;
        case iec::Value::V_DOUBLE: {
            // Двухэлементная информация — это два бита: включено и отключено.
            // Из таблицы битов берём соседнюю пару, из регистра — число 0…3.
            if (SlaveDevice::isBitTable(p.bind.table)) {
                const bool on  = d.bits(p.bind.table).get(uint16_t(p.bind.address));
                const bool off = d.bits(p.bind.table).get(uint16_t(p.bind.address + 1));
                v.i = on ? (off ? 3 : 2) : (off ? 1 : 0);
            } else {
                v.i = int(num) & 0x03;
            }
            break;
        }
        case iec::Value::V_STEP:
            v.i = int(std::lround(num));
            if (v.i > 63)  v.i = 63;
            if (v.i < -64) v.i = -64;
            break;
        case iec::Value::V_NORMALIZED: {
            // Нормализованное значение передаётся целым: -1 … 1-2^-15.
            double n = num;
            if (n > 0.999969) n = 0.999969;
            if (n < -1.0)     n = -1.0;
            v.i = int(std::lround(n * 32768.0));
            break;
        }
        case iec::Value::V_SCALED: {
            double n = num;
            if (n > 32767.0)  n = 32767.0;
            if (n < -32768.0) n = -32768.0;
            v.i = int(std::lround(n));
            break;
        }
        case iec::Value::V_FLOAT:
            v.f = float(num);
            break;
        default:
            v.kind = iec::Value::V_NONE;
            break;
    }

    // Качество и время. Отметки в устройстве появляются при записи мастером,
    // при правке руками и при загрузке проекта — если они есть, берём их.
    //
    // Если отметки нет, смотрим на сам адрес: объявленный блоком адрес — это
    // наши собственные данные эмулируемого прибора, и сомневаться в них не в
    // чем (так же считает и таблица в окне). А вот адрес, которого в устройстве
    // нет вовсе, честно помечается как неактуальный: значение мы отдадим
    // нулевое, и выдавать его за измеренное нельзя.
    quality = ok ? 0 : iec::QB_IV;
    timeUs  = 0;
    if (const TagValue* t = d.tags.find(p.bind.table, p.bind.address)) {
        timeUs = t->timeUs;
        if (!t->quality.good()) {
            quality |= (t->quality.reason == QR_SUBSTITUTED) ? iec::QB_SB : iec::QB_NT;
            if (t->quality.q == Q_BAD) quality |= iec::QB_IV;
        }
    } else {
        const bool declared =
            SlaveDevice::isBitTable(p.bind.table)
                ? d.bits(p.bind.table).defined(uint16_t(p.bind.address))
                : d.regs(p.bind.table).defined(uint16_t(p.bind.address));
        if (!declared) quality |= iec::QB_NT;
    }
    return v;
}

bool iecWriteValue(SlaveDevice& d, IecPoint& p, const iec::Value& v, std::string& err) {
    err.clear();
    if (!p.acceptCommands) { err = "Точка только для чтения"; return false; }

    if (!p.bind.enabled) {
        p.value = v;
        p.quality = 0;
        return true;
    }

    double num = 0.0;
    switch (v.kind) {
        case iec::Value::V_SINGLE:     num = v.i ? 1.0 : 0.0; break;
        case iec::Value::V_DOUBLE:     num = double(v.i); break;
        case iec::Value::V_STEP:       num = double(v.i); break;
        case iec::Value::V_NORMALIZED: num = double(v.i) / 32768.0; break;
        case iec::Value::V_SCALED:     num = double(v.i); break;
        case iec::Value::V_FLOAT:      num = double(v.f); break;
        default: err = "Команда без значения"; return false;
    }

    // Обратный пересчёт: в таблице должно оказаться то, что при чтении даст
    // присланное значение.
    const double scale = (p.bind.scale != 0.0) ? p.bind.scale : 1.0;
    const double raw   = (num - p.bind.offset) / scale;

    if (SlaveDevice::isBitTable(p.bind.table) && v.kind == iec::Value::V_DOUBLE) {
        d.bits(p.bind.table).set(uint16_t(p.bind.address), (v.i == 2) || (v.i == 3));
        d.bits(p.bind.table).set(uint16_t(p.bind.address + 1), (v.i == 1) || (v.i == 3));
        d.noteMasterWrite(p.bind.table, p.bind.address, 2, 0, nowMillis());
        return true;
    }

    bindingWrite(d, p.bind, raw);
    const uint32_t n = SlaveDevice::isBitTable(p.bind.table)
                           ? 1u : uint32_t(formatRegCount(p.bind.format));
    // Код функции 0: записал не Modbus-мастер, а команда МЭК. Ноль здесь
    // означает именно это, и в таблице отметок он так и показывается.
    d.noteMasterWrite(p.bind.table, p.bind.address, n, 0, nowMillis());
    return true;
}

}  // namespace mb
