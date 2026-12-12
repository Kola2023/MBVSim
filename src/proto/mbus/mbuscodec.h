// M-Bus (EN 13757-2, EN 13757-3) — прикладной уровень: заголовок ответа и
// записи данных.
//
// Канальный уровень у M-Bus — тот же FT1.2, что у МЭК 101, с однооктетным
// адресом: одиночный символ E5, кадр 10 C A CS 16 и кадр 68 L L 68 C A CI … CS 16.
// Поэтому кадры разбирает и собирает `iec/ft12.*`, а здесь только то, что
// лежит внутри: поле CI и за ним — либо заголовок ответа с записями, либо
// команда (выбор по вторичному адресу, отправка данных, сброс).
//
// Запись данных — это пара «что» и «сколько»:
//   DIF [DIFE…]   как закодировано число (целое, BCD, float), функция (текущее,
//                 максимум, минимум, при ошибке), номер хранения (архив),
//                 тариф и подъединица;
//   VIF [VIFE…]   что это за величина и в каких единицах с каким множителем;
//   данные        само число, младший октет первым.
//
// Сверено с: документацией M-Bus (m-bus.com, разделы 5–8: поле C, адреса,
// CI, заголовок, DIF/DIFE, таблица основных VIF, тип G), техническим описанием
// модуля M-Bus Kamstrup MULTICAL 602 (раскладка типа F по битам, принимаемые
// команды) и описанием прикладного уровня Chipkin (DIFE, выбор по вторичному
// адресу, многотелеграммное чтение). Что сверить не удалось — расширенные
// таблицы VIF (FB, FD) и режим 2 (старший октет первым), — разбирается по
// структуре и честно показывается кодом, а не угадывается.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mb {
namespace mbus {

// --------------------------------------------------------- Поле C ----------
// Значения — с установленным FCV там, где он есть; FCB добавляется отдельно.
inline constexpr uint8_t C_SND_NKE = 0x40;   // сброс канала прибора
inline constexpr uint8_t C_SND_UD  = 0x53;   // данные прибору (| FCB)
inline constexpr uint8_t C_REQ_UD2 = 0x5B;   // запрос данных класса 2 (| FCB)
inline constexpr uint8_t C_REQ_UD1 = 0x5A;   // запрос данных класса 1 (| FCB)
inline constexpr uint8_t C_RSP_UD  = 0x08;   // ответ прибора (| ACD | DFC)
inline constexpr uint8_t C_FCB     = 0x20;

// --------------------------------------------------------- Адреса ----------
inline constexpr uint8_t ADDR_UNCONFIGURED = 0;     // заводской, не настроен
inline constexpr uint8_t ADDR_MAX_PRIMARY  = 250;
inline constexpr uint8_t ADDR_NETWORK      = 253;   // адресован выбранный по вторичному
inline constexpr uint8_t ADDR_BCAST_REPLY  = 254;   // всем, с ответом (для проверки)
inline constexpr uint8_t ADDR_BCAST        = 255;   // всем, без ответа

// --------------------------------------------------------- Поле CI ---------
enum Ci : uint8_t {
    CI_APP_RESET   = 0x50,
    CI_DATA_SEND   = 0x51,
    CI_SELECT      = 0x52,
    CI_SYNC_ACTION = 0x54,
    CI_DATA_SEND_M2 = 0x55,   // режим 2: старший октет первым
    CI_SELECT_M2   = 0x56,
    CI_BAUD_300    = 0xB8,    // … 0xBF — 38400
    CI_BAUD_38400  = 0xBF,

