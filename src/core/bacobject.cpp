#include "bacobject.h"

#include "datamodel.h"
#include "traffic.h"

#include <cmath>
#include <cstdio>

namespace mb {

using namespace bac;

// ------------------------------------------------------------ Таблица -------
void BacObjectTable::insert(size_t i, const BacObject& o) {
    if (i > objs_.size()) i = objs_.size();
    objs_.insert(objs_.begin() + long(i), o);
}

bool BacObjectTable::remove(size_t i) {
    if (i >= objs_.size()) return false;
    objs_.erase(objs_.begin() + long(i));
    return true;
}

int BacObjectTable::find(uint16_t type, uint32_t instance) const {
    for (size_t i = 0; i < objs_.size(); ++i)
        if (objs_[i].type == type && objs_[i].instance == instance) return int(i);
    return -1;
}

int BacObjectTable::findName(const std::string& name) const {
    for (size_t i = 0; i < objs_.size(); ++i)
        if (objs_[i].name == name) return int(i);
    return -1;
}

uint32_t BacObjectTable::nextInstance(uint16_t type) const {
    uint32_t n = 1;
    for (const BacObject& o : objs_)
        if (o.type == type && o.instance >= n) n = o.instance + 1;
    return n;
}

// -------------------------------------------------------------- Типы --------
bool bacIsAnalog(uint16_t t) {
    return t == OT_ANALOG_INPUT || t == OT_ANALOG_OUTPUT || t == OT_ANALOG_VALUE;
}
bool bacIsBinary(uint16_t t) {
    return t == OT_BINARY_INPUT || t == OT_BINARY_OUTPUT || t == OT_BINARY_VALUE;
}
bool bacIsMultistate(uint16_t t) {
    return t == OT_MULTISTATE_INPUT || t == OT_MULTISTATE_OUTPUT || t == OT_MULTISTATE_VALUE;
}
bool bacIsInput(uint16_t t) {
    return t == OT_ANALOG_INPUT || t == OT_BINARY_INPUT || t == OT_MULTISTATE_INPUT;
}
bool bacIsOutput(uint16_t t) {
    return t == OT_ANALOG_OUTPUT || t == OT_BINARY_OUTPUT || t == OT_MULTISTATE_OUTPUT;
}
bool bacSupportedType(uint16_t t) { return bacIsAnalog(t) || bacIsBinary(t) || bacIsMultistate(t); }

bool bacIsCommandable(const BacObject& o) {
    if (bacIsOutput(o.type)) return true;
    if (bacIsInput(o.type)) return false;
    return o.commandable;
}

std::string bacObjectCheck(const BacObjectTable& t, const BacObject& o, int self) {
    if (!bacSupportedType(o.type)) return "такой тип объекта не поддерживается";
    if (o.instance >= INSTANCE_MAX) return "номер объекта — от 0 до 4194302";
    if (o.name.empty()) return "у объекта BACnet должно быть имя";
    const int byId = t.find(o.type, o.instance);
    if (byId >= 0 && byId != self) return "объект с таким типом и номером уже есть";
    const int byName = t.findName(o.name);
    if (byName >= 0 && byName != self) return "имя объекта должно быть уникальным в приборе";
    if (bacIsMultistate(o.type)) {
        if (o.states < 1 || o.states > 64) return "число состояний — от 1 до 64";
        if (!o.stateText.empty() && o.stateText.size() != o.states)
            return "подписей состояний должно быть столько же, сколько состояний";
        if (o.relinquishDefault < 1 || o.relinquishDefault > o.states)
            return "значение по умолчанию — номер состояния от 1 до числа состояний";
    }
    if (bacIsBinary(o.type) && o.relinquishDefault != 0 && o.relinquishDefault != 1)
        return "значение по умолчанию двоичного объекта — 0 или 1";
    if (!std::isfinite(o.covIncrement) || o.covIncrement < 0) return "шаг COV — неотрицательное число";
    return {};
}

// ------------------------------------------------------------- Значение -----
double bacResolved(const BacObject& o) {
    for (int i = 0; i < 16; ++i)
        if (o.paSet[i]) return o.pa[i];
    return o.relinquishDefault;
}

int bacActivePriority(const BacObject& o) {
    for (int i = 0; i < 16; ++i)
        if (o.paSet[i]) return i + 1;
    return 0;
}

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
    // Код функции 0: записал не Modbus-мастер, а BACnet — как у МЭК и M-Bus.
    d.noteMasterWrite(b.table, b.address, n, 0, nowMillis());
}

