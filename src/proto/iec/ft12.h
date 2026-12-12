// Транспорт МЭК 60870-5-101: кадры FT1.2 канального уровня.
//
// Тот же ASDU, что и у 104, но доставка совсем другая. У 104 поверх TCP —
// нумерация кадров и подтверждения; здесь последовательная линия, на которой
// нет ни соединения, ни порядка, и всё это приходится делать самому кадру:
//   * контрольная сумма — арифметическая, по модулю 256;
//   * бит FCB — чередуется от посылки к посылке и ловит потерю и повтор;
//   * опрос — первичная станция спрашивает, вторичная отвечает и не говорит
//     ничего без спроса.
//
// Три вида кадров:
//   одиночный символ  E5                              — «принято»;
//   постоянной длины  10 C A… CS 16                   — служебный, без данных;
//   переменной длины  68 L L 68 C A… ASDU CS 16       — с данными.
// L — число октетов пользовательских данных: управление + адрес + ASDU (сами
// признаки начала, L и контрольная сумма в него не входят), и передаётся оно
// дважды. Контрольная сумма считается по тем же октетам, что посчитаны в L.
//
// Сверено с: ГОСТ Р МЭК 60870-5-101 / IEC 60870-5-1 (формат FT1.2), описанием
// протокола REC 523 (ABB) — таблицы управляющего поля, и двумя независимыми
// реализациями (go-iecp5, iec60870-parser) — значения кодов функций. Там, где
// стандарт допускает варианты (размер адреса канала), значение вынесено в
// настройку, а не выбрано за пользователя.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace mb {
namespace iec {

// Признаки начала и конца кадра.
inline constexpr uint8_t kFt12StartFixed    = 0x10;
inline constexpr uint8_t kFt12StartVariable = 0x68;
inline constexpr uint8_t kFt12End           = 0x16;
inline constexpr uint8_t kFt12SingleAck     = 0xE5;

// Биты управляющего поля. Старший бит (DIR) используется только в балансном
// режиме; в небалансном он нулевой.
enum Ft12Ctrl : uint8_t {
    FT_DIR  = 0x80,   // направление (балансный режим)
    FT_PRM  = 0x40,   // 1 — говорит первичная станция
    FT_FCB  = 0x20,   // первичная: бит счёта кадров
    FT_FCV  = 0x10,   // первичная: бит FCB значим
    FT_ACD  = 0x20,   // вторичная: есть данные класса 1
    FT_DFC  = 0x10,   // вторичная: приём переполнен, не слать дальше
    FT_FUNC = 0x0F,   // код функции
};

// Коды функций первичной станции (PRM = 1).
enum Ft12Prim : uint8_t {
    PF_RESET_LINK      = 0,    // сброс канального уровня
    PF_RESET_USER      = 1,    // сброс прикладного процесса
    PF_TEST_LINK       = 2,    // проверка канала
    PF_USER_DATA_CONF  = 3,    // данные с подтверждением
    PF_USER_DATA_NOCONF = 4,   // данные без подтверждения
    PF_REQ_ACCESS      = 8,    // запрос доступа
    PF_REQ_STATUS      = 9,    // запрос состояния канала
    PF_REQ_CLASS1      = 10,   // запрос данных класса 1 (события)
    PF_REQ_CLASS2      = 11,   // запрос данных класса 2 (циклические)
};

// Коды функций вторичной станции (PRM = 0).
enum Ft12Sec : uint8_t {
    SF_ACK          = 0,       // подтверждение
    SF_NACK         = 1,       // отказ: занято
    SF_USER_DATA    = 8,       // данные
    SF_NO_DATA      = 9,       // запрошенных данных нет
    SF_STATUS       = 11,      // состояние канала
    SF_LINK_BUSY    = 14,      // канальная служба не работает
    SF_LINK_NO_FUNC = 15,      // канальная служба не реализована
};

const char* ft12FuncName(uint8_t ctrl);

struct Ft12Frame {
    enum Kind : uint8_t { K_SINGLE = 0, K_FIXED, K_VARIABLE };
    Kind     kind = K_SINGLE;
    uint8_t  ctrl = 0;
    bool     prm = false, fcb = false, fcv = false, acd = false, dfc = false;
    uint8_t  func = 0;
    uint16_t address = 0;

    // ASDU лежит в буфере сборщика: живёт до следующего вызова next().
    const uint8_t* asdu    = nullptr;
    size_t         asduLen = 0;
};

// Управляющее поле для каждой из сторон — чтобы биты собирались в одном месте.
uint8_t ft12CtrlPrimary(uint8_t func, bool fcb, bool fcv);
uint8_t ft12CtrlSecondary(uint8_t func, bool acd, bool dfc);

// Сборка. Возвращают длину кадра или -1, если он не влезает.
// addrSize — 0, 1 или 2 октета: у 101 размер адреса канала задаётся проектом,
// и ноль (адреса нет) стандарт тоже допускает — для линии «точка-точка».
int ft12BuildSingle(uint8_t* out, size_t cap);
int ft12BuildFixed(uint8_t ctrl, uint16_t addr, int addrSize, uint8_t* out, size_t cap);
int ft12BuildVariable(uint8_t ctrl, uint16_t addr, int addrSize,
                      const uint8_t* asdu, size_t asduLen, uint8_t* out, size_t cap);

// Разбор потока. В отличие от 104 связь здесь НЕ рвётся от мусора: на
// последовательной линии мусор — обычное дело (включили питание прибора,
// перепутали скорость, щёлкнул разъём). Сборщик пропускает байты до похожего
// на начало кадра и сообщает, сколько выбросил и почему.
class Ft12Assembler {
public:
    void setAddressSize(int n) { addrSize_ = (n < 0) ? 0 : (n > 2 ? 2 : n); }
    int  addressSize() const { return addrSize_; }

    void push(const uint8_t* p, size_t n);
    // Достать следующий кадр. false — кадра пока нет. Если по дороге что-то
    // выброшено, note объясняет что (для монитора обмена).
    bool next(Ft12Frame& out, std::string& note);
    void reset() { buf_.clear(); cut_ = 0; }
    size_t pending() const { return buf_.size(); }

private:
    std::vector<uint8_t> buf_;
    size_t cut_ = 0;       // сколько вырезать в начале следующего вызова
    int    addrSize_ = 1;
};

// Расшифровка кадра словами — для монитора обмена.
std::string ft12Describe(const Ft12Frame& f);

}  // namespace iec
}  // namespace mb
