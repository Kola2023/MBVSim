// Объект BACnet — точка прибора со стороны нашей программы.
//
// Как у МЭК и M-Bus, модель BACnet с модбасовской не совпадает, и притворяться
// не нужно. У прибора BACnet не таблица, а список объектов: у каждого тип
// (аналоговый вход, двоичный выход, многопозиционное значение…), номер,
// уникальное имя, единицы, флаги состояния, а у командуемых — ещё и массив
// приоритетов на 16 мест: кто записал с более высоким приоритетом, тот и прав,
// пока не отпустит (запись NULL), а когда отпустили все — действует значение
// по умолчанию (relinquish default).
//
// Поэтому список объектов — своя сущность, а каждый объект МОЖНО привязать к
// адресу таблицы Modbus того же устройства: прибор виден сразу по обоим
// протоколам, симуляция и записи общие, шлюз Modbus ↔ BACnet — сам собой.
//
// Привязка и массив приоритетов живут так: регистр — это «физический» выход.
// Запись BACnet меняет массив, из массива получается действующее значение, и
// оно уходит в регистр. Если регистр поменял кто-то другой (мастер Modbus,
// симуляция), текущее значение объекта показывает регистр — как настоящий
// контроллер показывает то, что стоит на выходе.
#pragma once

#include "iecpoint.h"          // IecBinding, bindingRead/bindingWrite
#include "../proto/bacnet/baccodec.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mb {

class SlaveDevice;

// Кто этот прибор в сети BACnet. У эмулируемого прибора — то, что он о себе
// сообщает; у опрашиваемого — где его искать.
struct BacDeviceInfo {
    uint32_t    instance   = 1;           // номер объекта Device: 0…4194302
    std::string vendorName = "SubUwU";
    uint16_t    vendorId   = 0;
    std::string modelName  = "MBVSim";
    std::string description;

    // Master: адрес прибора. net и mac — если прибор за маршрутизатором
    // BACnet (в I-Am пришли SNET и SADR); net = 0 — прибор в нашей сети.
    std::string ip;
    uint16_t    port = bac::DEFAULT_PORT;
    uint16_t    net  = 0;
    std::vector<uint8_t> mac;
    uint32_t    maxApdu = 1476;           // из I-Am

    // Master: прочитать у прибора список объектов при следующем запуске.
    bool        readObjects = false;
};

struct BacObject {
    uint16_t    type     = bac::OT_ANALOG_VALUE;
    uint32_t    instance = 1;
    std::string name;                     // objectName — уникально в приборе
    std::string description;

    uint16_t    units = bac::UNITS_NONE;  // только аналоговые
    float       covIncrement = 0.0f;      // аналоговые: шаг, с которого слать COV

    // Командуемый — с массивом приоритетов. AO, BO и MSO командуемы всегда,
    // AV, BV и MSV — по выбору.
    bool        commandable = false;
    // Принимать WriteProperty в presentValue. У входов (AI, BI, MSI) запись
    // возможна только при outOfService — таково правило стандарта.
    bool        acceptWrite = true;
    bool        outOfService = false;

    std::string activeText   = "Вкл";     // двоичные
    std::string inactiveText = "Откл";
    uint32_t    states = 3;               // многопозиционные: 1…states
    std::vector<std::string> stateText;   // пусто или ровно states подписей

    IecBinding  bind;

    // Своё значение — когда привязки нет (и всегда при outOfService).
    // Аналоговые — число, двоичные — 0/1, многопозиционные — 1…states.
    double      value = 0.0;
    double      relinquishDefault = 0.0;
    bool        paSet[16] = {};           // массив приоритетов: занято ли место
    double      pa[16]    = {};

    // Master: флаги состояния и время последнего значения.
    uint8_t     statusFlags = 0;          // биты bac::SF_*
    uint64_t    timeUs = 0;
    bool        fresh  = false;           // пришло в последнем опросе
    bool        haveValue = false;
    std::string lastError;                // чем прибор ответил вместо значения
};

class BacObjectTable {
public:
    size_t size() const  { return objs_.size(); }
    bool   empty() const { return objs_.empty(); }
    BacObject&       at(size_t i)       { return objs_[i]; }
    const BacObject& at(size_t i) const { return objs_[i]; }
    std::vector<BacObject>&       all()       { return objs_; }
    const std::vector<BacObject>& all() const { return objs_; }
    void add(const BacObject& o) { objs_.push_back(o); }
    void insert(size_t i, const BacObject& o);
    bool remove(size_t i);
    void clear() { objs_.clear(); }
    int  find(uint16_t type, uint32_t instance) const;   // -1 — нет
    int  findName(const std::string& name) const;
    // Свободный номер для нового объекта этого типа.
    uint32_t nextInstance(uint16_t type) const;

private:
    std::vector<BacObject> objs_;
};

bool bacIsAnalog(uint16_t t);
bool bacIsBinary(uint16_t t);
bool bacIsMultistate(uint16_t t);
bool bacIsInput(uint16_t t);          // AI, BI, MSI
bool bacIsOutput(uint16_t t);         // AO, BO, MSO
bool bacSupportedType(uint16_t t);    // один из девяти типов точек
bool bacIsCommandable(const BacObject& o);

// Проверить объект перед сохранением (в том числе уникальность имени и номера
// в списке). self — индекс объекта в списке или -1 для нового. Пустая строка —
// всё в порядке.
std::string bacObjectCheck(const BacObjectTable& t, const BacObject& o, int self);

// Действующее значение: при outOfService — своё, при привязке — из таблицы,
// у командуемого без привязки — из массива приоритетов. Устройство должно быть
// заблокировано вызывающим.
double bacPresentValue(const SlaveDevice& d, const BacObject& o, bool* ok = nullptr);
// Значение из массива приоритетов (или relinquishDefault, если пусто).
double bacResolved(const BacObject& o);
// Номер действующего приоритета 1…16; 0 — действует relinquishDefault.
int bacActivePriority(const BacObject& o);

// Запись presentValue по службе WriteProperty. isNull — пришёл NULL
// (отпустить место в массиве). priority 0 — не указан (значит 16). При ошибке
// возвращает false и код ошибки BACnet (класс — property).
bool bacWritePresent(SlaveDevice& d, BacObject& o, double v, bool isNull, uint8_t priority,
                     uint32_t& errCode);

// Master: пришло значение от опрашиваемого прибора. При привязке — в таблицу.
void bacStoreValue(SlaveDevice& d, BacObject& o, double v, uint64_t nowUs);

// Значение для показа: число с единицами, подпись состояния.
std::string bacValueText(const BacObject& o, double v);
std::string bacTypeText(uint16_t t);  // «AI — аналоговый вход»
std::string bacUnitsText(uint16_t u); // «°C» или «единицы 123»

// Готовые наборы объектов — эмулируемый прибор в два щелчка.
const std::vector<const char*>& bacTemplateNames();
void bacApplyTemplate(int index, BacObjectTable& objs);

}  // namespace mb