    CI_RSP_ERROR   = 0x70,
    CI_RSP_ALARM   = 0x71,
    CI_RSP_VARIABLE = 0x72,   // переменная структура, режим 1 — основной случай
    CI_RSP_FIXED   = 0x73,
    CI_RSP_VARIABLE_M2 = 0x76,
    CI_RSP_FIXED_M2 = 0x77,
};
const char* ciName(uint8_t ci);
// Скорость для CI B8…BF; 0 — это не команда смены скорости.
uint32_t ciBaud(uint8_t ci);

// ------------------------------------------------- Заголовок ответа -------
// Первые 12 октетов ответа с CI 72h. Номер хранится как число: на линии он
// идёт восемью цифрами BCD, младший октет первым.
struct Header {
    uint32_t id        = 0;       // 0…99999999
    uint16_t man       = 0;       // код изготовителя, три буквы
    uint8_t  version   = 0;
    uint8_t  medium    = 0;
    uint8_t  access    = 0;       // номер доступа, растёт на каждый ответ
    uint8_t  status    = 0;
    uint16_t signature = 0;
};
inline constexpr size_t kHeaderLen = 12;

bool parseHeader(const uint8_t* p, size_t n, Header& h, std::string& err);
void buildHeader(const Header& h, uint8_t out[kHeaderLen]);

// Вторичный адрес для выбора прибора (CI 52h): те же первые 8 октетов, что в
// заголовке. Подстановочные знаки — цифра F в номере, FFFFh у изготовителя,
// FFh у версии и среды.
struct Selection {
    uint8_t  id[4]   = {0xFF, 0xFF, 0xFF, 0xFF};   // BCD, младший октет первым
    uint16_t man     = 0xFFFF;
    uint8_t  version = 0xFF;
    uint8_t  medium  = 0xFF;
};
inline constexpr size_t kSelectionLen = 8;

// Маска из строки в 8 символов: цифры и F (любая цифра). "1234FFFF".
bool selectionFromMask(const std::string& mask, Selection& s);
std::string selectionMask(const Selection& s);
Selection selectionExact(uint32_t id, uint16_t man, uint8_t version, uint8_t medium);
void buildSelection(const Selection& s, uint8_t out[kSelectionLen]);
bool parseSelection(const uint8_t* p, size_t n, Selection& s);
// Подходит ли прибор под выбор — с учётом подстановочных знаков.
bool selectionMatches(const Selection& s, uint32_t id, uint16_t man, uint8_t version,
                      uint8_t medium);

// ------------------------------------------ Изготовитель, среда, BCD ------
// Три латинские буквы A…Z в 15 битах: (c1-64)·32·32 + (c2-64)·32 + (c3-64).
uint16_t manEncode(const std::string& three);   // 0 — строка негодна
std::string manDecode(uint16_t code);
bool manValid(const std::string& three);

const char* mediumName(uint8_t medium);

// Число из BCD, младший октет первым. ok = false, если встретилась не цифра.
uint64_t bcdDecode(const uint8_t* p, size_t n, bool& ok);
void     bcdEncode(uint64_t v, uint8_t* out, size_t n);

// ------------------------------------------------------ Поле DIF ----------
// Младшие 4 бита — как закодированы данные.
enum DataCode : uint8_t {
    DC_NONE     = 0x0,
    DC_INT8     = 0x1,
    DC_INT16    = 0x2,
    DC_INT24    = 0x3,
    DC_INT32    = 0x4,
    DC_REAL32   = 0x5,
    DC_INT48    = 0x6,
    DC_INT64    = 0x7,
    DC_SELECT   = 0x8,   // «выбрать для чтения» — только в запросе
    DC_BCD2     = 0x9,
    DC_BCD4     = 0xA,
    DC_BCD6     = 0xB,
    DC_BCD8     = 0xC,
    DC_VARIABLE = 0xD,   // длина в первом октете данных
    DC_BCD12    = 0xE,
    DC_SPECIAL  = 0xF,
};
// Длина данных в октетах; -1 — переменная, у особых кодов — 0.
int dataCodeLen(uint8_t dc);
const char* dataCodeName(uint8_t dc);
bool dataCodeIsBcd(uint8_t dc);
bool dataCodeIsInt(uint8_t dc);

// Биты 4–5 — функция значения.
enum Function : uint8_t { FN_INST = 0, FN_MAX = 1, FN_MIN = 2, FN_ERROR = 3 };
const char* functionName(uint8_t fn);

// Особые значения DIF (с кодом данных F).
inline constexpr uint8_t DIF_MFR_DATA      = 0x0F;   // до конца — данные изготовителя
inline constexpr uint8_t DIF_MORE_FOLLOWS  = 0x1F;   // то же + «будет ещё телеграмма»
inline constexpr uint8_t DIF_IDLE_FILLER   = 0x2F;   // заполнитель, пропустить
inline constexpr uint8_t DIF_GLOBAL_READOUT = 0x7F;  // «прочитать всё»

// ------------------------------------------------------ Поле VIF ----------
inline constexpr uint8_t VIF_DATE        = 0x6C;   // точка времени: дата (тип G)
inline constexpr uint8_t VIF_DATETIME    = 0x6D;   // точка времени: дата и время (тип F)
inline constexpr uint8_t VIF_FABRICATION = 0x78;
inline constexpr uint8_t VIF_ENH_ID      = 0x79;
inline constexpr uint8_t VIF_BUS_ADDRESS = 0x7A;
inline constexpr uint8_t VIF_PLAIN_TEXT  = 0x7C;
// Таблицы расширения. На линии это октеты FBh и FDh (с битом расширения), и
// настоящий код величины идёт следующим октетом — он хранится в vife[0].
inline constexpr uint8_t VIF_EXT_FB      = 0x7B;
inline constexpr uint8_t VIF_EXT_FD      = 0x7D;
inline constexpr uint8_t VIF_ANY         = 0x7E;
inline constexpr uint8_t VIF_MFR         = 0x7F;

enum VifKind : uint8_t {
    VK_NUMBER = 0,    // величина с единицей
    VK_DURATION,      // длительность: с, мин, ч, сут
    VK_DATE,          // тип G
    VK_DATETIME,      // тип F
    VK_PLAIN,         // число без единицы (номер, адрес, единицы РКО)
    VK_UNKNOWN,       // таблица не сверена или код изготовителя
};

// Что означает основной VIF. Значение в показываемых единицах получается так:
//   показываемое = число_из_линии × 10^exp10
// Показываемые единицы выбраны такими, как их пишут на щитах и в СКАДА:
// энергия — кВт·ч, мощность — кВт, масса — т; разрешение прибора при этом
// остаётся тем, что задано VIF, и определяет только округление на линии.
struct VifInfo {
    VifKind     kind = VK_UNKNOWN;
    const char* quantity = "";     // «Энергия», «Объём», …
    const char* unit = "";         // «кВт·ч», «м³», «°C», …
    int         exp10 = 0;
};
VifInfo vifInfo(uint8_t vif);      // бит расширения (0x80) игнорируется
// Шаг значения на линии в показываемых единицах: «0,001 кВт·ч», «1 л» не
// пишем — пишем «0,001 м³», чтобы единица была одна и та же, что в таблице.
std::string vifResolution(uint8_t vif);

// Список основных VIF для выбора в интерфейсе: код и подпись.
struct VifChoice { uint8_t vif; const char* label; };
const std::vector<VifChoice>& vifChoices();

// ------------------------------------------------------ Дата и время ------
struct DateTime {
    int  year = 2000, month = 1, day = 1, hour = 0, minute = 0;
    bool invalid = false;
    bool summer  = false;
};
// Тип G: 2 октета, только дата. Тип F: 4 октета, дата и время до минуты.
bool     decodeTypeG(const uint8_t* p, DateTime& t);
bool     decodeTypeF(const uint8_t* p, DateTime& t);
void     encodeTypeG(const DateTime& t, uint8_t out[2]);
void     encodeTypeF(const DateTime& t, uint8_t out[4]);
DateTime dateTimeFromUnix(int64_t unixSec);     // местное время компьютера
int64_t  dateTimeToUnix(const DateTime& t);     // обратно, тоже местное
std::string dateTimeText(const DateTime& t, bool withTime);

// ------------------------------------------------------ Запись ------------
struct Record {
    // DIF и DIFE
    uint8_t  dataCode = DC_INT32;
    uint8_t  function = FN_INST;
    uint32_t storage  = 0;
    uint16_t tariff   = 0;
    uint16_t subunit  = 0;
    // VIF и VIFE. vif хранится без бита расширения; vife — октеты как на
    // линии, у всех, кроме последнего, стоит бит расширения.
    uint8_t              vif = 0x03;
    std::vector<uint8_t> vife;
    std::string          plainUnit;    // единица для VIF 7Ch, как пришла
    // Данные — как на линии.
    std::vector<uint8_t> data;

