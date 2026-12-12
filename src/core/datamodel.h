// Модель данных Modbus-устройства: четыре таблицы (0x/1x/3x/4x), маска
// «определённых» адресов, счётчики диагностики, журнал событий, файловые
// записи и идентификация устройства.
//
// Хранение плотное (65536 элементов на таблицу) и выделяется лениво — доступ
// к регистру это одно обращение по индексу, без поиска по дереву/хешу.
// Цена: ~290 КБ на устройство при использовании всех четырёх таблиц.
#pragma once

#include "iecpoint.h"
#include "mbusrecord.h"
#include "bacobject.h"
#include "eippoint.h"
#include "tag.h"
#include "types.h"

#include <array>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace mb {

// ---------------------------------------------------------------- BitTable --
// 65536 бит значений + 65536 бит маски «адрес определён».
class BitTable {
public:
    bool allocated() const { return !w_.empty(); }
    void ensure() {
        if (w_.empty()) { w_.assign(1024, 0); d_.assign(1024, 0); }
    }
    void reset() { w_.clear(); d_.clear(); }

    bool get(uint16_t a) const {
        return !w_.empty() && ((w_[a >> 6] >> (a & 63)) & 1u) != 0;
    }
    void set(uint16_t a, bool v) {
        ensure();
        uint64_t m = 1ull << (a & 63);
        if (v) w_[a >> 6] |= m; else w_[a >> 6] &= ~m;
    }
    bool defined(uint16_t a) const {
        return !d_.empty() && ((d_[a >> 6] >> (a & 63)) & 1u) != 0;
    }
    void define(uint32_t start, uint32_t count, bool on = true) {
        if (count == 0) return;
        ensure();
        uint32_t end = start + count;
        if (end > 65536) end = 65536;
        for (uint32_t a = start; a < end; ++a) {
            uint64_t m = 1ull << (a & 63);
            if (on) d_[a >> 6] |= m; else d_[a >> 6] &= ~m;
        }
    }
    // Определён ли весь диапазон целиком.
    bool rangeDefined(uint32_t start, uint32_t count) const {
        if (d_.empty()) return false;
        for (uint32_t a = start; a < start + count; ++a)
            if (!defined(uint16_t(a))) return false;
        return true;
    }
    uint32_t definedCount() const {
        uint32_t n = 0;
        for (uint64_t x : d_) n += uint32_t(__builtin_popcountll(x));
        return n;
    }
    void fillRandom(uint32_t start, uint32_t count, uint32_t& seed);

private:
    std::vector<uint64_t> w_;  // значения
    std::vector<uint64_t> d_;  // маска определённых адресов
};

// ---------------------------------------------------------------- RegTable --
class RegTable {
public:
    bool allocated() const { return !v_.empty(); }
    void ensure() {
        if (v_.empty()) { v_.assign(65536, 0); d_.assign(1024, 0); }
    }
    void reset() { v_.clear(); d_.clear(); }

    uint16_t get(uint16_t a) const { return v_.empty() ? 0 : v_[a]; }
    void set(uint16_t a, uint16_t v) { ensure(); v_[a] = v; }
    const uint16_t* raw() const { return v_.empty() ? nullptr : v_.data(); }

    bool defined(uint16_t a) const {
        return !d_.empty() && ((d_[a >> 6] >> (a & 63)) & 1u) != 0;
    }
    void define(uint32_t start, uint32_t count, bool on = true) {
        if (count == 0) return;
        ensure();
        uint32_t end = start + count;
        if (end > 65536) end = 65536;
        for (uint32_t a = start; a < end; ++a) {
            uint64_t m = 1ull << (a & 63);
            if (on) d_[a >> 6] |= m; else d_[a >> 6] &= ~m;
        }
    }
    bool rangeDefined(uint32_t start, uint32_t count) const {
        if (d_.empty()) return false;
        for (uint32_t a = start; a < start + count; ++a)
            if (!defined(uint16_t(a))) return false;
        return true;
    }
    uint32_t definedCount() const {
        uint32_t n = 0;
        for (uint64_t x : d_) n += uint32_t(__builtin_popcountll(x));
        return n;
    }

private:
    std::vector<uint16_t> v_;
    std::vector<uint64_t> d_;
};

