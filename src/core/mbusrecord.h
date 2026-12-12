// Запись M-Bus — величина прибора учёта со стороны нашей программы.
//
// Как и у точек МЭК, модель M-Bus с модбасовской не совпадает: у счётчика не
// таблица регистров, а список записей, и у каждой — величина с единицей
// (энергия в кВт·ч, объём в м³), способ кодирования (целое, BCD, float),
// номер хранения (текущее или архивное), тариф и функция (текущее, максимум,
// минимум). Поэтому список записей — своя сущность, а каждую запись можно
// привязать к адресу таблицы Modbus того же устройства: одно устройство видно
// сразу по обоим протоколам, симуляция общая, шлюз Modbus ↔ M-Bus — бесплатно.
//
// Значение записи хранится в ПОКАЗЫВАЕМЫХ единицах (кВт·ч, м³, °C…), а не в
// том числе, что уходит в линию. Число на линии получается из него делением на
// шаг, заданный VIF: 123.456 кВт·ч с шагом 1 Вт·ч уходит как 123456, с шагом
// 1 кВт·ч — как 123. Так думает человек, который настраивает щит, и так же
// считает привязка: регистр × множитель + смещение = кВт·ч.
#pragma once

#include "iecpoint.h"          // IecBinding — общая для всех «своих списков»
#include "../proto/mbus/mbuscodec.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mb {

class SlaveDevice;

// Кто это на шине. Первичный адрес — это Unit ID устройства (1…250, ноль —
// заводской «не настроен»); здесь — вторичный адрес и то, что прибор сообщает
// о себе в заголовке ответа.
struct MbusIdent {
    uint32_t    id      = 0;        // заводской номер, 8 цифр
    std::string man     = "MBV";    // изготовитель, три латинские буквы
    uint8_t     version = 1;
    uint8_t     medium  = 0x04;     // тепло
    uint8_t     status  = 0;        // байт состояния в ответе

    // Master: обращаться к прибору по вторичному адресу, а не по первичному.
    // Изготовитель, версия и среда при этом сравниваются, только если заданы:
    // пустой изготовитель и 0xFF — «любой».
    bool secondary = false;

    // Master: что прибор сообщил о себе в последнем ответе.
    mbus::Header last;
    bool         lastValid = false;
};

struct MbusRecord {
    std::string name;                        // подпись для таблицы

    // Как запись выглядит на линии
    uint8_t  dataCode = mbus::DC_INT32;
    uint8_t  function = mbus::FN_INST;
    uint32_t storage  = 0;                   // 0 — текущее, 1… — архивы
    uint16_t tariff   = 0;
    uint16_t subunit  = 0;
    uint8_t  vif      = 0x03;                // энергия, шаг 1 Вт·ч
    std::vector<uint8_t> vife;

    // Значение — когда привязки нет. Для даты и времени — секунды эпохи,
    // и ноль там означает «текущее время компьютера»: так приборы и отдают
    // свои часы.
    double      value = 0.0;
    std::string text;                        // для записи переменной длины

    // Разрешить мастеру менять запись командой SND_UD (CI 51h).
    bool acceptWrite = false;

    IecBinding bind;

    // Master: когда пришло и что именно пришло — для показа.
    uint64_t             timeUs = 0;
    bool                 fresh  = false;     // пришло в последнем опросе
    mbus::Record         lastWire;           // как было на линии
    bool                 haveWire = false;
};

class MbusRecordTable {
public:
    size_t size() const  { return recs_.size(); }
    bool   empty() const { return recs_.empty(); }
    MbusRecord&       at(size_t i)       { return recs_[i]; }
    const MbusRecord& at(size_t i) const { return recs_[i]; }
    std::vector<MbusRecord>&       all()       { return recs_; }
    const std::vector<MbusRecord>& all() const { return recs_; }
    void add(const MbusRecord& r) { recs_.push_back(r); }
    void insert(size_t i, const MbusRecord& r);
    bool remove(size_t i);
    void clear() { recs_.clear(); }

    // n-я (с нуля) запись с тем же ключом, что у пришедшей: величина, архив,
    // тариф, подъединица и функция. -1 — такой нет.
    int findKey(const mbus::Record& w, size_t nth) const;

private:
    std::vector<MbusRecord> recs_;
};

// Ключ записи — как в mbus::sameKey, но с одной стороны модель.
bool mbusSameKey(const MbusRecord& r, const mbus::Record& w);

// Проверить запись перед сохранением. Пустая строка — всё в порядке.
std::string mbusRecordCheck(const MbusRecord& r);

// Прочитать значение записи в показываемых единицах: из привязки или своё.
// Устройство должно быть уже заблокировано вызывающим.
double mbusReadValue(const SlaveDevice& d, const MbusRecord& r, bool& ok);

// Записать значение (пришла команда SND_UD или ответ опрашиваемого прибора).
// При привязке пишется в таблицу, с отметкой записи. force — не смотреть на
// acceptWrite: это приём данных мастером, а не команда извне.
bool mbusWriteValue(SlaveDevice& d, MbusRecord& r, double v, bool force, std::string& err);

// Запись модели → запись на линии, с текущим значением. Этой же функцией
// пользуется окно данных, чтобы показать ровно то, что уйдёт в линию.
bool mbusToWire(const SlaveDevice& d, const MbusRecord& r, mbus::Record& w, std::string& err);

// Запись на линии → форма записи модели (без значения). Для автодобавления
// записей мастером.
MbusRecord mbusShapeFromWire(const mbus::Record& w);

// Готовые наборы записей: чтобы эмулируемый прибор можно было завести в два
// щелчка. Индекс шаблона — из mbusTemplateNames().
const std::vector<const char*>& mbusTemplateNames();
void mbusApplyTemplate(int index, MbusIdent& ident, MbusRecordTable& recs);

}  // namespace mb
