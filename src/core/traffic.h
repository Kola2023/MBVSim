// Кольцевой журнал трафика для монитора связи. Пишется из потоков ввода-вывода,
// читается из потока интерфейса. Запись одного кадра — memcpy под коротким
// мьютексом; при выключенном мониторе накладные расходы нулевые.
#pragma once

#include "types.h"

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

namespace mb {

enum TrafficDir : uint8_t { DIR_RX = 0, DIR_TX = 1, DIR_INFO = 2, DIR_ERR = 3 };

enum TrafficFlag : uint16_t {
    TF_CRC_ERROR   = 1u << 0,
    TF_LEN_ERROR   = 1u << 1,
    TF_TIMEOUT     = 1u << 2,
    TF_EXCEPTION   = 1u << 3,
    TF_IGNORED     = 1u << 4,   // кадр не для наших Unit ID
    TF_BROADCAST   = 1u << 5,
    TF_INJECTED    = 1u << 6,   // намеренно испорчено/отброшено инжектором
    TF_RETRY       = 1u << 7,
    TF_LINK_ERROR  = 1u << 8,   // не обмен, а сама линия: порт, подключение, привязка
    // В записи лежит голый PDU без обрамления: адрес, контрольную сумму и
    // заголовок добавил сам драйвер среды и в программу их не отдал. Так
    // выглядит обмен по Modbus Plus. Без этого признака монитор искал бы
    // адресный байт там, где сразу код функции, и расшифровывал бы мусор.
    TF_RAW_PDU     = 1u << 9,
    // Запись относится к МЭК 60870-5: в data лежит ASDU (у I-кадра) либо
    // ничего (у S и U), а всё сказанное словами — в note. Расшифровщик Modbus
    // к этим записям не подходит вовсе: там другой формат от первого байта.
    // Тем же признаком помечены кадры M-Bus: и у них расшифровка — в note.
    TF_IEC         = 1u << 10,
};

struct TrafficEntry {
    uint64_t seq     = 0;
    uint64_t tsUs    = 0;       // монотонное время, мкс
    int32_t  linkId  = 0;
    uint8_t  dir     = DIR_RX;
    uint8_t  mode    = MODE_RTU;
    uint8_t  role    = ROLE_SLAVE;   // определяет, запрос это или ответ
    uint16_t flags   = 0;
    uint8_t  unit    = 0;
    uint8_t  fc      = 0;
    uint8_t  exc     = 0;
    uint16_t len     = 0;
    uint8_t  data[264] = {0};
    // Пояснение к записи в UTF-8. Сообщения об ошибках линии содержат адрес и
    // причину целиком, поэтому 48 байт не хватало: строка обрезалась посреди
    // кириллической буквы и в мониторе появлялся мусорный символ. Расшифровка
    // телеграммы M-Bus (заголовок прибора и первые записи) длиннее и 128 байт,
    // а в кириллице это всего 60 букв, — поэтому 384.
    char     note[384] = {0};
};

class TrafficLog {
public:
    void setCapacity(size_t n);
    void setEnabled(bool on) { enabled_.store(on, std::memory_order_relaxed); }
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

    void add(int linkId, uint8_t dir, Mode mode, Role role, const uint8_t* data, size_t len,
             uint16_t flags = 0, uint8_t unit = 0, uint8_t fc = 0, uint8_t exc = 0,
             const char* note = nullptr);
    void addNote(int linkId, uint8_t dir, const char* note, uint16_t flags = 0);

    void clear();
    size_t size() const;
    uint64_t totalSeq() const { return seq_.load(std::memory_order_relaxed); }

    // Скопировать последние n записей (самые новые в конце).
    void snapshot(std::vector<TrafficEntry>& out, size_t maxEntries) const;
    // Только записи с seq больше afterSeq, по порядку, не больше maxEntries
    // последних. Окно монитора забирает так лишь новое, а не весь журнал на
    // каждом тике: полный снимок в пять тысяч записей — это мегабайты копии
    // под той же блокировкой, которую ждут потоки каналов.
    void snapshotSince(uint64_t afterSeq, std::vector<TrafficEntry>& out,
                       size_t maxEntries) const;
    // Скопировать запись по индексу от начала кольца; false, если её уже нет.
    bool at(size_t index, TrafficEntry& out) const;

    // Текстовое представление кадра для журнала и экспорта.
    static std::string formatEntry(const TrafficEntry& e, bool withDecode);
    static std::string decodePdu(const uint8_t* pdu, size_t len, bool isResponse);

    // Расшифровка целой записи журнала. Где в кадре лежит PDU, зависит от
    // обрамления, и знать это должен не интерфейс, а тот же слой, что кадры и
    // собирает. Пустая строка — расшифровывать нечего.
    static std::string decodeEntry(const TrafficEntry& e);

private:
    mutable std::mutex mtx_;
    std::vector<TrafficEntry> ring_;
    size_t head_ = 0;      // индекс следующей записи
    size_t count_ = 0;
    std::atomic<bool> enabled_{true};
    std::atomic<uint64_t> seq_{0};
};

// Монотонное время в микросекундах (QueryPerformanceCounter / clock_gettime).
uint64_t nowMicros();
inline uint64_t nowMillis() { return nowMicros() / 1000; }
// Локальное время «ЧЧ:ММ:СС» для отображения (без долей секунды).
std::string clockString(uint64_t tsUs);

// Абсолютное время UTC в микросекундах от эпохи Unix. Метки времени тегов
// хранятся именно так: в 104 и DNP3 время приходит от устройства и абсолютно,
// сравнивать его со временем «от старта программы» нельзя.
uint64_t    nowWallMicros();
std::string wallClockString(uint64_t wallUs);

}  // namespace mb