// Число из таблицы — в значение объекта: двоичному нужен 0/1, многопозиционному
// — целый номер состояния.
double shape(const BacObject& o, double v) {
    if (bacIsBinary(o.type)) return v != 0.0 ? 1.0 : 0.0;
    if (bacIsMultistate(o.type)) return std::floor(v + 0.5);
    return v;
}

}  // namespace

double bacPresentValue(const SlaveDevice& d, const BacObject& o, bool* ok) {
    if (ok) *ok = true;
    if (o.outOfService) return o.value;
    if (o.bind.enabled) {
        bool good = true;
        const double v = shape(o, readBound(d, o.bind, good));
        if (ok) *ok = good;
        return v;
    }
    if (bacIsCommandable(o)) return bacResolved(o);
    return o.value;
}

bool bacWritePresent(SlaveDevice& d, BacObject& o, double v, bool isNull, uint8_t priority,
                     uint32_t& errCode) {
    errCode = ERR_OTHER;
    const bool cmd = bacIsCommandable(o);
    if (bacIsInput(o.type) && !o.outOfService) { errCode = ERR_WRITE_ACCESS_DENIED; return false; }
    if (!o.acceptWrite && !(bacIsInput(o.type) && o.outOfService)) {
        errCode = ERR_WRITE_ACCESS_DENIED;
        return false;
    }
    if (isNull && !cmd) { errCode = ERR_INVALID_DATA_TYPE; return false; }
    if (!isNull) {
        if (!std::isfinite(v)) { errCode = ERR_VALUE_OUT_OF_RANGE; return false; }
        if (bacIsBinary(o.type) && v != 0.0 && v != 1.0) { errCode = ERR_VALUE_OUT_OF_RANGE; return false; }
        if (bacIsMultistate(o.type) && (v < 1 || v > o.states || v != std::floor(v))) {
            errCode = ERR_VALUE_OUT_OF_RANGE;
            return false;
        }
    }
    // Вход вне работы: значение просто подменяется, выход в таблицу не трогается —
    // затем outOfService и нужен: «отвязать» точку от датчика.
    if (o.outOfService && !cmd) {
        o.value = v;
        return true;
    }
    double eff = v;
    if (cmd) {
        const int p = (priority >= 1 && priority <= 16) ? priority : 16;
        o.paSet[p - 1] = !isNull;
        o.pa[p - 1] = isNull ? 0.0 : v;
        eff = bacResolved(o);
    }
    o.value = eff;
    if (o.outOfService) return true;
    if (o.bind.enabled) writeBound(d, o.bind, eff);
    return true;
}

void bacStoreValue(SlaveDevice& d, BacObject& o, double v, uint64_t nowUs) {
    o.value = v;
    o.timeUs = nowUs;
    o.fresh = true;
    o.haveValue = true;
    o.lastError.clear();
    if (o.bind.enabled) writeBound(d, o.bind, v);
}

// --------------------------------------------------------------- Показ ------
std::string bacUnitsText(uint16_t u) {
    const char* t = unitText(u);
    if (*t) return t;
    char b[32];
    std::snprintf(b, sizeof(b), "единицы %u", unsigned(u));
    return b;
}

std::string bacValueText(const BacObject& o, double v) {
    char b[64];
    if (bacIsBinary(o.type)) {
        const std::string& t = v != 0.0 ? o.activeText : o.inactiveText;
        std::snprintf(b, sizeof(b), "%d", v != 0.0 ? 1 : 0);
        return t.empty() ? std::string(b) : std::string(b) + " — " + t;
    }
    if (bacIsMultistate(o.type)) {
        const long n = std::lround(v);
        std::snprintf(b, sizeof(b), "%ld", n);
        if (n >= 1 && size_t(n) <= o.stateText.size() && !o.stateText[size_t(n - 1)].empty())
            return std::string(b) + " — " + o.stateText[size_t(n - 1)];
        return b;
    }
    std::snprintf(b, sizeof(b), "%.6g", v);
    std::string s = b;
    if (o.units != UNITS_NONE) {
        const char* u = unitText(o.units);
        if (*u) s += std::string(" ") + u;
    }
    return s;
}

std::string bacTypeText(uint16_t t) {
    switch (t) {
        case OT_ANALOG_INPUT:      return "AI — аналоговый вход";
        case OT_ANALOG_OUTPUT:     return "AO — аналоговый выход";
        case OT_ANALOG_VALUE:      return "AV — аналоговое значение";
        case OT_BINARY_INPUT:      return "BI — двоичный вход";
        case OT_BINARY_OUTPUT:     return "BO — двоичный выход";
        case OT_BINARY_VALUE:      return "BV — двоичное значение";
        case OT_MULTISTATE_INPUT:  return "MSI — многопозиционный вход";
        case OT_MULTISTATE_OUTPUT: return "MSO — многопозиционный выход";
        case OT_MULTISTATE_VALUE:  return "MSV — многопозиционное значение";
        default: {
            char b[32];
            std::snprintf(b, sizeof(b), "тип %u", unsigned(t));
            return b;
        }
    }
}