// ---------------------------------------------------- Свойства регистра -----
// Чем один объявленный адрес отличается от другого: как читать его значение и
// что он означает.
//
// Зачем это отдельно от самих таблиц. Таблица Modbus — это 65536 голых слов, и
// «тип» в ней не хранится: прибор знает, что по адресу 40010 лежит float, а по
// 40012 — счётчик, но в линию уходят одни и те же слова. Раньше тип был один
// на всё окно данных, и лист с разнотипными регистрами — самый обычный случай
// в настоящем приборе — показать было нечем. Теперь тип, порядок байт и
// пояснение живут у каждого значения, а адреса без своего типа читаются как
// одно слово без знака: так выглядят адреса, объявленные записью мастера.
struct CellMeta {
    Format      format  = FMT_UNSIGNED;   // у битовых таблиц не используется
    ByteOrder   order   = BO_BIG;
    std::string comment;

    bool isDefault() const {
        return format == FMT_UNSIGNED && order == BO_BIG && comment.empty();
    }
};

class CellMetaStore {
public:
    const CellMeta* find(Table t, uint16_t a) const {
        const auto& m = m_[int(t)];
        const auto it = m.find(a);
        return it == m.end() ? nullptr : &it->second;
    }
    CellMeta& at(Table t, uint16_t a) { return m_[int(t)][a]; }
    void set(Table t, uint16_t a, const CellMeta& c) {
        // Значение по умолчанию не храним: пустая запись — тот же ответ, а
        // файл проекта короче и понятнее.
        if (c.isDefault()) m_[int(t)].erase(a);
        else               m_[int(t)][a] = c;
    }
    void erase(Table t, uint16_t a) { m_[int(t)].erase(a); }
    void eraseTable(Table t) { m_[int(t)].clear(); }
    void eraseRange(Table t, uint32_t start, uint32_t count) {
        auto& m = m_[int(t)];
        for (auto it = m.begin(); it != m.end();) {
            if (it->first >= start && it->first < start + count) it = m.erase(it);
            else ++it;
        }
    }
    void clear() { for (auto& m : m_) m.clear(); }
    const std::map<uint16_t, CellMeta>& table(Table t) const { return m_[int(t)]; }
    bool empty() const {
        for (const auto& m : m_) if (!m.empty()) return false;
        return true;
    }

private:
    std::map<uint16_t, CellMeta> m_[TBL_COUNT];
};

// ------------------------------------------------------------- Симуляция ---
enum SimKind : uint8_t {
    SIM_NONE = 0,
    SIM_INCREMENT,   // += step, при выходе за max — сброс на min
    SIM_DECREMENT,
    SIM_RANDOM,      // равномерно в [min, max]
    SIM_SINE,        // синус периода periodMs в диапазоне [min, max]
    SIM_SAWTOOTH,
    SIM_TRIANGLE,
    SIM_SQUARE,
    SIM_TOGGLE,      // для битов
    SIM_COPY,        // копировать из другой таблицы/адреса
    SIM_COUNT
};

const char* simKindName(SimKind k);

struct SimEntry {
    bool     enabled  = true;
    Table    table    = TBL_HOLDING;
    uint16_t address  = 0;
    uint16_t count    = 1;       // сколько подряд идущих элементов охватывает
    SimKind  kind     = SIM_INCREMENT;
    Format   format   = FMT_UNSIGNED;   // как трактовать значение
    ByteOrder order   = BO_BIG;
    double   minValue = 0.0;
    double   maxValue = 1000.0;
    double   step     = 1.0;

    // Два разных времени, и путать их нельзя — на этом и сломались волны.
    //   periodMs — как часто значение пересчитывается (такт);
    //   cycleMs  — сколько длится полный период волны.
    // Для инкремента и декремента важен только такт: шаг делается раз в такт.
    // Для синуса, пилы, треугольника и меандра важны оба: такт задаёт, насколько
    // гладко рисуется волна, цикл — её период. Пока поля было одно, фаза за такт
    // проходила ровно целый период, и значение не менялось вовсе: синус всегда
    // отдавал середину, пила — минимум. Волны просто стояли на месте.
    uint32_t periodMs = 1000;    // такт пересчёта
    uint32_t cycleMs  = 10000;   // период волны

    // Для SIM_COPY: откуда брать значение. Таблица должна быть того же рода
    // (биты из битов, регистры из регистров) — иначе копировать нечего.
    Table    srcTable   = TBL_HOLDING;
    uint16_t srcAddress = 0;

    // Внутреннее состояние
    double   phase    = 0.0;     // накопленное время, мс
    uint64_t nextTick = 0;
};

