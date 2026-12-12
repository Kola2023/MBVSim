// Точка EtherNet/IP — что именно в приборе CIP читается и пишется.
//
// У CIP нет ни таблицы регистров, ни единого «списка точек»: обмен идёт
// запросами к объектам. Поэтому точка здесь — это адрес одного значения, и
// адресовать его можно тремя способами:
//
//   EIP_ATTR      атрибут экземпляра класса: «класс 0x64, экземпляр 1,
//                 атрибут 3». Так устроен обычный прибор CIP — датчик,
//                 привод, модуль ввода-вывода.
//   EIP_ASSEMBLY  место внутри данных сборки (класс 0x04, атрибут 3): сборка —
//                 это один блок октетов, которым прибор обменивается целиком,
//                 а точка указывает смещение в нём и тип. Сборки читаются и
//                 пишутся явными запросами (explicit): неявный обмен класса
//                 0/1 по UDP 2222 не реализуется.
//   EIP_TAG       тег контроллера Logix по имени: «Counter», «Program:Main.Tag»,
//                 «Arr[3]». Это не стандарт CIP, а службы Rockwell 0x4C/0x4D,
//                 но без них со ControlLogix говорить нечем.
//
// Как у МЭК, M-Bus и BACnet, список точек — своя сущность, и каждую точку
// МОЖНО привязать к адресу таблицы Modbus того же устройства: прибор виден
// сразу по обоим протоколам, симуляция и записи общие, шлюз получается сам.
//
// Отдельный бит внутри значения (поле bit) адресуется как у Logix: у BOOL-тега
// это один октет, а бит в DINT или DWORD пишется службой Read_Modify_Write
// масками OR и AND. Несколько битовых точек с одним адресом складываются в
// одно значение — именно так прибор и отдаёт слово состояния.
#pragma once

#include "iecpoint.h"          // IecBinding, bindingRead/bindingWrite
#include "../proto/eip/eipcodec.h"

#include <cstdint>
#include <string>
#include <vector>

namespace mb {

class SlaveDevice;

enum EipKind : uint8_t {
    EIP_ATTR     = 0,
    EIP_ASSEMBLY = 1,
    EIP_TAG      = 2,
};

// Объект Identity — то, что прибор сообщает о себе в ListIdentity и в атрибутах
// класса 1. У эмулируемого прибора это его «паспорт», у опрашиваемого — то,
// что мы у него прочитали.
struct EipIdentity {
    uint16_t    vendor      = 0;        // код изготовителя ODVA; 0 — не назначен
    uint16_t    deviceType  = 0x0C;     // 12 — Communications Adapter
    uint16_t    productCode = 1;
    uint8_t     major = 1, minor = 0;
    uint16_t    status = 0x0030;        // как у OpENer по умолчанию
    uint32_t    serial = 0;
    std::string product = "MBVSim";     // SHORT_STRING, до 255 октетов
    uint8_t     state = 3;              // 3 — работает
};

struct EipDeviceInfo {
    EipIdentity id;

    // Master: где прибор и как до него дойти.
    std::string host;
    uint16_t    port = eip::TCP_PORT;
    // Оборачивать запросы в Unconnected_Send с маршрутом «плата, слот». Нужно
    // для ControlLogix/CompactLogix за Ethernet-модулем; Micro800 маршрута не
    // требует, и для него флаг снимают.
    bool        useRoute = false;
    uint8_t     slot = 0;
    // Master: прочитать список тегов контроллера при следующем запуске.
    bool        readTags = false;

    // Master: что прибор сообщил о себе (заполняется при опросе).
    bool        identityRead = false;
};

// Сборка: один блок октетов, доступный по Get/Set_Attribute_Single атрибута 3.
struct EipAssembly {
    uint16_t    instance = 100;
    uint16_t    size     = 8;       // октетов; 1…1400
    bool        writable = false;   // принимать Set_Attribute_Single
    std::string name;
};

struct EipPoint {
    EipKind     kind = EIP_ATTR;
    // Подпись точки; для EIP_TAG — ещё и имя тега в контроллере.
    std::string name;

    uint16_t    cls      = 0x64;    // EIP_ATTR: класс (0x64…0xC7 — изготовителя)
    uint32_t    instance = 1;
    uint16_t    attr     = 1;

    uint16_t    asmInstance = 100;  // EIP_ASSEMBLY
    uint16_t    asmOffset   = 0;    // смещение в октетах от начала сборки

    uint16_t    type = eip::T_DINT; // тип данных CIP; только фиксированной длины
    int         bit  = -1;          // -1 — всё значение; иначе номер бита в нём
    bool        writable = false;   // принимать запись извне

    IecBinding  bind;

    // Своё значение — когда привязки нет.
    double      value = 0.0;