// ------------------------------------------------------------- Шаблоны ------
const std::vector<const char*>& bacTemplateNames() {
    static const std::vector<const char*> n = {
        "Приточная установка",
        "Тепловой пункт",
    };
    return n;
}

namespace {

BacObject make(uint16_t type, uint32_t inst, const char* name, uint16_t units, double value,
               const char* descr) {
    BacObject o;
    o.type = type;
    o.instance = inst;
    o.name = name;
    o.description = descr;
    o.units = bacIsAnalog(type) ? units : uint16_t(UNITS_NONE);
    o.value = value;
    o.relinquishDefault = bacIsMultistate(type) ? 1.0 : value;
    if (bacIsAnalog(type)) o.covIncrement = 0.1f;
    return o;
}

}  // namespace

void bacApplyTemplate(int index, BacObjectTable& objs) {
    objs.clear();
    if (index == 0) {
        objs.add(make(OT_ANALOG_INPUT, 1, "T приточного воздуха", 62, 18.5, "Датчик в канале притока"));
        objs.add(make(OT_ANALOG_INPUT, 2, "T наружного воздуха", 62, -4.0, "Уличный датчик"));
        objs.add(make(OT_ANALOG_INPUT, 3, "T обратной воды", 62, 32.0, "Калорифер, обратка"));
        BacObject sp = make(OT_ANALOG_VALUE, 1, "Уставка притока", 62, 20.0, "Задание температуры");
        sp.commandable = true;
        sp.relinquishDefault = 20.0;
        objs.add(sp);
        objs.add(make(OT_ANALOG_OUTPUT, 1, "Клапан нагрева", 98, 35.0, "Положение клапана, %"));
        BacObject fan = make(OT_BINARY_OUTPUT, 1, "Пуск вентилятора", 0, 0, "Команда на пускатель");
        fan.activeText = "Пуск";
        fan.inactiveText = "Стоп";
        objs.add(fan);
        BacObject run = make(OT_BINARY_INPUT, 1, "Вентилятор работает", 0, 0, "Реле перепада давления");
        run.activeText = "Работа";
        run.inactiveText = "Стоп";
        objs.add(run);
        BacObject flt = make(OT_BINARY_INPUT, 2, "Фильтр засорён", 0, 0, "Дифманометр фильтра");
        flt.activeText = "Засорён";
        flt.inactiveText = "Норма";
        objs.add(flt);
        BacObject mode = make(OT_MULTISTATE_VALUE, 1, "Режим", 0, 1, "Режим работы установки");
        mode.commandable = true;
        mode.states = 3;
        mode.stateText = {"Авто", "Ручной", "Стоп"};
        objs.add(mode);
    } else if (index == 1) {
        objs.add(make(OT_ANALOG_INPUT, 1, "T1 подача", 62, 85.0, "Сетевая вода, подача"));
        objs.add(make(OT_ANALOG_INPUT, 2, "T2 обратка", 62, 55.0, "Сетевая вода, обратка"));
        objs.add(make(OT_ANALOG_INPUT, 3, "P1 подача", 55, 6.0, "Давление в подаче"));
        objs.add(make(OT_ANALOG_INPUT, 4, "Расход", 135, 12.5, "Расход сетевой воды"));
        objs.add(make(OT_ANALOG_INPUT, 5, "Тепловая мощность", 48, 350.0, "По теплосчётчику"));
        objs.add(make(OT_ANALOG_OUTPUT, 1, "Клапан отопления", 98, 40.0, "Регулирующий клапан"));
        BacObject pump = make(OT_BINARY_OUTPUT, 1, "Насос отопления", 0, 1, "Пуск насоса");
        pump.activeText = "Пуск";
        pump.inactiveText = "Стоп";
        pump.relinquishDefault = 1;
        objs.add(pump);
        BacObject al = make(OT_BINARY_INPUT, 1, "Авария насоса", 0, 0, "Сигнал от частотника");
        al.activeText = "Авария";
        al.inactiveText = "Норма";
        objs.add(al);
        BacObject sp = make(OT_ANALOG_VALUE, 1, "Уставка T подачи", 62, 70.0, "Задание по графику");
        sp.commandable = true;
        objs.add(sp);
    }
}

}  // namespace mb