// Подставить разумные значения параметров под выбранный закон.
//
// Зачем это нужно: у каждого закона свои осмысленные числа, и подобрать их
// вручную с первого раза не выходит — шаг 1 при периоде волны 10 с не значит
// ничего, а диапазон 0…65535 у синуса даёт скачки в тысячи за такт. Диалог
// подставляет их при смене закона, а дальше их можно править как угодно.
void simFillDefaults(SimEntry& s);

// ------------------------------------------------- Инжектор неисправностей --
struct FaultConfig {
    bool     enabled          = false;
    uint32_t responseDelayMs  = 0;    // искусственная задержка ответа
    uint32_t jitterMs         = 0;    // случайная добавка к задержке
    uint8_t  dropPercent      = 0;    // % запросов без ответа (таймаут у мастера)
    uint8_t  corruptPercent   = 0;    // % ответов с испорченной CRC/LRC
    uint8_t  forcedException  = 0;    // если != 0 — всегда отвечать этим кодом
    uint32_t forcedFcMask     = 0;    // 0 = на все функции; иначе битовая маска
                                      // по индексу таблицы kFaultFcList
    bool     listenOnly       = false;// режим Listen Only (FC08/sub04)
};

// Функции, для которых можно включить принудительное исключение по отдельности.
extern const uint8_t kFaultFcList[];
extern const int     kFaultFcCount;

// ---------------------------------------------------- Счётчики диагностики --
struct DiagCounters {
    uint16_t busMessage    = 0;  // 0x0B
    uint16_t busCommErr    = 0;  // 0x0C  (ошибки CRC/LRC/фрейма)
    uint16_t busExcErr     = 0;  // 0x0D
    uint16_t serverMessage = 0;  // 0x0E  (адресованные этому устройству)
    uint16_t serverNoResp  = 0;  // 0x0F  (широковещательные и listen-only)
    uint16_t serverNak     = 0;  // 0x10
    uint16_t serverBusy    = 0;  // 0x11
    uint16_t busCharOvr    = 0;  // 0x12
    uint16_t diagRegister  = 0;  // 0x02
    void clear() { *this = DiagCounters{}; }
};

// -------------------------------------------------------------- WriteMark ---
// След записи, пришедшей от мастера. Нужен, чтобы в таблице slave было видно
// онлайн, что именно и когда изменил мастер. Хранится кольцом фиксированного
// размера: запись в горячем пути — присвоение нескольких полей, без выделений.
struct WriteMark {
    Table    table = TBL_HOLDING;
    uint32_t addr  = 0;
    uint32_t count = 0;
    uint8_t  fc    = 0;
    uint64_t atMs  = 0;
    uint64_t seq   = 0;

    bool covers(Table t, uint32_t a) const {
        return seq && table == t && a >= addr && a < addr + count;
    }
};

class WriteMarkRing {
public:
    static const size_t kSize = 128;

    void add(Table t, uint32_t addr, uint32_t count, uint8_t fc, uint64_t atMs) {
        WriteMark& m = items_[pos_];
        m.table = t; m.addr = addr; m.count = count; m.fc = fc; m.atMs = atMs;
        m.seq = ++seq_;
        pos_ = (pos_ + 1) % kSize;
    }
    // Самая свежая отметка, покрывающая адрес; nullptr — мастер его не писал.
    const WriteMark* find(Table t, uint32_t addr) const {
        const WriteMark* best = nullptr;
        for (size_t i = 0; i < kSize; ++i) {
            const WriteMark& m = items_[i];
            if (!m.covers(t, addr)) continue;
            if (!best || m.seq > best->seq) best = &m;
        }
        return best;
    }
    uint64_t seq() const { return seq_; }
    // Все свежие отметки по таблице за окно windowMs — снимок для отрисовки,
    // чтобы не искать по каждой строке с захватом мьютекса на каждую.
    std::vector<WriteMark> freshMarks(Table t, uint64_t now, uint64_t windowMs) const {
        std::vector<WriteMark> out;
        for (size_t i = 0; i < kSize; ++i) {
            const WriteMark& m = items_[i];
            if (m.seq && m.table == t && now >= m.atMs && now - m.atMs < windowMs)
                out.push_back(m);
        }
        return out;
    }
    // Последняя добавленная отметка; nullptr — мастер ещё ничего не писал.
    // По ней сессия протокола узнаёт, что именно устройство только что
    // записало, не разбирая кадр второй раз.
    const WriteMark* newest() const {
        if (!seq_) return nullptr;
        return &items_[(pos_ + kSize - 1) % kSize];
    }
    void clear() {
        for (size_t i = 0; i < kSize; ++i) items_[i] = WriteMark{};
        pos_ = 0;
        seq_ = 0;
    }

private:
    WriteMark items_[kSize]{};
    size_t    pos_ = 0;
    uint64_t  seq_ = 0;
};

