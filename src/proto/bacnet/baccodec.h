// BACnet (ANSI/ASHRAE 135, ISO 16484-5) — кодирование от байта до службы.
//
// Слои снизу вверх:
//   BVLL   (приложение J, BACnet/IP) — 4 октета: тип 81h, функция, длина всего
//          сообщения вместе с заголовком. Обычная посылка — Original-Unicast
//          (0Ah) или Original-Broadcast (0Bh); от BBMD приходит Forwarded-NPDU
//          (04h), в нём перед NPDU лежит адрес исходного отправителя (IP и порт).
//   NPDU   — версия 1, управляющий октет, при необходимости адреса DNET/DADR и
//          SNET/SADR (маршрутизация между сетями) и счётчик переходов.
//   APDU   — тип PDU в старшей тетраде первого октета: запрос с подтверждением,
//          без подтверждения, простое и сложное подтверждение, ошибка, отказ
//          (Reject), прерывание (Abort).
//   службы — поля с тегами: прикладные (тип значения — в теге) и контекстные
//          (номер поля — в теге), составные значения — между открывающим и
//          закрывающим тегом.
//
// Сверено с исходниками bacpypes (basetypes.py, apdu.py, bvll.py — MIT) и
// bacnet-stack (bacenum.h, npdu.c, bacdcode.c) — только как со справочником
// номеров и раскладок; код свой. В каждой сверке была заведомо неверная
// проверочная цифра — все пойманы.
//
// Сегментация не поддерживается (честно объявляется noSegmentation): всё, что
// не влезает в одну APDU, получает Abort «segmentation not supported».
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace mb {
namespace bac {

using Bytes = std::vector<uint8_t>;

inline constexpr uint16_t DEFAULT_PORT = 47808;   // BAC0h

// ------------------------------------------------------------------ BVLL ----
inline constexpr uint8_t BVLL_TYPE = 0x81;
enum : uint8_t {
    BVLC_RESULT                = 0x00,
    BVLC_WRITE_BDT             = 0x01,
    BVLC_READ_BDT              = 0x02,
    BVLC_READ_BDT_ACK          = 0x03,
    BVLC_FORWARDED_NPDU        = 0x04,
    BVLC_REGISTER_FD           = 0x05,
    BVLC_READ_FDT              = 0x06,
    BVLC_READ_FDT_ACK          = 0x07,
    BVLC_DELETE_FDT_ENTRY      = 0x08,
    BVLC_DISTRIBUTE_BROADCAST  = 0x09,
    BVLC_ORIGINAL_UNICAST      = 0x0A,
    BVLC_ORIGINAL_BROADCAST    = 0x0B,
};

// Разобрать BVLL. npduOff — где начинается NPDU; для Forwarded-NPDU fwdIp и
// fwdPort — адрес исходного отправителя (IP в порядке октетов линии: первый
// октет — старший).
bool parseBvll(const uint8_t* p, size_t n, uint8_t& func, size_t& npduOff,
               uint32_t& fwdIp, uint16_t& fwdPort);
Bytes buildBvll(uint8_t func, const Bytes& npdu);

// ------------------------------------------------------------------ NPDU ----
struct Npdu {
    bool     netMsg      = false;   // сетевое сообщение, а не APDU
    bool     expectReply = false;
    uint8_t  priority    = 0;       // 0 — обычное … 3 — жизнеобеспечение
    bool     hasDst = false;
    uint16_t dnet   = 0;            // 0xFFFF — всем сетям
    Bytes    dadr;                  // пусто — широковещательно в сети dnet
    uint8_t  hop    = 255;
    bool     hasSrc = false;
    uint16_t snet   = 0;
    Bytes    sadr;
    uint8_t  msgType = 0;           // только для сетевых сообщений
    uint16_t vendor  = 0;           // для сообщений 80h и выше
};

bool parseNpdu(const uint8_t* p, size_t n, Npdu& out, size_t& apduOff);
void buildNpdu(Bytes& out, const Npdu& n);

// ------------------------------------------------------------------ APDU ----
enum : uint8_t {
    PDU_CONFIRMED   = 0,
    PDU_UNCONFIRMED = 1,
    PDU_SIMPLE_ACK  = 2,
    PDU_COMPLEX_ACK = 3,
    PDU_SEGMENT_ACK = 4,
    PDU_ERROR       = 5,
    PDU_REJECT      = 6,
    PDU_ABORT       = 7,
};

// Службы с подтверждением — те, что нужны базовому набору.
enum : uint8_t {
    SC_CONFIRMED_COV_NOTIFICATION = 1,
    SC_SUBSCRIBE_COV              = 5,
    SC_READ_PROPERTY              = 12,
    SC_READ_PROPERTY_MULTIPLE     = 14,
    SC_WRITE_PROPERTY             = 15,
    SC_WRITE_PROPERTY_MULTIPLE    = 16,
};
// Службы без подтверждения.
enum : uint8_t {
    SU_I_AM             = 0,
    SU_I_HAVE           = 1,
    SU_COV_NOTIFICATION = 2,
    SU_WHO_HAS          = 7,
    SU_WHO_IS           = 8,
};

// Номера битов свойства protocolServicesSupported (BACnetServicesSupported —
// нумерация своя, не совпадает с номерами служб).
enum : uint8_t {
    SS_CONFIRMED_COV   = 1,
    SS_SUBSCRIBE_COV   = 5,
    SS_READ_PROPERTY   = 12,
    SS_RPM             = 14,
    SS_WRITE_PROPERTY  = 15,
    SS_I_AM            = 26,
    SS_UNCONFIRMED_COV = 28,
    SS_WHO_IS          = 34,
    SS_BITS            = 41,   // длина строки битов: до writeGroup (40) включительно
};

struct Apdu {
    uint8_t type     = 0;       // PDU_*
    bool    seg      = false;   // сегментированное сообщение
    bool    more     = false;
    bool    sa       = false;   // запрашивающий принимает сегментированный ответ
    bool    srv      = false;   // Abort от сервера / SegmentACK от сервера
    uint8_t maxSegs  = 0;
    uint8_t maxApdu  = 0;       // код 0…5
    uint8_t invokeId = 0;
    uint8_t seq = 0, window = 0;
    uint8_t service  = 0;
    uint8_t reason   = 0;       // Reject, Abort
    const uint8_t* data = nullptr;   // поля службы
    size_t  len = 0;
};

bool     parseApdu(const uint8_t* p, size_t n, Apdu& out);
uint32_t maxApduFromCode(uint8_t code);   // 0 → 50 … 5 → 1476
uint8_t  maxApduCode(uint32_t octets);    // обратное, с округлением вниз

void apduConfirmed  (Bytes& o, uint8_t invokeId, uint8_t service, uint8_t maxApduCode);
void apduUnconfirmed(Bytes& o, uint8_t service);
void apduSimpleAck  (Bytes& o, uint8_t invokeId, uint8_t service);
void apduComplexAck (Bytes& o, uint8_t invokeId, uint8_t service);
void apduError      (Bytes& o, uint8_t invokeId, uint8_t service, uint32_t cls, uint32_t code);
void apduReject     (Bytes& o, uint8_t invokeId, uint8_t reason);
void apduAbort      (Bytes& o, uint8_t invokeId, bool server, uint8_t reason);

// --------------------------------------------------------------- Объекты ----
enum ObjType : uint16_t {
    OT_ANALOG_INPUT       = 0,
    OT_ANALOG_OUTPUT      = 1,
    OT_ANALOG_VALUE       = 2,
    OT_BINARY_INPUT       = 3,
    OT_BINARY_OUTPUT      = 4,
    OT_BINARY_VALUE       = 5,
    OT_DEVICE             = 8,
    OT_MULTISTATE_INPUT   = 13,
    OT_MULTISTATE_OUTPUT  = 14,
    OT_MULTISTATE_VALUE   = 19,
};
inline constexpr uint16_t OT_BITS = 60;          // длина строки protocolObjectTypesSupported
inline constexpr uint32_t INSTANCE_MAX = 0x3FFFFF;   // 4194303: «любой прибор»

constexpr uint32_t objId(uint16_t type, uint32_t inst) {
    return (uint32_t(type & 0x3FF) << 22) | (inst & INSTANCE_MAX);
}
inline uint16_t objType(uint32_t o)     { return uint16_t(o >> 22); }
inline uint32_t objInstance(uint32_t o) { return o & INSTANCE_MAX; }

enum PropId : uint32_t {
    PROP_ACTIVE_TEXT            = 4,
    PROP_APDU_TIMEOUT           = 11,
    PROP_APP_SOFTWARE_VERSION   = 12,
    PROP_ALL                    = 8,
    PROP_COV_INCREMENT          = 22,
    PROP_DESCRIPTION            = 28,
    PROP_DEVICE_ADDRESS_BINDING = 30,
    PROP_EVENT_STATE            = 36,
    PROP_FIRMWARE_REVISION      = 44,
    PROP_INACTIVE_TEXT          = 46,
    PROP_LOCAL_DATE             = 56,
    PROP_LOCAL_TIME             = 57,
    PROP_MAX_APDU_LENGTH        = 62,
    PROP_MAX_PRES_VALUE         = 65,
    PROP_MIN_PRES_VALUE         = 69,
    PROP_MODEL_NAME             = 70,
    PROP_NUMBER_OF_APDU_RETRIES = 73,
    PROP_NUMBER_OF_STATES       = 74,
    PROP_OBJECT_IDENTIFIER      = 75,
    PROP_OBJECT_LIST            = 76,
    PROP_OBJECT_NAME            = 77,
    PROP_OBJECT_TYPE            = 79,
    PROP_OUT_OF_SERVICE         = 81,
    PROP_POLARITY               = 84,
    PROP_PRESENT_VALUE          = 85,
    PROP_PRIORITY_ARRAY         = 87,
    PROP_PROTOCOL_OBJECT_TYPES  = 96,
    PROP_PROTOCOL_SERVICES      = 97,
    PROP_PROTOCOL_VERSION       = 98,
    PROP_RELIABILITY            = 103,
    PROP_RELINQUISH_DEFAULT     = 104,
    PROP_RESOLUTION             = 106,
    PROP_SEGMENTATION           = 107,
    PROP_STATE_TEXT             = 110,
    PROP_STATUS_FLAGS           = 111,
    PROP_SYSTEM_STATUS          = 112,
    PROP_UNITS                  = 117,
    PROP_VENDOR_IDENTIFIER      = 120,
    PROP_VENDOR_NAME            = 121,
    PROP_PROTOCOL_REVISION      = 139,
    PROP_DATABASE_REVISION      = 155,
    PROP_PROPERTY_LIST          = 371,
};
inline constexpr uint32_t NO_INDEX = 0xFFFFFFFFu;

// Сегментация (BACnetSegmentation).
enum : uint8_t { SEG_BOTH = 0, SEG_TRANSMIT = 1, SEG_RECEIVE = 2, SEG_NONE = 3 };

// Биты statusFlags: inAlarm, fault, overridden, outOfService.
enum : uint8_t { SF_IN_ALARM = 0, SF_FAULT = 1, SF_OVERRIDDEN = 2, SF_OUT_OF_SERVICE = 3 };

// ---------------------------------------------------- Ошибки и отказы -------
enum : uint32_t {
    EC_DEVICE = 0, EC_OBJECT = 1, EC_PROPERTY = 2, EC_RESOURCES = 3,
    EC_SECURITY = 4, EC_SERVICES = 5, EC_VT = 6, EC_COMMUNICATION = 7,
};
enum : uint32_t {
    ERR_OTHER                       = 0,
    ERR_INCONSISTENT_PARAMETERS     = 7,
    ERR_INVALID_DATA_TYPE           = 9,
    ERR_SERVICE_REQUEST_DENIED      = 29,
    ERR_UNKNOWN_OBJECT              = 31,
    ERR_UNKNOWN_PROPERTY            = 32,
    ERR_UNSUPPORTED_OBJECT_TYPE     = 36,
    ERR_VALUE_OUT_OF_RANGE          = 37,
    ERR_WRITE_ACCESS_DENIED         = 40,
    ERR_INVALID_ARRAY_INDEX         = 42,
    ERR_OPTIONAL_NOT_SUPPORTED      = 45,
    ERR_PROPERTY_IS_NOT_AN_ARRAY    = 50,
};
enum : uint8_t {
    REJ_OTHER = 0, REJ_BUFFER_OVERFLOW = 1, REJ_INCONSISTENT_PARAMETERS = 2,
    REJ_INVALID_PARAMETER_TYPE = 3, REJ_INVALID_TAG = 4, REJ_MISSING_PARAMETER = 5,
    REJ_OUT_OF_RANGE = 6, REJ_TOO_MANY_ARGUMENTS = 7, REJ_UNDEFINED_ENUMERATION = 8,
    REJ_UNRECOGNIZED_SERVICE = 9,
};
enum : uint8_t {
    ABORT_OTHER = 0, ABORT_BUFFER_OVERFLOW = 1, ABORT_INVALID_APDU_IN_STATE = 2,
    ABORT_PREEMPTED = 3, ABORT_SEGMENTATION_NOT_SUPPORTED = 4, ABORT_SECURITY_ERROR = 5,
    ABORT_INSUFFICIENT_SECURITY = 6, ABORT_WINDOW_SIZE = 7, ABORT_APP_EXCEEDED_REPLY_TIME = 8,
    ABORT_OUT_OF_RESOURCES = 9, ABORT_TSM_TIMEOUT = 10, ABORT_APDU_TOO_LONG = 11,
};

// ------------------------------------------------------------ Единицы -------
enum : uint16_t { UNITS_NONE = 95 };
struct UnitInfo { uint16_t id; const char* text; };
// Сверенный набор единиц: код и русская подпись. Прочие коды показываются
// числом — выдумывать им подписи нельзя.
const std::vector<UnitInfo>& unitList();
const char* unitText(uint16_t id);       // "" — нет подписи

// --------------------------------------------------------------- Теги -------
enum : uint8_t {
    AT_NULL = 0, AT_BOOL = 1, AT_UNSIGNED = 2, AT_SIGNED = 3, AT_REAL = 4,
    AT_DOUBLE = 5, AT_OCTETS = 6, AT_STRING = 7, AT_BITS = 8, AT_ENUM = 9,
    AT_DATE = 10, AT_TIME = 11, AT_OBJID = 12,
};

// Кодирование. Прикладные значения — app*, контекстные — ctx*.
void encTag(Bytes& o, uint8_t num, bool ctx, uint32_t len);
void encOpen (Bytes& o, uint8_t num);
void encClose(Bytes& o, uint8_t num);
void appNull(Bytes& o);
void appBool(Bytes& o, bool v);
void appUnsigned(Bytes& o, uint32_t v);
void appSigned(Bytes& o, int32_t v);
void appReal(Bytes& o, float v);
void appDouble(Bytes& o, double v);
void appOctets(Bytes& o, const Bytes& v);
void appString(Bytes& o, const std::string& utf8);
void appBits(Bytes& o, const std::vector<bool>& bits);
void appEnum(Bytes& o, uint32_t v);
void appDate(Bytes& o, const uint8_t d[4]);   // год-1900, месяц, день, день недели
void appTime(Bytes& o, const uint8_t t[4]);   // часы, минуты, секунды, сотые
void appObjId(Bytes& o, uint32_t v);
void ctxUnsigned(Bytes& o, uint8_t num, uint32_t v);
void ctxEnum(Bytes& o, uint8_t num, uint32_t v);
void ctxObjId(Bytes& o, uint8_t num, uint32_t v);
void ctxBool(Bytes& o, uint8_t num, bool v);

// Разбор тегов.
struct Tag {
    uint8_t  num   = 0;
    bool     ctx   = false;
    bool     open  = false;
    bool     close = false;
    uint32_t len   = 0;     // у прикладного Boolean здесь само значение
    size_t   hdr   = 0;     // длина заголовка тега
};

class Reader {
public:
    Reader(const uint8_t* p, size_t n) : p_(p), n_(n) {}
    bool atEnd() const { return pos_ >= n_; }
    bool ok() const { return ok_; }
    size_t pos() const { return pos_; }
    const uint8_t* here() const { return p_ + pos_; }
    size_t left() const { return pos_ < n_ ? n_ - pos_ : 0; }

    bool peek(Tag& t) const;
    bool next(Tag& t);                         // заголовок; содержимое — take()
    bool take(size_t n, const uint8_t*& out);  // n октетов содержимого
    bool fail() { ok_ = false; return false; }

    // Контекстное поле num следующим? (без продвижения)
    bool isCtx(uint8_t num) const;
    bool isOpen(uint8_t num) const;
    bool isClose(uint8_t num) const;

    bool ctxUnsigned(uint8_t num, uint32_t& v);
    bool ctxEnum(uint8_t num, uint32_t& v) { return ctxUnsigned(num, v); }
    bool ctxObjId(uint8_t num, uint32_t& v);
    bool ctxBool(uint8_t num, bool& v);
    bool open(uint8_t num);
    bool close(uint8_t num);
    // Всё между открывающим и закрывающим тегом num — как есть, со вложенными.
    bool enclosed(uint8_t num, Bytes& raw);

private:
    const uint8_t* p_;
    size_t n_;
    size_t pos_ = 0;
    bool ok_ = true;
};

// Одно прикладное значение.
struct AppValue {
    uint8_t     tag = AT_NULL;
    bool        b   = false;
    uint32_t    u   = 0;      // Unsigned, Enumerated, ObjectId
    int32_t     i   = 0;
    double      r   = 0.0;    // Real, Double
    std::string s;            // CharacterString (UTF-8)
    Bytes       raw;          // OctetString
    std::vector<bool> bits;
    uint8_t     dt[4] = {0, 0, 0, 0};   // Date, Time
};

bool readApp(Reader& r, AppValue& v);
// Разобрать последовательность прикладных значений (значение свойства).
bool decodeValues(const Bytes& raw, std::vector<AppValue>& out);
// Число из значения: Real, Double, Unsigned, Signed, Enumerated, Boolean.
bool appNumber(const AppValue& v, double& out);
std::string appText(const AppValue& v);
std::string valuesText(const Bytes& raw);

// --------------------------------------------------------------- Службы -----
struct WhoIs {
    bool     range = false;
    uint32_t low = 0, high = 0;
};
void encWhoIs(Bytes& o, const WhoIs& w);
bool decWhoIs(const uint8_t* p, size_t n, WhoIs& w);

struct IAm {
    uint32_t device  = 0;     // идентификатор объекта Device
    uint32_t maxApdu = 1476;
    uint32_t segmentation = SEG_NONE;
    uint32_t vendor  = 0;
};
void encIAm(Bytes& o, const IAm& a);
bool decIAm(const uint8_t* p, size_t n, IAm& a);

struct PropRef {
    uint32_t prop  = PROP_PRESENT_VALUE;
    uint32_t index = NO_INDEX;
};

struct ReadProp {
    uint32_t obj = 0;
    PropRef  ref;
};
void encReadProp(Bytes& o, const ReadProp& rp);
bool decReadProp(const uint8_t* p, size_t n, ReadProp& rp);

struct ReadPropAck {
    uint32_t obj = 0;
    PropRef  ref;
    Bytes    value;           // закодированные прикладные значения
};
void encReadPropAck(Bytes& o, const ReadPropAck& a);
bool decReadPropAck(const uint8_t* p, size_t n, ReadPropAck& a);

struct WriteProp {
    uint32_t obj = 0;
    PropRef  ref;
    Bytes    value;
    uint8_t  priority = 0;    // 0 — не указан; 1…16
};
void encWriteProp(Bytes& o, const WriteProp& w);
bool decWriteProp(const uint8_t* p, size_t n, WriteProp& w);

struct ReadAccessSpec {
    uint32_t obj = 0;
    std::vector<PropRef> props;
};
void encRpm(Bytes& o, const std::vector<ReadAccessSpec>& specs);
bool decRpm(const uint8_t* p, size_t n, std::vector<ReadAccessSpec>& specs);

struct ReadResult {
    PropRef  ref;
    bool     ok = true;
    Bytes    value;
    uint32_t errClass = 0, errCode = 0;
};
struct ReadAccessResult {
    uint32_t obj = 0;
    std::vector<ReadResult> results;
};
void encRpmAckOne(Bytes& o, const ReadAccessResult& r);   // один объект — для счёта длины
bool decRpmAck(const uint8_t* p, size_t n, std::vector<ReadAccessResult>& out);

struct SubscribeCov {
    uint32_t processId = 0;
    uint32_t obj = 0;
    bool     cancel = false;       // нет полей [2] и [3] — отмена подписки
    bool     confirmed = false;
    uint32_t lifetime = 0;         // секунды; 0 — бессрочно
    bool     hasLifetime = false;
};
void encSubscribeCov(Bytes& o, const SubscribeCov& s);
bool decSubscribeCov(const uint8_t* p, size_t n, SubscribeCov& s);

struct PropValue {
    PropRef  ref;
    Bytes    value;
    uint8_t  priority = 0;
};
struct CovNotification {
    uint32_t processId = 0;
    uint32_t device = 0;
    uint32_t obj = 0;
    uint32_t timeRemaining = 0;
    std::vector<PropValue> values;
};
void encCovNotification(Bytes& o, const CovNotification& c);
bool decCovNotification(const uint8_t* p, size_t n, CovNotification& c);

struct ErrorInfo { uint32_t cls = 0, code = 0; };
bool decError(const uint8_t* p, size_t n, ErrorInfo& e);

// ------------------------------------------------------------- Подписи ------
const char* objTypeName(uint16_t t);    // "analog-input"
const char* objTypeShort(uint16_t t);   // "AI"
std::string objIdText(uint32_t o);      // "AI 3", "device 1234"
const char* propName(uint32_t p);       // "present-value"; "" — нет подписи
std::string propText(uint32_t p);       // имя или число
const char* errorClassName(uint32_t c);
const char* errorCodeName(uint32_t c);
const char* rejectName(uint8_t r);
const char* abortName(uint8_t r);
const char* confirmedName(uint8_t s);
const char* unconfirmedName(uint8_t s);
std::string errorText(uint32_t cls, uint32_t code);

// Расшифровка сообщения BACnet/IP целиком (BVLL + NPDU + APDU) для монитора.
std::string packetText(const uint8_t* p, size_t n);

}  // namespace bac
}  // namespace mb
