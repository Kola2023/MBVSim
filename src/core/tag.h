// Тег — верхний слой обмена: точка данных устройства. Точка это не только
// значение: у неё есть тип, качество и время, и без них ни один из протоколов,
// кроме Modbus, не описывается честно.
//
//   Канал -> Протокол -> Устройство -> Тег
//
// Почему качество и время вводятся сейчас, до самих протоколов: в Modbus ответ
// либо пришёл целиком, либо не пришёл, поэтому качество там вырождается в «есть
// связь / нет связи». В МЭК 60870-5-104, DNP3 и BACnet каждая точка приходит
// отдельно, со своим признаком достоверности и своей меткой времени из
// устройства. Если добавить это после, переписывать придётся и ядро, и
// интерфейс, и формат проекта.
#pragma once

#include "types.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mb {

// ------------------------------------------------------------- Тип данных ---
enum DataType : uint8_t {
    DT_NONE = 0,   // значение не задано: точка есть, значения ещё нет
    DT_BOOL,
    DT_INT16,  DT_UINT16,
    DT_INT32,  DT_UINT32,
    DT_INT64,  DT_UINT64,
    DT_FLOAT,  DT_DOUBLE,
    DT_STRING, DT_BYTES,
};
const char* dataTypeName(DataType t);
bool        dataTypeIsNumber(DataType t);

// --------------------------------------------------------------- Качество ---
// Три состояния по МЭК 61131/OPC: значению можно верить, нельзя, или можно с
// оговоркой. Причина хранится рядом: без неё «плохое качество» ничего не
// объясняет тому, кто разбирается с линией.
enum Quality : uint8_t { Q_GOOD = 0, Q_UNCERTAIN, Q_BAD };

enum QualityReason : uint8_t {
    QR_NONE = 0,          // причины нет — качество хорошее
    QR_NEVER_READ,        // точка заведена, обмена по ней ещё не было
    QR_NOT_CONNECTED,     // канал не поднят или связь потеряна
    QR_TIMEOUT,           // устройство не ответило
    QR_PROTOCOL_ERROR,    // устройство ответило отказом (исключение Modbus и т. п.)
    QR_BAD_FRAME,         // кадр не прошёл проверку: CRC, LRC, длина
    QR_STALE,             // данные давно не обновлялись
    QR_SUBSTITUTED,       // значение задано вручную, а не получено
    QR_DEVICE_FLAG,       // недостоверность пометило само устройство (104: IV, NT)
};

struct TagQuality {
    Quality       q      = Q_BAD;
    QualityReason reason = QR_NEVER_READ;

    bool good() const { return q == Q_GOOD; }
    bool operator==(const TagQuality& o) const { return q == o.q && reason == o.reason; }
    bool operator!=(const TagQuality& o) const { return !(*this == o); }

    static TagQuality ok()                       { return {Q_GOOD, QR_NONE}; }
    static TagQuality bad(QualityReason r)       { return {Q_BAD, r}; }
    static TagQuality uncertain(QualityReason r) { return {Q_UNCERTAIN, r}; }
};

// Короткая подпись для таблицы и журнала: «хорошее», «нет ответа», …
const char* qualityName(TagQuality q);

// ------------------------------------------------------- Источник времени ---
// Откуда взята метка: часы программы или само устройство. Разница
// принципиальная — по метке устройства восстанавливают порядок событий после
// обрыва связи, по своей это делать нельзя.
enum TimeSource : uint8_t { TS_LOCAL = 0, TS_DEVICE };
const char* timeSourceName(TimeSource s);

// ---------------------------------------------------------------- Variant ---
// Значение точки. Числа лежат в объединении — в горячем пути обмена нет ни
// одного выделения памяти. Строки и байты нужны лишь тем протоколам, где они
// вообще бывают (BACnet, EtherNet/IP), и хранятся в одном буфере: строка это
// те же байты, и держать под них два поля незачем.
class Variant {
public:
    Variant() : u_(0) {}

    static Variant ofBool(bool v);
    static Variant ofI64(int64_t v, DataType t);
    static Variant ofU64(uint64_t v, DataType t);
    static Variant ofDouble(double v, DataType t);
    static Variant ofString(const std::string& v);
    static Variant ofBytes(const uint8_t* p, size_t n);

    DataType type()  const { return type_; }
    bool     empty() const { return type_ == DT_NONE; }

    bool        toBool()   const;
    int64_t     toI64()    const;
    uint64_t    toU64()    const;
    double      toDouble() const;
    const std::string& raw() const { return blob_; }   // строка или байты

    // Человекочитаемо: для таблицы, журнала и выгрузки.
    std::string text() const;

    bool operator==(const Variant& o) const;
    bool operator!=(const Variant& o) const { return !(*this == o); }

private:
    DataType type_ = DT_NONE;
    union {
        int64_t  i_;
        uint64_t u_;
        double   d_;
    };
    std::string blob_;
};

// --------------------------------------------------------------- TagValue ---
// Тип не дублируется отдельным полем: он живёт внутри значения, поэтому два
// ответа на вопрос «какого типа точка» разойтись не могут.
struct TagValue {
    Variant    value;
    TagQuality quality;
    uint64_t   timeUs     = 0;         // UTC, микросекунды
    TimeSource timeSource = TS_LOCAL;

    DataType type() const { return value.type(); }
    bool     good() const { return quality.good(); }
};

// --------------------------------------------------------------- TagStore ---
// Разреженное хранилище точек: только по объявленным адресам.
//
// Почему разреженно, а не плотно, как таблицы Modbus: у 104, BACnet и DNP3
// адреса точек произвольны и редки — плотный массив на всё адресное
// пространство там невозможен. А для Modbus значение и так лежит в своей
// плотной таблице, и сюда попадают только качество и время: значение остаётся
// пустым (`DT_NONE`), чтобы не держать две правды об одной точке.
//
// Внутри — отсортированный вектор, а не хеш-таблица: обращений на чтение из
// интерфейса много (перерисовка таблицы), точек мало, и непрерывный диапазон
// Modbus ложится в память подряд.
class TagStore {
public:
    // nullptr — точка не заведена.
    const TagValue* find(Table t, uint32_t addr) const;

    // Завести точку, если её не было, и вернуть ссылку на неё.
    TagValue& touch(Table t, uint32_t addr);

    void set(Table t, uint32_t addr, const TagValue& v);
    // Проставить качество и время, не трогая значение. Для Modbus это
    // единственное, что здесь хранится.
    void stamp(Table t, uint32_t addr, TagQuality q, uint64_t timeUs, TimeSource src);
    void stampRange(Table t, uint32_t addr, uint32_t count,
                    TagQuality q, uint64_t timeUs, TimeSource src);

    void   erase(Table t, uint32_t addr);
    void   eraseRange(Table t, uint32_t addr, uint32_t count);
    void   clear() { items_.clear(); }
    size_t size() const { return items_.size(); }
    bool   empty() const { return items_.empty(); }

    // Обход всех точек: нужен для сохранения проекта и для выгрузки.
    struct Item {
        uint64_t key;        // (таблица << 32) | адрес
        TagValue value;

        Table    table() const { return Table(key >> 32); }
        uint32_t addr()  const { return uint32_t(key & 0xFFFFFFFFull); }
    };
    const std::vector<Item>& items() const { return items_; }

private:
    static uint64_t makeKey(Table t, uint32_t addr) {
        return (uint64_t(uint8_t(t)) << 32) | addr;
    }
    // Индекс первой точки с ключом не меньше заданного.
    size_t lowerBound(uint64_t key) const;

    std::vector<Item> items_;
};

}  // namespace mb