    // Расшифровка данных (заполняется разбором).
    enum ValueKind : uint8_t { V_NONE = 0, V_NUMBER, V_DATE, V_DATETIME, V_TEXT, V_RAW };
    ValueKind   kind = V_NONE;
    double      number = 0.0;     // число из линии, до умножения на 10^exp10
    DateTime    time;
    std::string text;
};

// Ключ, по которому запись узнаётся в следующем ответе: одна и та же величина
// одного архива, тарифа и подъединицы.
bool sameKey(const Record& a, const Record& b);

struct Telegram {
    uint8_t              ci = 0;
    Header               header;
    std::vector<Record>  records;
    bool                 moreFollows = false;    // был DIF 1Fh
    std::vector<uint8_t> mfrData;                // данные изготовителя после 0F/1F
};

// Разбор пользовательских данных кадра: всё после поля CI (сам CI передаётся
// отдельно). Для ответа 72h — заголовок и записи; для отправки данных 51h —
// только записи.
bool parseRecords(const uint8_t* p, size_t n, std::vector<Record>& out, bool& more,
                  std::vector<uint8_t>& mfr, std::string& err);
bool parseResponse(uint8_t ci, const uint8_t* p, size_t n, Telegram& t, std::string& err);

// Сборка одной записи. false — значение в выбранную кодировку не влезает.
bool encodeRecord(const Record& r, std::vector<uint8_t>& out, std::string& err);

// Число из линии в данные записи: целое, BCD или float — по dataCode.
bool encodeNumber(uint8_t dataCode, double raw, std::vector<uint8_t>& data, std::string& err);
bool decodeNumber(uint8_t dataCode, const std::vector<uint8_t>& data, double& raw);

// Показываемое значение записи и подпись — для таблицы и монитора.
double      recordValue(const Record& r);                 // number × 10^exp10
std::string recordValueText(const Record& r);
std::string recordName(const Record& r);                  // «Энергия, кВт·ч»
std::string recordAttrs(const Record& r);                 // «архив 1, тариф 2, макс.»
std::string telegramText(const Telegram& t);              // для монитора

}  // namespace mbus
}  // namespace mb