    // Master: что прочитано у прибора.
    uint64_t    timeUs = 0;
    bool        fresh  = false;     // пришло в последнем опросе
    bool        haveValue = false;
    std::string lastError;          // чем прибор ответил вместо значения
};

class EipPointTable {
public:
    size_t size() const  { return pts_.size(); }
    bool   empty() const { return pts_.empty(); }
    EipPoint&       at(size_t i)       { return pts_[i]; }
    const EipPoint& at(size_t i) const { return pts_[i]; }
    std::vector<EipPoint>&       all()       { return pts_; }
    const std::vector<EipPoint>& all() const { return pts_; }
    void add(const EipPoint& p) { pts_.push_back(p); }
    void insert(size_t i, const EipPoint& p);
    bool remove(size_t i);
    void clear() { pts_.clear(); }
    int  findName(const std::string& name) const;        // -1 — нет
    int  findAttr(uint16_t cls, uint32_t inst, uint16_t attr, int bit) const;
    int  findTag(const std::string& tag, int bit) const;

private:
    std::vector<EipPoint> pts_;
};

// Тип фиксированной длины — только такие годятся точке.
bool eipFixedType(uint16_t t);
// Сколько октетов занимает значение точки; 0 — тип не годится.
size_t eipPointSize(const EipPoint& p);
// Набор типов, предлагаемых в интерфейсе.
const std::vector<uint16_t>& eipTypeList();

// Путь CIP к точке. Для EIP_ASSEMBLY — путь ко всей сборке (атрибут 3).
bool eipPointPath(const EipPoint& p, eip::Bytes& out, std::string& why);

// Проверить точку перед сохранением. self — её индекс в списке или -1 для
// новой. Пустая строка — всё в порядке.
std::string eipPointCheck(const EipPointTable& t, const std::vector<EipAssembly>& asms,
                          const EipPoint& p, int self);
std::string eipAssemblyCheck(const std::vector<EipAssembly>& asms, const EipAssembly& a, int self);
int eipFindAssembly(const std::vector<EipAssembly>& asms, uint16_t instance);   // -1 — нет

// Логическое значение точки: при привязке — из таблицы Modbus, иначе своё.
// У битовой точки это 0 или 1. Устройство должно быть заблокировано вызывающим.
double eipRead(const SlaveDevice& d, const EipPoint& p, bool* ok = nullptr);
// Записать логическое значение: при привязке — в таблицу, иначе в своё поле.
void   eipWriteValue(SlaveDevice& d, EipPoint& p, double v);
// Master: пришло значение от прибора.
void   eipStoreValue(SlaveDevice& d, EipPoint& p, double v, uint64_t nowUs);

// Одно значение точки в октеты CIP. У битовой точки получается элемент, в
// котором поднят только её бит, — для записи такого элемента целиком нужен
// Read_Modify_Write, а не Set_Attribute_Single.
bool eipEncodeValue(const SlaveDevice& d, const EipPoint& p, eip::Bytes& out);
// Master: получены октеты значения; при bit >= 0 вытаскивается бит.
bool eipStoreRaw(SlaveDevice& d, EipPoint& p, const uint8_t* data, size_t n, uint64_t nowUs);

// Собрать значение атрибута из всех точек с этим адресом: небитовая точка
// задаёт значение, битовые поднимают свои биты (так прибор и отдаёт слово
// состояния). type — тип получившегося значения.
bool eipEncodeAttr(const SlaveDevice& d, const EipPointTable& t, uint16_t cls, uint32_t inst,
                   uint16_t attr, eip::Bytes& out, uint16_t* type = nullptr);
// Разобрать пришедшее значение атрибута по точкам. onlyWritable — только те,
// что принимают запись (так ведёт себя адаптер при Set_Attribute_Single);
// сканер сохраняет во все.
bool eipDecodeAttr(SlaveDevice& d, EipPointTable& t, uint16_t cls, uint32_t inst, uint16_t attr,
                   const uint8_t* p, size_t n, uint64_t nowUs, bool onlyWritable);
// То же для тега Logix: группа — все точки с этим именем.
bool eipEncodeTag(const SlaveDevice& d, const EipPointTable& t, const std::string& tag,
                  eip::Bytes& out, uint16_t* type = nullptr);
bool eipDecodeTag(SlaveDevice& d, EipPointTable& t, const std::string& tag, const uint8_t* p,
                  size_t n, uint64_t nowUs, bool onlyWritable);
// Все точки-атрибуты этого экземпляра класса, по возрастанию номера атрибута —
// для Get_Attributes_All.
std::vector<uint16_t> eipAttrsOf(const EipPointTable& t, uint16_t cls, uint32_t inst);
// Адаптер: данные сборки целиком и запись их обратно.
void eipAssemblyData(const SlaveDevice& d, const EipPointTable& t, const EipAssembly& a,
                     eip::Bytes& out);
bool eipAssemblyStore(SlaveDevice& d, EipPointTable& t, const EipAssembly& a,
                      const uint8_t* p, size_t n, uint64_t nowUs);

// Адаптер: найти точку-тег по имени из символьного пути.
int eipFindByPath(const EipPointTable& t, const eip::Path& path);

// Подписи для интерфейса и журнала.
const char* eipKindName(EipKind k);            // «атрибут CIP»
std::string eipPointAddrText(const EipPoint& p);   // «класс 0x64, экз. 1, атр. 3, бит 2»
std::string eipValueText(const EipPoint& p, double v);
std::string eipIdentityText(const EipIdentity& id);

// Готовые наборы точек — эмулируемый прибор в два щелчка.
const std::vector<const char*>& eipTemplateNames();
void eipApplyTemplate(int index, EipPointTable& pts, std::vector<EipAssembly>& asms);

}  // namespace mb