// ----------------------------------------------------------- SlaveDevice ----
// Одно эмулируемое устройство. Привязывается к одному или нескольким каналам
// связи (COM-порт или TCP-слушатель) по Unit ID.
class SlaveDevice {
public:
    // --- Идентификация
    int         id        = 0;      // внутренний идентификатор (для UI/конфига)
    std::string name      = "Device";
    uint8_t     unitId    = 1;
    bool        enabled   = true;
    int         linkId    = -1;     // канал связи; -1 = на всех каналах

    // --- Поведение адресации
    bool strictAddress    = false;  // отвечать EX 02 на неопределённые адреса
    bool zeroBased        = true;   // адрес в кадре = индекс в таблице
    bool allowBroadcast   = true;   // реагировать на Unit ID 0

    // --- Данные
    BitTable coil, discrete;
    RegTable input, holding;

    // Заведён ли лист таблицы. Лист и объявленные адреса — разные вещи: лист
    // может быть пустым (только что создан), и его видно в дереве, а таблицы,
    // которой у прибора нет вовсе, в дереве быть не должно. Поэтому новое
    // устройство приходит без листов: какие нужны, решает пользователь.
    bool sheets[TBL_COUNT] = {false, false, false, false};

    // Тип, порядок байт и пояснение у каждого объявленного значения.
    CellMetaStore cells;

    // --- Дополнительные объекты протокола
    uint8_t                      exceptionStatus = 0x00;   // FC 07
    std::string                  serverIdString  = "MBVSim";  // FC 17
    bool                         runIndicator    = true;      // FC 17
    std::map<uint8_t, std::string> deviceIdent;               // FC 43/14
    std::map<uint16_t, std::vector<uint16_t>> fileRecords;    // FC 20/21
    uint16_t                     fifoPointer     = 0;         // FC 24 (адрес в 4x)

    // --- Диагностика и события
    DiagCounters counters;
    uint16_t     eventCounter = 0;          // FC 11
    uint16_t     messageCounter = 0;        // FC 12
    std::vector<uint8_t> eventLog;          // FC 12, последние 64 события
    // Мастер перевёл устройство в Listen Only (FC08/04). Отдельно от настроек
    // инжектора отказов: команда мастера не должна включать потери и задержки,
    // которые пользователь когда-то настроил и выключил. В проект не пишется —
    // как и у настоящего прибора, режим не переживает перезапуска.
    bool         listenOnlyForced = false;

    // --- Точки МЭК 60870-5 (Ф2)
    // Список объектов информации со своими адресами IOA. Пустой у обычного
    // модбасовского устройства и ничего не стоит: пока точек нет, ни одна
    // строчка кода МЭК не исполняется.
    IecPointTable iecPoints;
    // Общий адрес ASDU — адрес станции, которым подписаны все её объекты.
    uint16_t      iecCommonAddress = 1;

    // --- M-Bus (Ф3)
    // Вторичный адрес и заголовок прибора; первичный адрес — это unitId.
    // Как и у МЭК, пока записей нет, ни одна строчка кода M-Bus не исполняется.
    MbusIdent       mbus;
    MbusRecordTable mbusRecords;

    // --- BACnet (Ф4)
    // Объект Device и список объектов-точек. Пока список пуст и канал не
    // BACnet, ни одна строчка кода BACnet не исполняется.
    BacDeviceInfo  bacnet;
    BacObjectTable bacObjects;

    // --- EtherNet/IP (Ф5)
    // Паспорт прибора CIP, список точек и список сборок. Пока список точек
    // пуст и канал не EtherNet/IP, ни одна строчка кода CIP не исполняется.
    EipDeviceInfo            eipnet;
    EipPointTable            eipPoints;
    std::vector<EipAssembly> eipAssemblies;

    // --- Симуляция и отказы
    std::vector<SimEntry> sims;
    FaultConfig           fault;

