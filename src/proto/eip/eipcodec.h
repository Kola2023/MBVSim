// EtherNet/IP и CIP — кодирование от байта до службы.
//
// Слои снизу вверх:
//   инкапсуляция — 24 октета: команда, длина данных за заголовком, описатель
//          сессии, статус, 8 октетов контекста отправителя (возвращаются эхом)
//          и 4 нулевых октета параметров. Поверх TCP 44818; по UDP 44818
//          отвечают только ListIdentity / ListServices / ListInterfaces.
//   CPF    — Common Packet Format: счётчик элементов, затем для каждого тип,
//          длина и данные. У SendRRData это пара «нулевой адрес» + «данные без
//          соединения», у SendUnitData — «адрес соединения» + «данные
//          соединения» (с счётчиком последовательности).
//   CIP    — Message Router: служба, размер пути в 16-битных словах, путь
//          (EPATH), данные. В ответе служба с битом 0x80, нулевой октет,
//          общий статус, размер дополнительного статуса в словах.
//   EPATH  — сегменты: логические (класс 20h, экземпляр 24h, атрибут 30h,
//          член 28h) с форматом 8/16/32 бита, символьные (91h, длина, имя) и
//          портовые для маршрута к процессору (01h slot — объединительная плата).
//
// Сверено с открытыми исходниками OpENer (adapted BSD), libplctag (MPL-2.0),
// pycomm3 (MIT), node-ethernet-ip (MIT), EEIP.NET (MIT) и открытой публикацией
// ODVA PUB00213R0 — только как со справочником номеров и раскладок; код свой.
// Платные спецификации ODVA Vol.1/Vol.2 не использовались. Подробный разбор с
// указанием файлов и строк — docs/dev/ethernetip-facts.md; что там помечено
// «не подтверждено», здесь не реализуется.
//
// Все многооктетные поля — младшим октетом вперёд, кроме sockaddr внутри
// ListIdentity и элементов Sockaddr Info (сетевой порядок).
//
// Неявный обмен (class 0/1 по UDP 2222, Forward_Open) не реализуется: нужные
// для него коды приведены только для разбора чужих пакетов в мониторе.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mb {
namespace eip {

using Bytes = std::vector<uint8_t>;

inline constexpr uint16_t TCP_PORT   = 44818;   // explicit messaging
inline constexpr uint16_t UDP_IO_PORT = 2222;   // implicit I/O (не реализуется)
inline constexpr size_t   HEADER_SIZE = 24;

// ------------------------------------------------------- Инкапсуляция -------
enum : uint16_t {
    CMD_NOP                = 0x0000,
    CMD_LIST_SERVICES      = 0x0004,
    CMD_LIST_IDENTITY      = 0x0063,
    CMD_LIST_INTERFACES    = 0x0064,
    CMD_REGISTER_SESSION   = 0x0065,
    CMD_UNREGISTER_SESSION = 0x0066,
    CMD_SEND_RR_DATA       = 0x006F,
    CMD_SEND_UNIT_DATA     = 0x0070,
    CMD_INDICATE_STATUS    = 0x0072,
    CMD_CANCEL             = 0x0073,
};

enum : uint32_t {
    ENCAP_OK          = 0x0000,
    ENCAP_BAD_COMMAND = 0x0001,
    ENCAP_NO_MEMORY   = 0x0002,
    ENCAP_BAD_DATA    = 0x0003,
    ENCAP_BAD_SESSION = 0x0064,
    ENCAP_BAD_LENGTH  = 0x0065,
    ENCAP_BAD_VERSION = 0x0069,
};

inline constexpr uint16_t PROTOCOL_VERSION = 1;

struct Header {
    uint16_t command = 0;
    uint16_t length  = 0;          // октетов данных за заголовком
    uint32_t session = 0;
    uint32_t status  = ENCAP_OK;
    uint8_t  context[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    uint32_t options = 0;
};

// Разобрать заголовок. Данные команды — p + HEADER_SIZE, h.length октетов;
// проверку того, что они пришли целиком, делает вызывающий.
bool parseHeader(const uint8_t* p, size_t n, Header& h);
void buildHeader(Bytes& o, const Header& h);
// Готовый пакет: заголовок (длина подставляется) + данные.
Bytes packet(uint16_t cmd, uint32_t session, const Bytes& data,
             const uint8_t context[8] = nullptr, uint32_t status = ENCAP_OK);
// Ответ на запрос: команда, сессия и контекст берутся из заголовка запроса.
Bytes reply(const Header& req, const Bytes& data, uint32_t status = ENCAP_OK);

// RegisterSession: версия протокола UINT + флаги UINT.
Bytes registerSessionData();
bool  parseRegisterSession(const uint8_t* p, size_t n, uint16_t& version, uint16_t& flags);

// -------------------------------------------------------------- CPF ---------
enum : uint16_t {
    ITEM_NULL_ADDR        = 0x0000,
    ITEM_LIST_IDENTITY    = 0x000C,
    ITEM_CONNECTED_ADDR   = 0x00A1,
    ITEM_CONNECTED_DATA   = 0x00B1,
    ITEM_UNCONNECTED_DATA = 0x00B2,
    ITEM_LIST_SERVICES    = 0x0100,
    ITEM_SOCKADDR_OT      = 0x8000,
    ITEM_SOCKADDR_TO      = 0x8001,
    ITEM_SEQUENCED_ADDR   = 0x8002,
};

struct CpfItem {
    uint16_t type = 0;
    Bytes    data;
};
bool parseCpf(const uint8_t* p, size_t n, std::vector<CpfItem>& items);
void buildCpf(Bytes& o, const std::vector<CpfItem>& items);

// Данные SendRRData / SendUnitData: описатель интерфейса UDINT = 0 (CIP),
// таймаут UINT в секундах, затем CPF.
Bytes sendRRData(const Bytes& cip, uint16_t timeoutS = 10);
bool  parseSendRRData(const uint8_t* p, size_t n, Bytes& cip);
Bytes sendUnitData(uint32_t connId, uint16_t seq, const Bytes& cip);
bool  parseSendUnitData(const uint8_t* p, size_t n, uint32_t& connId, uint16_t& seq, Bytes& cip);

// --------------------------------------------------------- ListIdentity -----
struct Identity {
    uint16_t    encapVersion = PROTOCOL_VERSION;
    uint32_t    ip   = 0;                 // хост-порядок, 0x0A000001 = 10.0.0.1
    uint16_t    port = TCP_PORT;
    uint16_t    vendor      = 0;
    uint16_t    deviceType  = 0;
    uint16_t    productCode = 0;
    uint8_t     major = 1, minor = 0;
    uint16_t    status = 0;
    uint32_t    serial = 0;
    std::string product;                  // SHORT_STRING, до 255 октетов
    uint8_t     state = 0xFF;             // 0xFF — не поддерживается
};
// Полные данные ответа: счётчик элементов = 1 и элемент 0x000C.
Bytes listIdentityData(const Identity& id);
bool  parseListIdentity(const uint8_t* p, size_t n, Identity& id);

// Ответ ListServices: элемент 0x0100 — версия UINT, флаги UINT, имя 16 октетов.
inline constexpr uint16_t SVC_CAP_CIP_TCP   = 0x0020;
inline constexpr uint16_t SVC_CAP_CIP_CLASS01 = 0x0100;
Bytes listServicesData(uint16_t capability = SVC_CAP_CIP_TCP);

// ------------------------------------------------------------- EPATH --------
enum : uint8_t {
    SEG_PORT     = 0x00,
    SEG_LOGICAL  = 0x20,
    SEG_NETWORK  = 0x40,
    SEG_SYMBOLIC = 0x60,
    SEG_DATA     = 0x80,
};
inline constexpr uint8_t SEG_ANSI_SYMBOL = 0x91;   // SEG_DATA | 0x11

void pathClass(Bytes& o, uint32_t v);
void pathInstance(Bytes& o, uint32_t v);
void pathAttribute(Bytes& o, uint32_t v);
void pathMember(Bytes& o, uint32_t v);
void pathConnPoint(Bytes& o, uint32_t v);
void pathSymbol(Bytes& o, const std::string& name);   // 91h len chars [pad]
// Порт маршрута: номер порта и адрес связи (для объединительной платы — слот).
void pathPort(Bytes& o, uint16_t port, const Bytes& link);
Bytes routeBackplane(uint8_t slot);                   // 01h slot

// Путь «класс, экземпляр [, атрибут]». Экземпляр пишется всегда (0 — уровень
// класса), атрибут — только если не 0 (нулевого атрибута в CIP нет).
Bytes pathTo(uint32_t cls, uint32_t instance = 1, uint32_t attr = 0);
// Символьный путь к тегу: «Tag», «Tag.Member», «Tag[3]», «Program:Main.Tag[1,2]».
// При неразборном имени возвращает false и заполняет why.
bool pathTag(const std::string& name, Bytes& out, std::string& why);

struct Path {
    bool     hasClass = false;     uint32_t cls = 0;
    bool     hasInstance = false;  uint32_t instance = 0;
    bool     hasAttribute = false; uint32_t attribute = 0;
    bool     hasMember = false;    uint32_t member = 0;
    bool     hasConnPoint = false; uint32_t connPoint = 0;
    std::vector<std::string> symbols;      // символьные сегменты по порядку
    std::vector<uint32_t>    members;      // индексы элементов массива
    std::string tag;                       // имя тега целиком: «Tag.Member[3]»
};
bool parsePath(const uint8_t* p, size_t n, Path& out);
std::string pathText(const Path& p);
std::string pathText(const uint8_t* p, size_t n);

// ------------------------------------------------- Message Router -----------
enum : uint8_t {
    SVC_GET_ATTR_ALL   = 0x01,
    SVC_SET_ATTR_ALL   = 0x02,
    SVC_GET_ATTR_LIST  = 0x03,
    SVC_SET_ATTR_LIST  = 0x04,
    SVC_RESET          = 0x05,
    SVC_START          = 0x06,
    SVC_STOP           = 0x07,
    SVC_CREATE         = 0x08,
    SVC_DELETE         = 0x09,
    SVC_MULTIPLE       = 0x0A,
    SVC_APPLY_ATTR     = 0x0D,
    SVC_GET_ATTR       = 0x0E,
    SVC_SET_ATTR       = 0x10,
    SVC_FIND_NEXT      = 0x11,
    SVC_FORWARD_CLOSE  = 0x4E,
    SVC_UNCONN_SEND    = 0x52,
    SVC_FORWARD_OPEN   = 0x54,
    SVC_GET_CONN_OWNER = 0x5A,
    SVC_LARGE_FWD_OPEN = 0x5B,
};
// Службы Logix (значения 0x52 и 0x4E совпадают с Unconnected_Send и
// Forward_Close — различаются по объекту, которому адресован запрос).
enum : uint8_t {
    SVC_READ_TAG        = 0x4C,
    SVC_WRITE_TAG       = 0x4D,
    SVC_READ_MOD_WRITE  = 0x4E,
    SVC_READ_TAG_FRAG   = 0x52,
    SVC_WRITE_TAG_FRAG  = 0x53,
    SVC_GET_INST_ATTRS  = 0x55,
};
inline constexpr uint8_t SVC_REPLY = 0x80;

// Общий статус CIP.
enum : uint8_t {
    ST_OK                   = 0x00,
    ST_CONNECTION_FAILURE   = 0x01,
    ST_RESOURCE_UNAVAILABLE = 0x02,
    ST_PATH_SEGMENT_ERROR   = 0x04,
    ST_PATH_UNKNOWN         = 0x05,
    ST_PARTIAL_TRANSFER     = 0x06,
    ST_SERVICE_NOT_SUPPORTED = 0x08,
    ST_INVALID_ATTR_VALUE   = 0x09,
    ST_OBJECT_STATE_CONFLICT = 0x0C,
    ST_ATTR_NOT_SETTABLE    = 0x0E,
    ST_PRIVILEGE_VIOLATION  = 0x0F,
    ST_REPLY_TOO_LARGE      = 0x11,
    ST_NOT_ENOUGH_DATA      = 0x13,
    ST_ATTR_NOT_SUPPORTED   = 0x14,
    ST_TOO_MUCH_DATA        = 0x15,
    ST_OBJECT_NOT_EXIST     = 0x16,
    ST_EMBEDDED_ERROR       = 0x1E,
    ST_VENDOR_ERROR         = 0x1F,
    ST_INVALID_PARAMETER    = 0x20,
    ST_PATH_SIZE_INVALID    = 0x26,
    ST_ATTR_NOT_GETTABLE    = 0x2C,
};

struct Request {
    uint8_t service = 0;
    Bytes   path;                 // уже закодированный EPATH
    Bytes   data;
};
void encRequest(Bytes& o, uint8_t service, const Bytes& path, const Bytes& data);
inline Bytes request(uint8_t service, const Bytes& path, const Bytes& data = {}) {
    Bytes o; encRequest(o, service, path, data); return o;
}
bool decRequest(const uint8_t* p, size_t n, Request& r);

struct Response {
    uint8_t  service = 0;         // уже без бита 0x80
    uint8_t  status  = ST_OK;
    std::vector<uint16_t> addStatus;
    Bytes    data;
};
void encResponse(Bytes& o, uint8_t service, uint8_t status, const Bytes& data,
                 const std::vector<uint16_t>& addStatus = {});
inline Bytes response(uint8_t service, uint8_t status, const Bytes& data = {}) {
    Bytes o; encResponse(o, service, status, data); return o;
}
bool decResponse(const uint8_t* p, size_t n, Response& r);

// Unconnected_Send: обёртка к объекту Connection Manager (20 06 24 01).
inline constexpr uint8_t TICK_PRIORITY = 0x0A;   // как у libplctag и pycomm3
inline constexpr uint8_t TICK_COUNT    = 0x0E;
Bytes unconnectedSend(const Bytes& embedded, const Bytes& route,
                      uint8_t tick = TICK_PRIORITY, uint8_t ticks = TICK_COUNT);
bool  parseUnconnectedSend(const uint8_t* p, size_t n, Bytes& embedded, Bytes& route);

// Multiple_Service_Packet: данные запроса/ответа к Message Router (20 02 24 01).
Bytes multipleData(const std::vector<Bytes>& parts);
bool  parseMultiple(const uint8_t* p, size_t n, std::vector<Bytes>& parts);

// Get_Attribute_List: счётчик и номера атрибутов; в ответе на каждый атрибут
// номер, статус, нулевой октет и значение (только при статусе 0).
Bytes attrListData(const std::vector<uint16_t>& attrs);
bool  parseAttrListData(const uint8_t* p, size_t n, std::vector<uint16_t>& attrs);
struct AttrResult {
    uint16_t attr = 0;
    uint8_t  status = ST_OK;
    Bytes    value;              // только при status == ST_OK
};
Bytes attrListReply(const std::vector<AttrResult>& res);

// -------------------------------------------------------- Объекты CIP -------
enum : uint16_t {
    CLASS_IDENTITY    = 0x01,
    CLASS_MSG_ROUTER  = 0x02,
    CLASS_ASSEMBLY    = 0x04,
    CLASS_CONN_MGR    = 0x06,
    CLASS_SYMBOL      = 0x6B,     // Logix: список тегов
    CLASS_TEMPLATE    = 0x6C,
    CLASS_TCPIP       = 0xF5,
    CLASS_ETH_LINK    = 0xF6,
};
const char* className(uint16_t cls);          // "" — нет подписи

// Атрибуты экземпляра Identity.
enum : uint16_t {
    IDENT_VENDOR = 1, IDENT_DEVICE_TYPE = 2, IDENT_PRODUCT_CODE = 3,
    IDENT_REVISION = 4, IDENT_STATUS = 5, IDENT_SERIAL = 6, IDENT_PRODUCT_NAME = 7,
};
// Атрибуты экземпляра Assembly: 3 — данные, 4 — их размер.
enum : uint16_t { ASM_DATA = 3, ASM_SIZE = 4 };
// Атрибуты класса (одинаковы у Identity, Message Router, Connection Manager).
enum : uint16_t {
    CLSATTR_REVISION = 1, CLSATTR_MAX_INSTANCE = 2, CLSATTR_NUM_INSTANCES = 3,
    CLSATTR_OPT_ATTRS = 4, CLSATTR_OPT_SERVICES = 5,
    CLSATTR_MAX_CLASS_ATTR = 6, CLSATTR_MAX_INST_ATTR = 7,
};

// ----------------------------------------------------- Типы данных CIP ------
enum : uint16_t {
    T_BOOL = 0xC1, T_SINT = 0xC2, T_INT = 0xC3, T_DINT = 0xC4, T_LINT = 0xC5,
    T_USINT = 0xC6, T_UINT = 0xC7, T_UDINT = 0xC8, T_ULINT = 0xC9,
    T_REAL = 0xCA, T_LREAL = 0xCB, T_STIME = 0xCC, T_DATE = 0xCD,
    T_TIME_OF_DAY = 0xCE, T_DATE_AND_TIME = 0xCF, T_STRING = 0xD0,
    T_BYTE = 0xD1, T_WORD = 0xD2, T_DWORD = 0xD3, T_LWORD = 0xD4,
    T_STRING2 = 0xD5, T_FTIME = 0xD6, T_LTIME = 0xD7, T_ITIME = 0xD8,
    T_STRINGN = 0xD9, T_SHORT_STRING = 0xDA, T_TIME = 0xDB, T_EPATH = 0xDC,
    T_ENGUNIT = 0xDD, T_STRINGI = 0xDE,
    T_STRUCT = 0x02A0,            // Logix: сокращённая структура, за кодом — handle
};

int  typeSize(uint16_t t);              // октетов; -1 — переменная длина
bool typeSigned(uint16_t t);
bool typeReal(uint16_t t);
const char* typeName(uint16_t t);       // "" — нет подписи
std::string typeText(uint16_t t);       // имя или «тип 0xNN»

// Значение одного элемента из октетов (младший вперёд) и обратно.
bool decodeValue(uint16_t type, const uint8_t* p, size_t n, double& out);
bool encodeValue(uint16_t type, double v, Bytes& o);
std::string valueText(uint16_t type, const uint8_t* p, size_t n);

// STRING (UINT длина) и SHORT_STRING (USINT длина).
void encString(Bytes& o, const std::string& s);
void encShortString(Bytes& o, const std::string& s);

// ---------------------------------------------------------- Logix-теги ------
// Read Tag: после пути — число элементов UINT. В ответе тип (2 октета; для
// структуры 4: A0 02 + handle), затем данные элементов.
Bytes readTag(const Bytes& path, uint16_t elements = 1);
Bytes readTagFrag(const Bytes& path, uint16_t elements, uint32_t byteOffset);
Bytes writeTag(const Bytes& path, uint16_t type, uint16_t elements, const Bytes& data);
Bytes writeTagFrag(const Bytes& path, uint16_t type, uint16_t elements,
                   uint32_t byteOffset, const Bytes& data);
// Read_Modify_Write — запись отдельных битов: размер маски UINT, маска OR, маска AND.
Bytes readModifyWrite(const Bytes& path, const Bytes& orMask, const Bytes& andMask);
// Список тегов: Get_Instance_Attribute_List к классу 0x6B. Экземпляр в пути —
// номер, с которого продолжать (в первом запросе 0).
Bytes getInstanceAttrs(uint32_t startInstance, const std::vector<uint16_t>& attrs);

// Одна запись ответа при наборе атрибутов {1, 2}: номер экземпляра, имя тега и
// слово типа. Именно такой набор выбран нарочно: номера идут по возрастанию, и
// вопрос «в каком порядке прибор кладёт значения — как просили или по номеру» —
// единственный, на который открытые источники отвечают неуверенно, — просто
// не возникает.
struct SymbolEntry {
    uint32_t    instance = 0;
    std::string name;
    uint16_t    symbolType = 0;
};
bool parseSymbolList(const uint8_t* p, size_t n, std::vector<SymbolEntry>& out);

// Слово типа тега (атрибут 2 класса 0x6B).
inline bool     symbolIsStruct(uint16_t t) { return (t & 0x8000) != 0; }
inline bool     symbolIsSystem(uint16_t t) { return (t & 0x1000) != 0; }
inline unsigned symbolDims(uint16_t t)     { return unsigned((t & 0x6000) >> 13); }
inline uint16_t symbolTemplate(uint16_t t) { return uint16_t(t & 0x0FFF); }
inline uint16_t symbolAtomic(uint16_t t)   { return uint16_t(t & 0x00FF); }

struct CipValue {
    uint16_t type   = 0;          // код типа; T_STRUCT — структура
    uint16_t handle = 0;          // handle структуры при type == T_STRUCT
    Bytes    data;
};
bool parseTagValue(const uint8_t* p, size_t n, CipValue& v);
// Заголовок типа для записи: 2 октета или 4 для структуры.
void encTypeHeader(Bytes& o, uint16_t type, uint16_t handle);

// Запись отдельного бита: маски OR/AND размером элемента. bitsSize — октетов.
void bitMasks(size_t bitsSize, unsigned bit, bool value, Bytes& orMask, Bytes& andMask);

// ----------------------------------------------------------- Подписи -------
const char* commandName(uint16_t cmd);
const char* encapStatusName(uint32_t st);
std::string encapStatusText(uint32_t st);
const char* statusName(uint8_t st);              // общий статус CIP
std::string statusText(uint8_t st);
const char* serviceName(uint8_t svc);            // без бита 0x80
const char* itemName(uint16_t type);

// Расшифровка пакета EtherNet/IP целиком для монитора.
std::string packetText(const uint8_t* p, size_t n);

}  // namespace eip
}  // namespace mb
