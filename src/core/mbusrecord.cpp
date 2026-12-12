#include "mbusrecord.h"

#include "datamodel.h"
#include "traffic.h"

#include <cmath>
#include <ctime>

namespace mb {

// ======================================================== Список записей ====
void MbusRecordTable::insert(size_t i, const MbusRecord& r) {
    if (i > recs_.size()) i = recs_.size();
    recs_.insert(recs_.begin() + ptrdiff_t(i), r);
}

bool MbusRecordTable::remove(size_t i) {
    if (i >= recs_.size()) return false;
    recs_.erase(recs_.begin() + ptrdiff_t(i));
    return true;
}

bool mbusSameKey(const MbusRecord& r, const mbus::Record& w) {
    return r.vif == w.vif && r.vife == w.vife && r.function == w.function &&
           r.storage == w.storage && r.tariff == w.tariff && r.subunit == w.subunit;
}

int MbusRecordTable::findKey(const mbus::Record& w, size_t nth) const {
    size_t seen = 0;
    for (size_t i = 0; i < recs_.size(); ++i) {
        if (!mbusSameKey(recs_[i], w)) continue;
        if (seen == nth) return int(i);
        ++seen;
    }
    return -1;
}

// ============================================================ Проверка ======
std::string mbusRecordCheck(const MbusRecord& r) {
    const uint8_t dc = r.dataCode & 0x0F;
    if (dc == mbus::DC_NONE || dc == mbus::DC_SELECT || dc == mbus::DC_SPECIAL)
        return std::string("Кодировка «") + mbus::dataCodeName(dc) + "» значения не несёт";

    const mbus::VifInfo vi = mbus::vifInfo(r.vif);
    if (r.vif == mbus::VIF_ANY)
        return "«Любая величина» бывает только в запросе мастера";
    if ((r.vif == mbus::VIF_EXT_FB || r.vif == mbus::VIF_EXT_FD) && r.vife.empty())
        return "Для таблицы расширения нужен код величины";
    if (vi.kind == mbus::VK_DATE && dc != mbus::DC_INT16)
        return "Дата (тип G) передаётся в 16 битах — выберите «целое 16 бит»";
    if (vi.kind == mbus::VK_DATETIME && dc != mbus::DC_INT32)
        return "Дата и время (тип F) передаются в 32 битах — выберите «целое 32 бита»";
    if (dc == mbus::DC_VARIABLE) {
        if (r.bind.enabled) return "Строку нельзя привязать к регистру";
        if (r.text.size() > 0xBF) return "Строка длиннее 191 символа";
    }
    if (r.bind.enabled && (vi.kind == mbus::VK_DATE || vi.kind == mbus::VK_DATETIME))
        return "Дату нельзя привязать к регистру — она берётся из часов или задаётся в записи";
    if (r.storage > 0x1FFFFFu) return "Номер хранения слишком велик";
    if (r.tariff > 0xFFu)      return "Тариф слишком велик";
    if (r.subunit > 0x3Fu)     return "Подъединица слишком велика";
    return "";
}

// ============================================================ Значение ======
double mbusReadValue(const SlaveDevice& d, const MbusRecord& r, bool& ok) {
    ok = true;
    if (!r.bind.enabled) return r.value;
    const double raw = bindingRead(d, r.bind, ok);
    return raw * r.bind.scale + r.bind.offset;
}

bool mbusWriteValue(SlaveDevice& d, MbusRecord& r, double v, bool force, std::string& err) {
    err.clear();
    if (!force && !r.acceptWrite) { err = "запись только для чтения"; return false; }
    if (!r.bind.enabled) {
        r.value = v;
        return true;
    }
    const double scale = (r.bind.scale != 0.0) ? r.bind.scale : 1.0;
    bindingWrite(d, r.bind, (v - r.bind.offset) / scale);
    const uint32_t n = SlaveDevice::isBitTable(r.bind.table)
                           ? 1u : uint32_t(formatRegCount(r.bind.format));
    // Код функции 0: записал не Modbus-мастер, а M-Bus. Так же, как у МЭК.
    d.noteMasterWrite(r.bind.table, r.bind.address, n, 0, nowMillis());
    return true;
}

bool mbusToWire(const SlaveDevice& d, const MbusRecord& r, mbus::Record& w, std::string& err) {
    w = mbus::Record();
    w.dataCode = r.dataCode;
    w.function = r.function;
    w.storage  = r.storage;
    w.tariff   = r.tariff;
    w.subunit  = r.subunit;
    w.vif      = r.vif;
    w.vife     = r.vife;

    const uint8_t dc = r.dataCode & 0x0F;
    const mbus::VifInfo vi = mbus::vifInfo(r.vif);

    if (vi.kind == mbus::VK_DATE || vi.kind == mbus::VK_DATETIME) {
        const int64_t t = (r.value > 0) ? int64_t(r.value) : int64_t(std::time(nullptr));
        w.time = mbus::dateTimeFromUnix(t);
        if (vi.kind == mbus::VK_DATE) {
            if (dc != mbus::DC_INT16) { err = "дата — только в 16 битах"; return false; }
            w.data.resize(2);
            mbus::encodeTypeG(w.time, w.data.data());
            w.time.hour = w.time.minute = 0;
            w.kind = mbus::Record::V_DATE;
        } else {
            if (dc != mbus::DC_INT32) { err = "дата и время — только в 32 битах"; return false; }
            w.data.resize(4);
            mbus::encodeTypeF(w.time, w.data.data());
            w.kind = mbus::Record::V_DATETIME;
        }
        return true;
    }

    if (dc == mbus::DC_VARIABLE) {
        w.text = r.text;
        w.kind = mbus::Record::V_TEXT;
        return true;
    }

    bool ok = true;
    const double v = mbusReadValue(d, r, ok);
    const double raw = (vi.kind == mbus::VK_NUMBER) ? v / std::pow(10.0, vi.exp10) : v;
    if (!mbus::encodeNumber(dc, raw, w.data, err)) return false;
    mbus::decodeNumber(dc, w.data, w.number);
    w.kind = mbus::Record::V_NUMBER;
    return true;
}

MbusRecord mbusShapeFromWire(const mbus::Record& w) {
    MbusRecord r;
    r.dataCode = w.dataCode;
    r.function = w.function;
    r.storage  = w.storage;
    r.tariff   = w.tariff;
    r.subunit  = w.subunit;
    r.vif      = w.vif;
    r.vife     = w.vife;
    return r;
}

// ============================================================ Шаблоны =======
const std::vector<const char*>& mbusTemplateNames() {
    static const std::vector<const char*> names = {
        "Теплосчётчик",
        "Счётчик воды",
        "Счётчик электроэнергии",
    };
    return names;
}

namespace {

MbusRecord rec(const char* name, uint8_t dc, uint8_t vif, double v, uint32_t storage = 0,
               uint16_t tariff = 0) {
    MbusRecord r;
    r.name = name;
    r.dataCode = dc;
    r.vif = vif;
    r.value = v;
    r.storage = storage;
    r.tariff = tariff;
    return r;
}

// Первое число текущего месяца — дата «отчётного» архива в шаблонах.
double firstOfMonth() {
    mbus::DateTime t = mbus::dateTimeFromUnix(int64_t(std::time(nullptr)));
    t.day = 1;
    t.hour = t.minute = 0;
    return double(mbus::dateTimeToUnix(t));
}

}  // namespace

void mbusApplyTemplate(int index, MbusIdent& id, MbusRecordTable& recs) {
    using namespace mbus;
    recs.clear();
    switch (index) {
        case 0:
            id.medium = 0x04;
            recs.add(rec("Энергия", DC_INT32, 0x06, 12345));
            recs.add(rec("Объём", DC_INT32, 0x13, 543.21));
            recs.add(rec("Мощность", DC_INT32, 0x2B, 12.345));
            recs.add(rec("Расход", DC_INT32, 0x3B, 1.234));
            recs.add(rec("Подача", DC_INT16, 0x59, 70.5));
            recs.add(rec("Обратка", DC_INT16, 0x5D, 45.2));
            recs.add(rec("Разность", DC_INT16, 0x61, 25.3));
            recs.add(rec("Наработка", DC_INT32, 0x26, 12000));
            recs.add(rec("Часы прибора", DC_INT32, 0x6D, 0));
            recs.add(rec("Энергия на отчётную дату", DC_INT32, 0x06, 12000, 1));
            recs.add(rec("Отчётная дата", DC_INT16, 0x6C, firstOfMonth(), 1));
            break;
        case 1:
            id.medium = 0x07;
            recs.add(rec("Объём", DC_INT32, 0x13, 123.456));
            recs.add(rec("Расход", DC_INT32, 0x3B, 0.35));
            recs.add(rec("Наработка", DC_INT32, 0x26, 8760));
            recs.add(rec("Часы прибора", DC_INT32, 0x6D, 0));
            recs.add(rec("Объём на отчётную дату", DC_INT32, 0x13, 120.0, 1));
            recs.add(rec("Отчётная дата", DC_INT16, 0x6C, firstOfMonth(), 1));
            break;
        default:
            id.medium = 0x02;
            recs.add(rec("Энергия сумма", DC_INT32, 0x04, 45678.9));
            recs.add(rec("Энергия тариф 1", DC_INT32, 0x04, 30000.1, 0, 1));
            recs.add(rec("Энергия тариф 2", DC_INT32, 0x04, 15678.8, 0, 2));
            recs.add(rec("Мощность", DC_INT32, 0x2B, 3.2));
            recs.add(rec("Часы прибора", DC_INT32, 0x6D, 0));
            break;
    }
}

}  // namespace mb