    // --- Статистика для UI
    uint64_t rxFrames = 0, txFrames = 0, errFrames = 0, excFrames = 0;
    uint64_t lastActivityMs = 0;

    // Последние записи мастера — для онлайн-просмотра в таблице.
    WriteMarkRing writeMarks;
    // Качество и время по объявленным адресам. Кольцо выше отвечает на вопрос
    // «что мастер записал только что» (оно ограничено и нужно для подсветки),
    // а это — на вопрос «какого качества точка и когда её значение появилось».
    // Значение здесь не хранится: у Modbus оно лежит в плотной таблице, и две
    // правды об одном регистре нам не нужны.
    TagStore tags;
    // Растёт при любом изменении состава объявленных адресов. Интерфейс по
    // нему понимает, что в таблице появились новые строки, и перестраивает
    // список — иначе записанный мастером новый адрес не показался бы.
    uint64_t defineSeq = 0;

    // Защищает данные при доступе из UI и потоков ввода-вывода. Рекурсивный
    // по той же причине, что и Project::cfgMtx: окно сообщения или перерисовка
    // таблицы, вызванные под блокировкой, читают устройство ещё раз.
    mutable std::recursive_mutex mtx;

    SlaveDevice();

    void setDefaults();
    void pushEvent(uint8_t ev);
    void clearAll();

    BitTable& bits(Table t)       { return t == TBL_COIL ? coil : discrete; }
    const BitTable& bits(Table t) const { return t == TBL_COIL ? coil : discrete; }
    RegTable& regs(Table t)       { return t == TBL_INPUT ? input : holding; }
    const RegTable& regs(Table t) const { return t == TBL_INPUT ? input : holding; }
    static bool isBitTable(Table t) { return t == TBL_COIL || t == TBL_DISCRETE; }

    // Определить блок регистров (то, что в UI называется «добавить блок»).
    void defineBlock(Table t, uint32_t start, uint32_t count, bool on = true);
    uint32_t definedCount(Table t) const;

    // --- Листы
    bool sheetExists(Table t) const { return sheets[int(t)]; }
    void sheetCreate(Table t);
    // Убрать лист целиком: значения, объявленные адреса, свойства, качество и
    // законы симуляции этой таблицы.
    void sheetRemove(Table t);
    bool anySheet() const;

    // --- Значения листа
    // Свойства адреса; у адреса без своих свойств — одно слово без знака.
    CellMeta cellMeta(Table t, uint16_t a) const;
    Format   cellFormat(Table t, uint16_t a) const;
    // Сколько регистров занимает значение по этому адресу (у битов — всегда 1).
    int      cellSpan(Table t, uint16_t a) const;
    // Объявить значение: занять адреса под его тип и запомнить свойства.
    // Занятые чужими значениями адреса переписываются — те значения снимаются
    // целиком, а не наполовину.
    void defineValue(Table t, uint32_t addr, const CellMeta& c);
    // Снять значение: освободить его адреса и забыть свойства.
    void removeValue(Table t, uint32_t addr);
    // Перенести значение на другой адрес вместе со свойствами и данными.
    // false — новый адрес занят другим значением (why объясняет).
    bool moveValue(Table t, uint16_t from, uint16_t to, std::string& why);
    // Начало значения, которому принадлежит адрес: сам адрес или адрес
    // многорегистрового значения, накрывающего его. -1 — адрес свободен.
    int  valueStart(Table t, uint16_t a) const;

    // Отметить запись мастера: объявляет адреса (если их ещё не было),
    // кладёт след в кольцо и проставляет точкам качество и время.
    // Вызывается при захваченном mtx.
    void noteMasterWrite(Table t, uint32_t addr, uint32_t count, uint8_t fc, uint64_t atMs);

    // Отметить значение, заданное здесь же — правкой в таблице или загрузкой
    // проекта. Качество хорошее, источник времени — местные часы.
    void noteLocalWrite(Table t, uint32_t addr, uint32_t count);

    // Шаг симуляции: nowMs — монотонное время в миллисекундах.
    void tickSimulation(uint64_t nowMs);
};

// -------------------------------------------- Преобразование значений -------
// Собрать/разобрать многорегистровое значение с учётом порядка слов и байт.
double  regsToValue(const uint16_t* r, Format f, ByteOrder o);
void    valueToRegs(double v, Format f, ByteOrder o, uint16_t* r);
int     formatDigits(Format f);

}  // namespace mb
