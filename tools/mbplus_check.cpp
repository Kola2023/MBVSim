// Проверка соединения Modbus Plus — отдельная консольная программа с меню.
//
// Зачем она есть. Канал Modbus Plus в MBVSim написан по выписке из
// первоисточника (docs/NETLIB — выписка из первоисточника.md) и проверен на
// виртуальной сети, но на настоящей плате и настоящей сети проверялся только
// руками пользователя. Эта программа даёт пройти проверку по шагам и увидеть,
// на каком именно шаге всё ломается: нет драйвера, не отвечает адаптер, не
// отвечает узел или рвётся связь.
//
// Главное: она не повторяет работу канала своими руками, а берёт ровно те же
// классы, которыми пользуется сам MBVSim (MbPlusChannel и
// MbPlusVirtualChannel), и тот же кодек PDU. Поэтому «проверка прошла»
// означает «канал симулятора работает», а не «работает какая-то другая
// программа».
//
// Сеть при проверке только читается: запросы — коды функций 01…04 и 08,
// ничего не пишется. Исключение — режим «slave», где программа сама отвечает
// на чужие запросы из своей маленькой таблицы в памяти.
//
// Про консоль. Запущенная без аргументов, программа показывает меню и не
// закрывается, пока не выбран выход. Вывод идёт через WriteConsoleW, то есть в
// Юникоде, и не зависит от кодовой страницы консоли: никаких chcp, никаких
// батников с кириллицей — первая редакция на этом и сломалась.
#include "../src/core/channel.h"
#include "../src/core/datamodel.h"
#include "../src/core/pdu.h"
#include "../src/core/traffic.h"
#include "../src/core/types.h"
#include "../src/core/version.h"
#include "../src/io/mbplus.h"
#include "../src/io/mbplus_virtual.h"
#include "../src/io/netlib_abi.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#endif

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace mb;

// =========================================================== консоль ========
namespace {

struct Console {
    bool  terminal = false;    // stdout — окно консоли, а не файл или труба
    FILE* log      = nullptr;  // журнал проверки (UTF-8)
#ifdef _WIN32
    HANDLE hOut = INVALID_HANDLE_VALUE;
    HANDLE hIn  = INVALID_HANDLE_VALUE;
#endif

    void init() {
#ifdef _WIN32
        hOut = GetStdHandle(STD_OUTPUT_HANDLE);
        hIn  = GetStdHandle(STD_INPUT_HANDLE);
        DWORD mode = 0;
        terminal = hOut != INVALID_HANDLE_VALUE && GetConsoleMode(hOut, &mode);
#endif
    }

    void write(const char* utf8, size_t n) {
#ifdef _WIN32
        if (terminal) {
            // В консоль — только Юникодом: так кириллица не зависит от chcp.
            const int wn = MultiByteToWideChar(CP_UTF8, 0, utf8, int(n), nullptr, 0);
            std::wstring w(size_t(wn), L'\0');
            MultiByteToWideChar(CP_UTF8, 0, utf8, int(n), &w[0], wn);
            DWORD done = 0;
            WriteConsoleW(hOut, w.c_str(), DWORD(wn), &done, nullptr);
        } else {
            std::fwrite(utf8, 1, n, stdout);
            std::fflush(stdout);
        }
#else
        std::fwrite(utf8, 1, n, stdout);
        std::fflush(stdout);
#endif
        if (log) {
            std::fwrite(utf8, 1, n, log);
            std::fflush(log);
        }
    }

    // Строка с клавиатуры, UTF-8, без перевода строки. false — ввод кончился.
    bool readLine(std::string& out) {
        out.clear();
#ifdef _WIN32
        if (terminal && hIn != INVALID_HANDLE_VALUE) {
            wchar_t buf[256];
            DWORD got = 0;
            if (!ReadConsoleW(hIn, buf, 255, &got, nullptr)) return false;
            while (got && (buf[got - 1] == L'\r' || buf[got - 1] == L'\n')) --got;
            const int n = WideCharToMultiByte(CP_UTF8, 0, buf, int(got), nullptr, 0, nullptr, nullptr);
            out.assign(size_t(n), '\0');
            if (n) WideCharToMultiByte(CP_UTF8, 0, buf, int(got), &out[0], n, nullptr, nullptr);
            return true;
        }
#endif
        char buf[256];
        if (!std::fgets(buf, sizeof(buf), stdin)) return false;
        out = buf;
        while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
        return true;
    }
};

Console g_con;

void out(const char* fmt, ...) {
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n > 0) g_con.write(buf, size_t(n) < sizeof(buf) ? size_t(n) : sizeof(buf) - 1);
}

// Строка хода работы: переписывается на месте и в журнал не идёт.
void progress(const char* fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    if (n <= 0) return;
    FILE* keep = g_con.log;
    g_con.log = nullptr;
    g_con.write(buf, size_t(n));
    g_con.log = keep;
}

void line() { out("------------------------------------------------------------\n"); }

// Ширина строки в знаках, а не в байтах: подписи кириллические, в UTF-8 на
// знак уходит два байта, и обычный %-26s развалил бы колонки.
size_t glyphs(const char* s) {
    size_t n = 0;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p)
        if ((*p & 0xC0) != 0x80) ++n;
    return n;
}

void step(const char* name, const char* result) {
    const size_t w = glyphs(name);
    const std::string pad(w < 26 ? 26 - w : 1, ' ');
    out("  %s%s%s\n", name, pad.c_str(), result);
}

void verdict(bool ok, const std::string& text) {
    out("  ИТОГ: %s%s\n\n", ok ? "" : "не вышло — ", text.c_str());
}

std::string hex(const uint8_t* p, size_t n) {
    std::string s;
    char t[4];
    for (size_t i = 0; i < n; ++i) {
        std::snprintf(t, sizeof(t), "%02X ", p[i]);
        s += t;
    }
    if (!s.empty()) s.pop_back();
    return s;
}

std::string num(long v) { return std::to_string(v); }

// Папка, где лежит сама программа, — туда же кладётся журнал.
std::string exeDir() {
#ifdef _WIN32
    wchar_t path[MAX_PATH] = {0};
    const DWORD n = GetModuleFileNameW(nullptr, path, MAX_PATH);
    if (!n) return ".";
    std::wstring w(path, n);
    const size_t cut = w.find_last_of(L"\\/");
    if (cut != std::wstring::npos) w.resize(cut);
    const int u = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(u > 0 ? u - 1 : 0), '\0');
    if (u > 1) WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &s[0], u, nullptr, nullptr);
    return s;
#else
    return ".";
#endif
}

FILE* openUtf8(const std::string& utf8Path, const char* mode) {
#ifdef _WIN32
    const int n = MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8Path.c_str(), -1, &w[0], n);
    std::wstring wm(mode, mode + std::strlen(mode));
    return _wfopen(w.c_str(), wm.c_str());
#else
    return std::fopen(utf8Path.c_str(), mode);
#endif
}

// ======================================================== настройки =========
struct Options {
    std::string mode;                  // пусто — меню
    int      adapter   = 0;
    uint8_t  route[5]  = {1, 0, 0, 0, 0};
    int      slavePath = 1;
    int      virtualNode = 1;
    bool     programPath = false;
    std::string netHost = "127.0.0.1";
    uint16_t    netPort = 5010;

    uint8_t  fc      = 3;
    uint16_t addr    = 0;
    uint16_t count   = 1;
    uint8_t  unitId  = 1;
    int      repeat  = 1;
    int      timeout = 1000;
    int      seconds = 60;
    int      from    = 1;
    int      to      = 64;
    uint8_t  via[4]  = {0, 0, 0, 0};   // поиск за мостом: префикс маршрута; нули — своя сеть
    int      viaLen  = 0;
    bool     allAdapters = true;       // поиск: перебирать устройства MBX 0…7
    std::string logPath;
};

void usage() {
    out("Проверка Modbus Plus — MBVSim %s\n\n", MBVSIM_VERSION);
    out("  Без аргументов — меню. С аргументами — одна проверка и выход:\n\n");
    out("  mbv_test_mbplus.exe <режим> [ключи]\n\n");
    out("Режимы:\n");
    out("  drv                 только драйвер: сеть не трогается вовсе\n");
    out("  scan                найти адаптеры и все узлы в их сетях\n");
    out("  node <маршрут>      обмен с одним узлом: «8», «8.3» или «8.3.0.0.0»\n");
    out("  loop <маршрут>      длительная проверка связи с узлом (--repeat)\n");
    out("  slave               занять путь слейва и отвечать чужому мастеру\n");
    out("  status              ncb_status: код возврата и сырые байты (опытная)\n");
    out("  rehearsal           репетиция без платы: обе стороны в виртуальной сети\n\n");
    out("Ключи:\n");
    out("  --adapter N      номер устройства MBX; -1 — виртуальная сеть. В scan без\n");
    out("                   этого ключа перебираются устройства 0…7\n");
    out("  --via N[.M…]     scan: искать узлы за мостом N (маршрут N.x), или за цепочкой\n");
    out("                   мостов N.M (маршрут N.M.x) — до четырёх переходов\n");
    out("  discover         полный поиск: своя сеть, затем за каждым найденным узлом\n");
    out("                   как за мостом, и так до трёх мостов в глубину (долго; узлы,\n");
    out("                   не пропускающие маршрут, отсеиваются после восьми проб)\n");
    out("  --from N --to N  scan: диапазон адресов (1…64)\n");
    out("  --path N         номер пути слейва 1…8 (1)\n");
    out("  --node N         свой адрес узла — только для виртуальной сети\n");
    out("  --fc N           код функции: 1, 2, 3, 4 или 8 (3)\n");
    out("  --addr N         начальный адрес (0)\n");
    out("  --count N        сколько элементов читать (1)\n");
    out("  --unit N         адресный байт сообщения (1)\n");
    out("  --repeat N       сколько обменов (loop — 100)\n");
    out("  --timeout МС     ожидание ответа, мс (1000; scan — 500)\n");
    out("  --seconds N      сколько слушать в режиме slave (60)\n");
    out("  --program        путь программирования вместо пути данных\n");
    out("  --net АДРЕС:ПОРТ адрес виртуальной сети (127.0.0.1:5010)\n");
    out("  --log ФАЙЛ       дописывать всё, что на экране, ещё и в этот файл\n");
}

bool parseArgs(int argc, char** argv, Options& o) {
    if (argc < 2) return true;                 // меню
    o.mode = argv[1];
    if (o.mode == "-h" || o.mode == "--help" || o.mode == "/?") { usage(); return false; }

    int i = 2;
    if ((o.mode == "node" || o.mode == "loop") && i < argc && argv[i][0] != '-') {
        std::string err;
        if (!mbPlusRouteParse(argv[i], o.route, err)) {
            out("ОШИБКА в маршруте «%s»: %s\n", argv[i], err.c_str());
            return false;
        }
        ++i;
    }
    if (o.mode == "loop") o.repeat = 100;
    if (o.mode == "scan" || o.mode == "discover") o.timeout = 500;

    auto value = [&](const char* name) -> long {
        if (i + 1 >= argc) {
            out("ОШИБКА: у ключа %s нет значения\n", name);
            std::exit(2);
        }
        return std::strtol(argv[++i], nullptr, 0);
    };

    for (; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--adapter")      { o.adapter = int(value("--adapter")); o.allAdapters = false; }
        else if (a == "--via") {
            if (i + 1 >= argc) { out("ОШИБКА: у ключа --via нет значения\n"); return false; }
            uint8_t tmp[5];
            std::string err;
            if (!mbPlusRouteParse(argv[++i], tmp, err)) { out("ОШИБКА в --via: %s\n", err.c_str()); return false; }
            o.viaLen = 0;
            for (int k = 0; k < 4 && tmp[k]; ++k) o.via[o.viaLen++] = tmp[k];
        }
        else if (a == "--path")    o.slavePath = int(value("--path"));
        else if (a == "--node")    o.virtualNode = int(value("--node"));
        else if (a == "--fc")      o.fc = uint8_t(value("--fc"));
        else if (a == "--addr")    o.addr = uint16_t(value("--addr"));
        else if (a == "--count")   o.count = uint16_t(value("--count"));
        else if (a == "--unit")    o.unitId = uint8_t(value("--unit"));
        else if (a == "--repeat")  o.repeat = int(value("--repeat"));
        else if (a == "--timeout") o.timeout = int(value("--timeout"));
        else if (a == "--seconds") o.seconds = int(value("--seconds"));
        else if (a == "--from")    o.from = int(value("--from"));
        else if (a == "--to")      o.to = int(value("--to"));
        else if (a == "--program") o.programPath = true;
        else if (a == "--log") {
            if (i + 1 >= argc) { out("ОШИБКА: у ключа --log нет значения\n"); return false; }
            o.logPath = argv[++i];
        } else if (a == "--net") {
            if (i + 1 >= argc) { out("ОШИБКА: у ключа --net нет значения\n"); return false; }
            const std::string v = argv[++i];
            const size_t c = v.find(':');
            o.netHost = (c == std::string::npos) ? v : v.substr(0, c);
            if (c != std::string::npos) o.netPort = uint16_t(std::strtol(v.c_str() + c + 1, nullptr, 10));
        } else {
            out("ОШИБКА: неизвестный ключ «%s». Запустите с --help — будет подсказка.\n", a.c_str());
            return false;
        }
    }
    if (o.repeat < 1) o.repeat = 1;
    if (o.timeout < 100) o.timeout = 100;
    if (o.from < 1) o.from = 1;
    if (o.to > 64) o.to = 64;
    return true;
}

MbPlusConfig configOf(const Options& o) {
    MbPlusConfig c;
    c.adapter = o.adapter;
    std::memcpy(c.route, o.route, sizeof(c.route));
    c.slavePath = uint8_t(o.slavePath);
    c.virtualNode = uint8_t(o.virtualNode);
    c.programPath = o.programPath;
    c.netHost = o.netHost;
    c.netPort = o.netPort;
    c.unitId = o.unitId;
    return c;
}

// Один канал — настоящая плата или виртуальная сеть, как это делает сам
// MBVSim в makeChannelSource.
struct Link {
    std::shared_ptr<MbPlusChannel>        real;
    std::shared_ptr<MbPlusVirtualChannel> virt;
    IChannel* ch = nullptr;

    bool open(const MbPlusConfig& cfg, Role role, std::string& err) {
        if (mbPlusIsVirtual(cfg)) {
            virt = std::make_shared<MbPlusVirtualChannel>();
            if (!virt->openPath(cfg, role, err)) { virt.reset(); return false; }
            ch = virt.get();
        } else {
            real = std::make_shared<MbPlusChannel>();
            if (!real->openPath(cfg, role, err)) { real.reset(); return false; }
            ch = real.get();
        }
        return true;
    }
    void close() {
        if (ch) ch->close();
        ch = nullptr;
        real.reset();
        virt.reset();
    }
};

// ====================================================== шаг 1: драйвер =====
std::string netlibPath() {
#ifdef _WIN32
    const HMODULE h = GetModuleHandleW(L"netlib.dll");
    if (!h) return "";
    wchar_t path[MAX_PATH] = {0};
    if (!GetModuleFileNameW(h, path, MAX_PATH)) return "";
    char utf8[MAX_PATH * 3] = {0};
    WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), nullptr, nullptr);
    return utf8;
#else
    return "";
#endif
}

#ifdef _WIN32
// UTF-16 → UTF-8 для строк из системных API.
static std::string wideToUtf8(const wchar_t* w) {
    if (!w) return std::string();
    const int u = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(u > 0 ? u - 1 : 0), '\0');
    if (u > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], u, nullptr, nullptr);
    return s;
}
#endif

// Журнал приложений Windows: локальная часть драйвера Cyberlogic
// (lMbxApi64M / lMbxApi32M) при каждой загрузке записывает туда своё
// состояние. Смысл кодов взят из таблицы сообщений самой DLL
// (docs/dev/tsxcusbmbp-facts.md, §2.4). Для NETLIB это единственный способ
// узнать, почему устройство не даёт путь: коды ошибок MbxApi NETLIB глотает.
//
// verbose — печатать и «всё в порядке»; иначе только тревожные записи.
// Возвращает true, если журнал говорит, что ввод-вывод драйвера отключён.
bool reportDriverEvents(bool verbose) {
#ifndef _WIN32
    (void)verbose;
    return false;
#else
    HANDLE h = OpenEventLogW(nullptr, L"Application");
    if (!h) {
        if (verbose) step("журнал Windows", "недоступен");
        return false;
    }
    std::vector<unsigned char> buf(64 * 1024);
    bool found = false, disabled = false;
    int scanned = 0;
    while (!found && scanned < 20000) {
        DWORD got = 0, need = 0;
        if (!ReadEventLogW(h, EVENTLOG_SEQUENTIAL_READ | EVENTLOG_BACKWARDS_READ, 0,
                           buf.data(), DWORD(buf.size()), &got, &need)) {
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && need > buf.size()) {
                buf.resize(need);
                continue;
            }
            break;
        }
        for (DWORD off = 0; off + sizeof(EVENTLOGRECORD) <= got;) {
            const EVENTLOGRECORD* r = reinterpret_cast<const EVENTLOGRECORD*>(buf.data() + off);
            if (r->Length < sizeof(EVENTLOGRECORD) || off + r->Length > got) break;
            ++scanned;
            const wchar_t* src =
                reinterpret_cast<const wchar_t*>(buf.data() + off + sizeof(EVENTLOGRECORD));
            if (std::wcsncmp(src, L"Cyberlogic - MBX Driver", 23) == 0) {
                const unsigned id = r->EventID & 0xFFFF;
                const char* meaning = nullptr;
                switch (id) {
                case 0: meaning = "DLL регистрации не загрузилась — ввод-вывод драйвера отключён"; break;
                case 1: meaning = "проверка лицензии продукта не пройдена — ввод-вывод драйвера "
                                  "отключён («Reinstall the product»)"; break;
                case 2: meaning = "пробная копия на N часов — драйвер остановится по таймеру"; break;
                case 3: meaning = "срок пробной копии истёк — ввод-вывод драйвера отключён"; break;
                case 8: meaning = "сервер лицензий Cyberlogic не ответил — ввод-вывод отключён"; break;
                default: meaning = nullptr; break;
                }
                disabled = (id == 0 || id == 1 || id == 3 || id == 8);
                char when[40] = "";
                {
                    const time_t t = time_t(r->TimeGenerated);
                    struct tm tmv;
                    if (localtime_s(&tmv, &t) == 0)
                        std::strftime(when, sizeof(when), "%d.%m.%Y %H:%M:%S", &tmv);
                }
                std::string line = std::string(when) + "  " + wideToUtf8(src) + "  событие " +
                                   num(long(id));
                if (meaning) line += std::string(" — ") + meaning;
                step("журнал Windows", line.c_str());
                found = true;
                break;
            }
            off += r->Length;
        }
    }
    CloseEventLog(h);
    if (!found && verbose) step("журнал Windows", "записей драйвера Cyberlogic нет");
    if (disabled) {
        out("  Это запись самого драйвера: пока она такая, ни одно устройство MBX путь не\n");
        out("  даст, и дело не в MBVSim и не в плате. Справка Cyberlogic по активации —\n");
        out("  Activation_Help.pdf в папке Common Files\\Cyberlogic Shared\\Activation.\n");
    }
    return disabled;
#endif
}

bool checkDriver(const Options& o) {
    out("[Драйвер]\n");
    if (o.adapter < 0) {
        step("режим", "виртуальная сеть — драйвер не нужен");
        step("адрес сети", (o.netHost + ":" + num(o.netPort)).c_str());
        verdict(true, "проверяется код канала, но не плата и не сеть");
        return true;
    }

    const netlib::Api& api = netlib::Api::instance();
    const std::string path = netlibPath();
    if (!path.empty()) step("netlib.dll", path.c_str());
    if (!api.available()) {
        step("библиотека", api.unavailableReason());
        verdict(false, "драйвер Modbus Plus не готов");
        out("  Что проверить:\n");
        out("   • установлен ли драйвер платы (Cyberlogic MBX или драйвер Schneider);\n");
        out("   • программа 64-разрядная и ищет C:\\Windows\\System32\\netlib.dll;\n");
        out("   • видна ли плата в редакторе настроек драйвера.\n\n");
        return false;
    }
    step("разрядность программы", sizeof(void*) == 8 ? "64 бита" : "32 бита");
    step("ncb_open / ncb_close", "есть");
    step("ncb_send / ncb_receive", "есть");
    step("ncb_receive_wait", "есть");
    step("ncb_cancel", "есть");
    step("ncb_set_slave_login", "есть");
    step("ncb_reset", api.reset ? "есть" : "нет (не обязательна)");
    step("ncb_status", api.status ? "есть" : "нет (не обязательна)");
    verdict(true, "библиотека на месте, все нужные функции найдены");
    reportDriverEvents(false);
    return true;
}

// ======================================================== шаг 2: путь ======
bool openLink(const Options& o, Role role, Link& link) {
    const MbPlusConfig cfg = configOf(o);
    const std::string name = mbPlusPathName(cfg, role);
    out("[Путь]\n");
    step("имя пути", name.c_str());
    step("адаптер", o.adapter < 0 ? "виртуальная сеть" : num(o.adapter).c_str());
    std::string err;
    if (!link.open(cfg, role, err)) {
        step("ncb_open", err.c_str());
#ifdef _WIN32
        if (o.adapter >= 0) {
            char b[64];
            std::snprintf(b, sizeof(b), "%lu (может не относиться к делу)",
                          static_cast<unsigned long>(GetLastError()));
            step("код Windows после вызова", b);
        }
#endif
        verdict(false, "путь занять не удалось");
        out("  Что проверить:\n");
        out("   • тот ли номер адаптера: это номер устройства MBX из редактора\n");
        out("     настроек драйвера, а не адрес узла. Пункт «Поиск» перебирает 0…7;\n");
        out("   • создано ли и запущено ли устройство в MBX Driver Configuration Editor;\n");
        out("   • не заняты ли все восемь путей этого вида другой программой;\n");
        out("   • для слейва — не занят ли этот же номер пути кем-то ещё.\n\n");
        return false;
    }
    step("ncb_open", "путь занят");
    verdict(true, "адаптер принял путь");
    return true;
}

// ===================================================== шаг 3: обмен ========
bool buildRequest(const Options& o, PduBuf& pdu) {
    if (o.fc == 8) return req::diagnostics(pdu, 0x0000, 0xA5A5);   // возврат данных запроса
    if (o.fc == 1 || o.fc == 2 || o.fc == 3 || o.fc == 4)
        return req::read(pdu, o.fc, o.addr, o.count);
    out("ОШИБКА: код функции %u эта проверка не шлёт — только 1, 2, 3, 4 и 8.\n",
        unsigned(o.fc));
    return false;
}

std::string requestText(const Options& o) {
    char b[160];
    if (o.fc == 8) {
        std::snprintf(b, sizeof(b), "FC 08 — возврат данных запроса (узел ничего не меняет)");
        return b;
    }
    const char* what = o.fc == 1 ? "катушек (0x)"
                     : o.fc == 2 ? "дискретных входов (1x)"
                     : o.fc == 3 ? "регистров хранения (4x)"
                                 : "регистров ввода (3x)";
    std::snprintf(b, sizeof(b), "FC %02u — чтение %u %s с адреса %u", unsigned(o.fc),
                  unsigned(o.count), what, unsigned(o.addr));
    return b;
}

void showResponse(const Options& o, const uint8_t* req, size_t reqLen, const uint8_t* resp,
                  size_t respLen) {
    const RespInfo r = parseResponse(resp, respLen, req, reqLen);
    if (!r.ok) {
        if (r.exception) {
            char b[160];
            std::snprintf(b, sizeof(b), "узел ответил исключением %u — %s",
                          unsigned(r.exception), excName(r.exception));
            step("разбор", b);
            out("  Это ответ узла, а не сбой связи: связь работает, а вот адреса\n"
                "  или код функции узлу не подходят. Попробуйте другой --addr или --fc.\n");
        } else {
            step("разбор", r.error ? r.error : "ответ не разобран");
        }
        return;
    }
    if (o.fc == 8) {
        step("разбор", "узел вернул данные запроса — петля замкнулась");
        return;
    }
    std::string vals;
    char t[32];
    if (o.fc == 1 || o.fc == 2) {
        const uint16_t n = o.count ? o.count : 1;
        std::unique_ptr<bool[]> bits(new bool[n]);
        unpackBits(r.data, n, bits.get());
        for (uint16_t k = 0; k < n && k < 32; ++k) {
            std::snprintf(t, sizeof(t), "%d ", bits[k] ? 1 : 0);
            vals += t;
        }
    } else {
        for (uint16_t k = 0; k < o.count && k < 16 && (k * 2 + 1) < r.dataLen; ++k) {
            std::snprintf(t, sizeof(t), "%u ", unsigned(rd16(r.data + k * 2)));
            vals += t;
        }
    }
    if (o.count > 32) vals += "…";
    if (!vals.empty() && vals.back() == ' ') vals.pop_back();
    step("значения", vals.empty() ? "(пусто)" : vals.c_str());
}

// Один обмен. 0 — ответ получен, 1 — тайм-аут, 2 — ошибка канала (lastError).
int exchange(IChannel& ch, const PduBuf& pdu, int timeoutMs, uint8_t* resp, int& respLen,
             uint32_t& ms) {
    ch.purge();
    const uint64_t t0 = nowMicros();
    if (ch.write(pdu.data, int(pdu.len)) != int(pdu.len)) return 2;
    const int n = ch.read(resp, kMaxPdu, timeoutMs);
    ms = uint32_t((nowMicros() - t0) / 1000);
    if (n == CH_TIMEOUT) return 1;
    if (n <= 0) return 2;
    respLen = n;
    return 0;
}

bool runNode(const Options& o, Link& link, bool loopMode) {
    PduBuf pdu;
    if (!buildRequest(o, pdu)) return false;

    out("[Обмен]\n");
    step("маршрут", mbPlusRouteText(o.route).c_str());
    step("запрос", requestText(o).c_str());
    step("байты запроса", hex(pdu.data, pdu.len).c_str());

    uint8_t  resp[kMaxPdu];
    int      respLen = 0;
    uint32_t ms = 0;
    const int rc = exchange(*link.ch, pdu, o.timeout, resp, respLen, ms);
    if (rc == 1) {
        step("ответ", "узел не ответил (тайм-аут)");
        verdict(false, "узел молчит");
        out("  Что проверить:\n");
        out("   • тот ли адрес узла в маршруте и есть ли этот узел в сети («Поиск»);\n");
        out("   • горит ли индикатор активности на плате — идёт ли обмен вообще;\n");
        out("   • не мал ли --timeout: при загруженной сети ответ может идти дольше.\n\n");
        return false;
    }
    if (rc == 2) {
        step("ответ", link.ch->lastError());
        verdict(false, "драйвер отказал в передаче");
        out("  «Узел не ответил или его нет в сети» — это ответ самого драйвера:\n");
        out("  плата не нашла такого узла. Сверьте адрес через «Поиск».\n\n");
        return false;
    }
    char b[64];
    std::snprintf(b, sizeof(b), "получен за %u мс", unsigned(ms));
    step("ответ", b);
    step("байты ответа", hex(resp, size_t(respLen)).c_str());
    showResponse(o, pdu.data, pdu.len, resp, size_t(respLen));
    verdict(true, "узел отвечает");

    if (!loopMode) return true;

    out("[Устойчивость связи: %d обменов]\n", o.repeat);
    int ok = 1, timeouts = 0, errors = 0;
    uint32_t minMs = ms, maxMs = ms;
    uint64_t sumMs = ms;
    for (int i = 1; i < o.repeat; ++i) {
        const int r = exchange(*link.ch, pdu, o.timeout, resp, respLen, ms);
        if (r == 0) {
            ++ok;
            sumMs += ms;
            if (ms < minMs) minMs = ms;
            if (ms > maxMs) maxMs = ms;
        } else if (r == 1) {
            ++timeouts;
        } else {
            ++errors;
        }
        if ((i + 1) % 10 == 0 || i + 1 == o.repeat)
            progress("    сделано %d из %d: ответов %d, тайм-аутов %d, ошибок %d     \r",
                     i + 1, o.repeat, ok, timeouts, errors);
    }
    progress("\n");
    step("ответов", (num(ok) + " из " + num(o.repeat)).c_str());
    step("тайм-аутов", num(timeouts).c_str());
    step("ошибок канала", num(errors).c_str());
    if (ok) {
        std::snprintf(b, sizeof(b), "мин %u, среднее %u, макс %u мс", unsigned(minMs),
                      unsigned(sumMs / uint64_t(ok)), unsigned(maxMs));
        step("время ответа", b);
    }
    const bool good = (timeouts == 0 && errors == 0);
    verdict(good, good ? "связь устойчива" : "связь есть, но с потерями — смотрите числа выше");
    return good;
}

// ===================================================== поиск ===============
// Какие устройства MBX вообще есть: пробуем занять путь на каждом номере.
// Занятие пути ничего не шлёт в сеть — это разговор только с драйвером.
std::vector<int> findAdapters(const Options& o) {
    std::vector<int> live;
    out("[Поиск адаптеров: устройства MBX 0…7]\n");
    for (int a = 0; a < 8; ++a) {
        Options one = o;
        one.adapter = a;
        one.route[0] = 1;
        for (int k = 1; k < 5; ++k) one.route[k] = 0;
        Link link;
        std::string err;
        char name[32];
        std::snprintf(name, sizeof(name), "устройство %d", a);
        if (link.open(configOf(one), ROLE_MASTER, err)) {
            step(name, "есть — путь занялся");
            live.push_back(a);
            link.close();
        } else {
            step(name, "нет");
        }
    }
    if (live.empty()) {
        verdict(false, "ни одно устройство MBX не приняло путь");
        if (reportDriverEvents(true)) return live;
        out("  Библиотека на месте, но ни одно устройство драйвера путь не даёт. Номер\n");
        out("  устройства в ncb_open — это номер LogicalDevice в настройках Cyberlogic;\n");
        out("  у USB-адаптера TSXCUSBMBP он обычно 0 (docs/dev/tsxcusbmbp-facts.md).\n");
        out("  Плата в диспетчере устройств — это только ядро; MBX-устройство поверх неё\n");
        out("  создаёт и ведёт сам драйвер Cyberlogic. По его справке и KB2011-01:\n");
        out("   1. Демо-режим. Без активации драйвер работает две недели, потом — по два\n");
        out("      часа после каждой перезагрузки, а дальше «работает», но обмен запрещает.\n");
        out("      MBX Driver Configuration Editor → вкладка Diagnostics: там написано,\n");
        out("      активирован продукт или demo. Если demo — перезагрузить и проверять\n");
        out("      в первые два часа.\n");
        out("   2. Вкладка MBX Devices: есть ли устройство вашей платы и какой у него\n");
        out("      Device Number. Это не адрес узла. Старые интерфейсы, включая NETLIB,\n");
        out("      видят только устройства 0 и 1 — нужно устройство с номером 0.\n");
        out("      Лишние и «мёртвые» устройства удалить, перезагрузить.\n");
        out("   3. Эталон — MBX Demo (кнопка на вкладке Diagnostics): [1] Set Device\n");
        out("      Number → 0; [C] Device Information → Device Status должен быть On-Line,\n");
        out("      Last Crash Code 0x0; [B] Read Device Status → карта узлов: I — наш,\n");
        out("      U — чужие живые; [2] Read Selected Node → маршрут и регистр 40001.\n");
        out("      «Error code 1806» в MBX Demo = устройства с таким номером нет.\n");
        out("   4. Если MBX Demo читает, а эта проверка — нет, дело в нашем вызове:\n");
        out("      пришлите журнал и снимки экранов [C] и [B].\n\n");
    } else {
        verdict(true, "адаптеров найдено: " + num(long(live.size())));
    }
    return live;
}

// Все узлы одной сети: по одному запросу на чтение на каждый адрес. prefix —
// маршрут до моста (пусто — своя сеть); узел дописывается последним переходом.
//
// Ответом считается всё, что доказывает присутствие узла: данные, исключение
// Modbus и отказ драйвера вроде «узел не слушает». Молчание и «узла нет в
// сети» — отсутствие.
//
// earlyAbort — для полного поиска: если первые восемь проб за кандидатом в
// мосты кончились одним и тем же отказом драйвера (не тайм-аутом), узел
// маршруты не пропускает, и остальные 56 проб ни к чему.
struct ScanResult {
    std::vector<int> nodes;
    bool aborted = false;
    std::string abortWhy;
};

std::string routePrefixText(const uint8_t* prefix, int len) {
    std::string s;
    for (int k = 0; k < len; ++k) s += (k ? "." : "") + num(prefix[k]);
    return s;
}

ScanResult scanNetwork(const Options& o, int adapter, const uint8_t* prefix, int prefixLen,
                       bool earlyAbort) {
    ScanResult res;
    if (prefixLen > 4) prefixLen = 4;
    const std::string pre = routePrefixText(prefix, prefixLen);
    if (prefixLen) out("[Узлы за мостом %s (адаптер %d): адреса %d…%d]\n", pre.c_str(), adapter, o.from, o.to);
    else if (adapter < 0) out("[Узлы виртуальной сети: адреса %d…%d]\n", o.from, o.to);
    else out("[Узлы в сети адаптера %d: адреса %d…%d]\n", adapter, o.from, o.to);
    out("  Каждому адресу уходит один запрос на чтение, в сеть ничего не пишется.\n");

    PduBuf pdu;
    if (!buildRequest(o, pdu)) return res;

    int probes = 0;
    std::string firstErr;
    bool sameErr = true;
    for (int node = o.from; node <= o.to; ++node) {
        progress("  опрашиваю %s%s%d…   \r", pre.c_str(), prefixLen ? "." : "", node);
        Options one = o;
        one.adapter = adapter;
        std::memset(one.route, 0, sizeof(one.route));
        for (int k = 0; k < prefixLen; ++k) one.route[k] = prefix[k];
        one.route[prefixLen] = uint8_t(node);

        Link link;
        std::string err;
        if (!link.open(configOf(one), ROLE_MASTER, err)) {
            progress("                                        \r");
            out("  узел %-3d  путь занять не удалось: %s\n", node, err.c_str());
            continue;
        }
        uint8_t  resp[kMaxPdu];
        int      respLen = 0;
        uint32_t ms = 0;
        const int rc = exchange(*link.ch, pdu, o.timeout, resp, respLen, ms);
        progress("                                        \r");
        ++probes;
        if (rc == 0) {
            const RespInfo r = parseResponse(resp, size_t(respLen), pdu.data, pdu.len);
            char what[128];
            if (r.ok) std::snprintf(what, sizeof(what), "ответил за %u мс", unsigned(ms));
            else if (r.exception)
                std::snprintf(what, sizeof(what), "ответил исключением %u (%s) — узел есть",
                              unsigned(r.exception), excName(r.exception));
            else std::snprintf(what, sizeof(what), "ответил, но разобрать не вышло: %s",
                               hex(resp, size_t(respLen)).c_str());
            out("  узел %-3d  %s\n", node, what);
            res.nodes.push_back(node);
            sameErr = false;
        } else if (rc == 2) {
            const std::string e = link.ch->lastError();
            const bool absent = e.find("не ответил") != std::string::npos ||
                                e.find("нет в сети") != std::string::npos;
            if (!absent) {
                // «Узел не слушает», «сессия закрыта удалённым узлом», «сессия
                // прервана» — такое может сказать только живой узел: это
                // находка, а не отказ. Прочие отказы показываем как есть.
                const bool alive = e.find("не слушает") != std::string::npos ||
                                   e.find("удалённым узлом") != std::string::npos ||
                                   e.find("прервана") != std::string::npos;
                out("  узел %-3d  %s%s\n", node, e.c_str(), alive ? " — узел есть" : "");
                if (alive) res.nodes.push_back(node);
            }
            if (firstErr.empty()) firstErr = e;
            else if (e != firstErr) sameErr = false;
        } else {
            sameErr = false;              // тайм-аут: маршрут прошёл, за ним пусто
        }
        link.close();

        if (earlyAbort && probes == 8 && res.nodes.empty() && sameErr && !firstErr.empty()) {
            res.aborted = true;
            res.abortWhy = firstErr;
            out("  первые 8 проб — один и тот же отказ «%s»: узел %s маршруты не пропускает,\n"
                "  дальше не ищем\n", firstErr.c_str(), pre.c_str());
            break;
        }
    }
    if (!res.aborted) {
        step("откликнулось узлов", num(long(res.nodes.size())).c_str());
        // За хост-адаптером (SA85, PCI-85) второй переход — не узел чужой сети,
        // а номер пути слейва 1…8. Если ответили только такие адреса, честно
        // говорим об этом вместо «нашлась сеть».
        bool onlyPaths = prefixLen && !res.nodes.empty();
        for (int n : res.nodes) if (n > 8) onlyPaths = false;
        if (onlyPaths)
            out("  ВНИМАНИЕ: откликнулись только адреса 1…8 — это может быть не сеть за мостом,\n"
                "  а восемь путей слейва хост-адаптера (компьютера с платой) на узле %s.\n",
                pre.c_str());
        verdict(!res.nodes.empty(), !res.nodes.empty() ? "сеть видна" : "никто не ответил");
    } else {
        out("\n");
    }
    return res;
}

std::vector<int> scanAdapters(const Options& o, bool& ok) {
    std::vector<int> adapters;
    ok = true;
    if (o.adapter < 0) adapters.push_back(-1);
    else if (o.allAdapters) {
        adapters = findAdapters(o);
        if (adapters.empty()) ok = false;
    } else adapters.push_back(o.adapter);
    return adapters;
}

bool runScan(const Options& o) {
    bool ok = false;
    const std::vector<int> adapters = scanAdapters(o, ok);
    if (!ok) return false;
    int total = 0;
    for (int a : adapters) total += int(scanNetwork(o, a, o.via, o.viaLen, false).nodes.size());
    if (!total && !o.viaLen && o.adapter >= 0) {
        out("  Что проверить:\n");
        out("   • подключён ли кабель и есть ли в сегменте хоть один работающий узел;\n");
        out("   • принимают ли узлы выбранный код функции — попробуйте --fc 8 или --fc 4;\n");
        out("   • узлы в другой сети ищутся за мостом: --via <адрес моста>.\n\n");
    }
    return total > 0;
}

// Полный поиск: своя сеть, затем каждый найденный узел — как мост. Глубже одного
// моста не идём автоматически: за найденной сетью ищут уже вручную, задав
// маршрут до её моста (--via 8.3 или пункт «Поиск за мостом»).
bool runDiscover(const Options& o) {
    bool ok = false;
    const std::vector<int> adapters = scanAdapters(o, ok);
    if (!ok) return false;
    out("  Полный поиск идёт долго: до 64 проб за каждым найденным узлом, и так до трёх\n");
    out("  мостов в глубину. Отказаться — Ctrl+C; найденное к этому моменту уже в журнале.\n\n");

    // Сети обходятся в ширину: своя, потом за каждым найденным узлом, потом
    // за каждым узлом найденных сетей — пока хватает переходов маршрута. Глубже
    // трёх мостов автоматически не идём (в маршруте всего пять чисел, а путь
    // через три моста на практике уже редкость); дальше — пункт «Поиск за
    // мостом» с маршрутом вручную. Сеть, где откликнулись только адреса 1…8,
    // как мост не пробуется: это почти наверняка пути хост-адаптера.
    struct Net { int adapter; std::vector<uint8_t> prefix; std::vector<int> nodes; };
    std::vector<Net> nets;
    const size_t maxHops = 3;
    for (int a : adapters) {
        std::vector<std::vector<uint8_t>> queue;
        queue.push_back({});
        for (size_t qi = 0; qi < queue.size(); ++qi) {
            const std::vector<uint8_t> prefix = queue[qi];
            const ScanResult r = scanNetwork(o, a, prefix.data(), int(prefix.size()),
                                             !prefix.empty());
            if (r.nodes.empty()) continue;
            nets.push_back({a, prefix, r.nodes});
            bool onlyPaths = !prefix.empty();
            for (int n : r.nodes) if (n > 8) onlyPaths = false;
            if (onlyPaths || prefix.size() >= maxHops) continue;
            for (int bridge : r.nodes) {
                std::vector<uint8_t> next = prefix;
                next.push_back(uint8_t(bridge));
                queue.push_back(next);
            }
        }
    }

    out("[Что нашлось]\n");
    if (nets.empty()) {
        verdict(false, "ни одного узла");
        return false;
    }
    for (const Net& n : nets) {
        std::string list;
        for (int x : n.nodes) list += (list.empty() ? "" : ", ") + num(x);
        char where[96];
        if (n.prefix.empty()) std::snprintf(where, sizeof(where), "адаптер %d, своя сеть", n.adapter);
        else std::snprintf(where, sizeof(where), "адаптер %d, за %s", n.adapter,
                           routePrefixText(n.prefix.data(), int(n.prefix.size())).c_str());
        step(where, list.c_str());
    }
    out("  Маршрут до узла за мостом — «<мост>.<узел>», например 8.3; через два моста —\n");
    out("  8.3.5. Глубже трёх мостов ищите пунктом «Поиск за мостом», задав маршрут.\n");
    verdict(true, "сетей найдено: " + num(long(nets.size())));
    return true;
}

// ===================================================== режим slave =========
// Маленькое устройство в памяти — чтобы чужому мастеру было что прочитать.
void fillDevice(SlaveDevice& dev, uint8_t unitId) {
    dev.unitId = unitId;
    dev.name = "Проверка MB+";
    dev.defineBlock(TBL_COIL, 0, 32);
    dev.defineBlock(TBL_DISCRETE, 0, 32);
    dev.defineBlock(TBL_INPUT, 0, 32);
    dev.defineBlock(TBL_HOLDING, 0, 32);
    for (uint16_t i = 0; i < 32; ++i) {
        dev.holding.set(i, uint16_t(1000 + i));
        dev.input.set(i, uint16_t(2000 + i));
        dev.coil.set(i, (i % 2) == 0);
        dev.discrete.set(i, (i % 3) == 0);
    }
}

// Цикл слейва: принять, ответить, посчитать. quiet — без построчного вывода
// (так работает слейв в репетиции, чтобы не мешать мастеру в том же окне).
void slaveLoop(IChannel& ch, SlaveDevice& dev, int seconds, bool quiet, int& got, int& answered,
               const bool* stopFlag) {
    const uint64_t deadline = nowMillis() + uint64_t(seconds) * 1000ull;
    uint8_t buf[kMaxPdu];
    while (nowMillis() < deadline && !(stopFlag && *stopFlag)) {
        const int n = ch.read(buf, kMaxPdu, 300);
        if (n == CH_TIMEOUT) continue;
        if (n <= 0) {
            if (!quiet) out("  сбой канала: %s\n", ch.lastError());
            if (ch.errorIsFatal()) break;
            continue;
        }
        ++got;
        if (!quiet) out("  запрос  %s\n", hex(buf, size_t(n)).c_str());
        SlaveResult res;
        {
            std::lock_guard g(dev.mtx);
            res = slaveProcess(dev, buf, size_t(n), false);
        }
        if (!res.respond) {
            if (!quiet) out("  ответ   не требуется\n");
            continue;
        }
        if (ch.write(res.pdu.data, int(res.pdu.len)) != int(res.pdu.len)) {
            if (!quiet) out("  ответ   отправить не удалось: %s\n", ch.lastError());
            continue;
        }
        ++answered;
        if (!quiet) out("  ответ   %s%s\n", hex(res.pdu.data, res.pdu.len).c_str(),
                        res.exception ? "  (исключение)" : "");
    }
}

bool runSlave(const Options& o, Link& link) {
    SlaveDevice dev;
    fillDevice(dev, o.unitId);
    out("[Приём запросов от чужого мастера]\n");
    step("наш путь", link.ch->peer());
    step("адресный байт", num(o.unitId).c_str());
    out("  Что отдаём: катушки и дискретные входы 0…31, регистры 4x = 1000+адрес,\n");
    out("  регистры 3x = 2000+адрес. Обращаться к нам маршрутом «<наш узел>.%d».\n",
        o.slavePath);
    out("  Слушаем %d с. Прервать раньше — Ctrl+C.\n\n", o.seconds);

    int got = 0, answered = 0;
    slaveLoop(*link.ch, dev, o.seconds, false, got, answered, nullptr);
    out("\n");
    step("пришло запросов", num(got).c_str());
    step("отправлено ответов", num(answered).c_str());
    verdict(got > 0, got > 0 ? "нас видно в сети и мы отвечаем"
                             : "за это время к нам никто не обратился");
    if (!got) {
        out("  Что проверить:\n");
        out("   • тем ли маршрутом обращается мастер: «<адрес нашего узла>.%d»;\n", o.slavePath);
        out("   • не занят ли этот же номер пути другой программой;\n");
        out("   • адрес нашего узла задан переключателями на самой плате.\n\n");
    }
    return got > 0;
}

// ============================================= опытная проверка: ncb_status =
// Функция есть в библиотеке, но раскладка её ответа в доступных источниках не
// подтверждена: в руководстве 1994 года она для 16 разрядов, а по самой
// библиотеке её никто не снимал. Поэтому поля НЕ разбираются — показываются
// код возврата, документированные поля NCB и сырые байты буфера. Буфер под
// ответ подставляем свой: NCB_BUFFER и NCB_LENGTH — документированные поля
// «указатель на буфер сообщения» и «его длина», и ровно так их заполняет
// ncb_send. Так библиотека никогда не получит пустого указателя.
bool runStatus(const Options& o) {
    out("[Состояние адаптера — опытная проверка]\n");
    out("  Раскладка ответа ncb_status не подтверждена, поэтому ниже только код\n");
    out("  возврата и сырые байты. Пришлите их — по ним можно будет сверить поля.\n\n");
    const netlib::Api& api = netlib::Api::instance();
    if (o.adapter < 0 || !api.available() || !api.status) {
        step("ncb_status", "недоступна: нужен драйвер и настоящий адаптер");
        verdict(false, "проверка не выполнена");
        return false;
    }
    MbPlusConfig cfg = configOf(o);
    const std::string name = mbPlusPathName(cfg, ROLE_MASTER);
    netlib::NCB* ncb = api.open(name.c_str(), o.adapter);
    if (!ncb) {
        step("ncb_open", "путь занять не удалось");
        verdict(false, "без пути состояние не спросить");
        return false;
    }
    step("путь", name.c_str());
    std::vector<uint8_t> buf(512, 0);
    char* const keepBuffer = ncb->buffer;
    const uint16_t keepLength = ncb->length;
    ncb->buffer = reinterpret_cast<char*>(buf.data());
    ncb->length = uint16_t(buf.size());
    const int rc = api.status(ncb, o.adapter);
    char b[160];
    std::snprintf(b, sizeof(b), "%d — %s", rc, netlib::retcodeText(uint8_t(rc)));
    step("код возврата", b);
    std::snprintf(b, sizeof(b), "retcode %02X, length %u, lana %u, cmd_cplt %02X",
                  unsigned(ncb->retcode), unsigned(ncb->length), unsigned(ncb->lanaNum),
                  unsigned(ncb->cmdCplt));
    step("поля NCB после вызова", b);
    size_t shown = ncb->length;
    if (shown > buf.size()) shown = buf.size();
    if (shown == 0) shown = 64;
    out("  буфер (%u байт):\n", unsigned(shown));
    for (size_t i = 0; i < shown; i += 16) {
        const size_t n = (shown - i) < 16 ? (shown - i) : 16;
        out("    %04X  %s\n", unsigned(i), hex(buf.data() + i, n).c_str());
    }
    ncb->buffer = keepBuffer;
    ncb->length = keepLength;
    api.close(ncb);
    verdict(rc == netlib::ERR_SUCCESS, rc == netlib::ERR_SUCCESS ? "адаптер ответил"
                                                                   : "адаптер отказал");
    return rc == netlib::ERR_SUCCESS;
}

// ================================================= репетиция без платы =====
// Обе стороны в виртуальной сети и в одном процессе: слейв в своём потоке на
// узле 5, мастер — здесь. Платы и драйвера это не касается; так проверяется,
// что сама программа и понимание маршрутов верны.
bool runRehearsal(const Options& o) {
    out("[Репетиция без платы]\n");
    Options so = o;
    so.adapter = -1;
    so.virtualNode = 5;
    so.slavePath = 1;
    Link slaveLink;
    std::string err;
    if (!slaveLink.open(configOf(so), ROLE_SLAVE, err)) {
        step("слейв, узел 5", err.c_str());
        verdict(false, "виртуальная сеть не поднялась");
        return false;
    }
    step("слейв, узел 5", slaveLink.ch->peer());

    SlaveDevice dev;
    fillDevice(dev, o.unitId);
    bool stop = false;
    int got = 0, answered = 0;
    std::thread th([&] { slaveLoop(*slaveLink.ch, dev, 30, true, got, answered, &stop); });

    Options mo = o;
    mo.adapter = -1;
    mo.virtualNode = 9;
    mo.route[0] = 5;
    mo.route[1] = 1;
    for (int k = 2; k < 5; ++k) mo.route[k] = 0;
    mo.fc = 3;
    mo.addr = 0;
    mo.count = 4;
    mo.repeat = 20;
    Link master;
    bool ok = master.open(configOf(mo), ROLE_MASTER, err);
    if (!ok) {
        step("мастер, узел 9", err.c_str());
    } else {
        step("мастер, узел 9", master.ch->peer());
        out("\n");
        ok = runNode(mo, master, true);
        master.close();
    }
    stop = true;
    th.join();
    slaveLink.close();
    step("слейв принял запросов", num(got).c_str());
    verdict(ok && got > 0, ok && got > 0 ? "обе стороны программы работают"
                                         : "репетиция не прошла — это ошибка программы, не платы");
    return ok && got > 0;
}

// ========================================================= запуск ==========
void banner(const Options& o) {
    line();
    out(" Проверка Modbus Plus — MBVSim %s\n", MBVSIM_VERSION);
    out(" Режим: %s\n", o.mode.c_str());
    line();
    out("\n");
}

int runMode(Options& o) {
    banner(o);
    bool ok = false;
    if (o.mode == "drv") {
        ok = checkDriver(o);
        line();
        out(" ВЕРДИКТ: %s\n", ok ? "драйвер готов. Теперь проверьте сеть: поиск, обмен или слейв"
                               : "драйвер не готов");
        line();
        return ok ? 0 : 1;
    }
    if (o.mode == "rehearsal") {
        ok = runRehearsal(o);
        line();
        out(" ВЕРДИКТ: %s\n", ok ? "программа исправна, можно идти к плате"
                               : "ошибка в самой программе");
        line();
        return ok ? 0 : 1;
    }
    if (!checkDriver(o)) return 1;
    if (o.mode == "scan" || o.mode == "discover") {
        ok = (o.mode == "scan") ? runScan(o) : runDiscover(o);
        line();
        out(" ВЕРДИКТ: %s\n", ok ? "узлы в сети найдены" : "узлы не найдены");
        line();
        return ok ? 0 : 1;
    }
    if (o.mode == "status") {
        ok = runStatus(o);
        line();
        out(" ВЕРДИКТ: %s\n", ok ? "адаптер ответил на запрос состояния" : "ответа нет");
        line();
        return ok ? 0 : 1;
    }
    const bool slaveMode = (o.mode == "slave");
    if (slaveMode && !mbPlusSlavePathValid(o.slavePath)) {
        out("ОШИБКА: номер пути слейва — от 1 до %d.\n", kMbPlusSlavePaths);
        return 2;
    }
    if (o.mode != "node" && o.mode != "loop" && !slaveMode) {
        out("ОШИБКА: неизвестный режим «%s». Запустите с --help — будет подсказка.\n",
            o.mode.c_str());
        return 2;
    }
    Link link;
    if (!openLink(o, slaveMode ? ROLE_SLAVE : ROLE_MASTER, link)) return 1;
    ok = slaveMode ? runSlave(o, link) : runNode(o, link, o.mode == "loop");
    link.close();
    line();
    out(" ВЕРДИКТ: %s\n", ok ? "канал Modbus Plus работает"
                             : "канал не прошёл проверку — смотрите шаг выше");
    line();
    return ok ? 0 : 1;
}

// Меню. Настройки живут между пунктами: номер адаптера, узел, путь слейва.
bool askNumber(const char* prompt, long& v, long lo, long hi) {
    out("%s [%ld]: ", prompt, v);
    std::string s;
    if (!g_con.readLine(s)) return false;
    if (s.empty()) return true;
    char* end = nullptr;
    const long n = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || n < lo || n > hi) {
        out("  Нужно число от %ld до %ld.\n", lo, hi);
        return true;
    }
    v = n;
    return true;
}

void pause() {
    progress("\nНажмите Enter, чтобы вернуться в меню… ");
    std::string s;
    g_con.readLine(s);
}

int menu(Options& base) {
    for (;;) {
        // Само меню в журнал не пишем: там нужны результаты, а не экран.
        FILE* keepLog = g_con.log;
        g_con.log = nullptr;
        out("\n");
        line();
        out(" Проверка Modbus Plus — MBVSim %s\n", MBVSIM_VERSION);
        line();
        out(" Адаптер MBX: %s   Узел/маршрут: %s   Путь слейва: %d\n",
            base.adapter < 0 ? "виртуальная сеть" : num(base.adapter).c_str(),
            mbPlusRouteText(base.route).c_str(), base.slavePath);
        if (!base.logPath.empty()) out(" Журнал: %s\n", base.logPath.c_str());
        line();
        out("  1  Драйвер — проверить библиотеку, сеть не трогается\n");
        out("  2  Поиск — адаптеры MBX и узлы своей сети\n");
        out("  3  Полный поиск — своя сеть и сети за каждым найденным узлом (долго)\n");
        out("  4  Поиск за мостом — узлы за заданным маршрутом (8 или 8.3)\n");
        out("  5  Обмен с узлом\n");
        out("  6  Длительная проверка связи (200 обменов)\n");
        out("  7  Слейв — принимать запросы от чужого мастера\n");
        out("  8  Состояние адаптера — ncb_status, сырые байты (опытная)\n");
        out("  9  Репетиция без платы — обе стороны в виртуальной сети\n");
        line();
        out("  A  Сменить адаптер      N  Сменить узел/маршрут      P  Сменить путь слейва\n");
        out("  0  Выход\n");
        out("\nЧто делаем? ");
        std::string s;
        const bool gotLine = g_con.readLine(s);
        g_con.log = keepLog;
        if (!gotLine) return 0;
        while (!s.empty() && s.back() == ' ') s.pop_back();
        if (s.empty()) continue;
        const char c = s[0];
        Options o = base;
        o.logPath = base.logPath;
        if (c == '0') return 0;
        if (c == 'a' || c == 'A') {
            long v = base.adapter;
            if (askNumber("Номер устройства MBX (не адрес узла; -1 — виртуальная сеть)", v, -1, 15))
                base.adapter = int(v);
            continue;
        }
        if (c == 'n' || c == 'N') {
            out("Адрес узла 1…64 или маршрут через мосты, например 8.3 [%s]: ",
                mbPlusRouteText(base.route).c_str());
            std::string r;
            if (!g_con.readLine(r)) return 0;
            if (!r.empty()) {
                std::string err;
                uint8_t tmp[5];
                if (mbPlusRouteParse(r, tmp, err)) std::memcpy(base.route, tmp, sizeof(tmp));
                else out("  %s\n", err.c_str());
            }
            continue;
        }
        if (c == 'p' || c == 'P') {
            long v = base.slavePath;
            if (askNumber("Номер пути слейва, 1…8", v, 1, 8)) base.slavePath = int(v);
            continue;
        }
        switch (c) {
            case '1': o.mode = "drv"; break;
            case '2': o.mode = "scan"; o.timeout = 500; o.allAdapters = (base.adapter >= 0); break;
            case '3': o.mode = "discover"; o.timeout = 500; o.allAdapters = (base.adapter >= 0); break;
            case '4': {
                o.mode = "scan";
                o.timeout = 500;
                o.allAdapters = false;
                out("Поиск за мостом: мост — узел нашей сети (8) или цепочка мостов (8.3);\n");
                out("за ним опрашиваются адреса 1…64.\n");
                out("Маршрут до моста [%d]: ", int(base.route[0]));
                std::string r;
                if (!g_con.readLine(r)) return 0;
                if (r.empty()) r = num(base.route[0]);
                uint8_t tmp[5];
                std::string err;
                if (!mbPlusRouteParse(r, tmp, err)) { out("  %s\n", err.c_str()); continue; }
                o.viaLen = 0;
                for (int k = 0; k < 4 && tmp[k]; ++k) o.via[o.viaLen++] = tmp[k];
                break;
            }
            case '5': o.mode = "node"; o.count = 4; break;
            case '6': o.mode = "loop"; o.repeat = 200; break;
            case '7': o.mode = "slave"; o.seconds = 120; break;
            case '8': o.mode = "status"; break;
            case '9': o.mode = "rehearsal"; break;
            default:
                out("  Такого пункта нет.\n");
                continue;
        }
        out("\n");
        runMode(o);
        pause();
    }
}

}  // namespace

#ifdef _WIN32
// Если что-то упадёт внутри библиотеки драйвера (а именно это и бывает при
// неверной раскладке структуры), окно не должно просто исчезнуть: показываем
// код исключения и ждём, чтобы его успели прочитать. Последняя строка журнала
// перед этим сообщением скажет, на каком шаге это случилось.
LONG WINAPI onCrash(EXCEPTION_POINTERS* ep) {
    char b[256];
    std::snprintf(b, sizeof(b),
                  "\n\nПРОГРАММА УПАЛА: исключение 0x%08lX по адресу %p.\n"
                  "Это случилось внутри последнего шага, который виден выше. Пришлите журнал.\n"
                  "Нажмите Enter… ",
                  static_cast<unsigned long>(ep->ExceptionRecord->ExceptionCode),
                  ep->ExceptionRecord->ExceptionAddress);
    g_con.write(b, std::strlen(b));
    std::string s;
    g_con.readLine(s);
    if (g_con.log) std::fclose(g_con.log);
    return EXCEPTION_EXECUTE_HANDLER;
}
#endif

int main(int argc, char** argv) {
    g_con.init();
#ifdef _WIN32
    SetUnhandledExceptionFilter(onCrash);
#endif
    Options o;
    if (!parseArgs(argc, argv, o)) return 2;

    // Журнал: либо указанный ключом, либо — в меню — рядом с программой.
    if (o.logPath.empty() && o.mode.empty()) o.logPath = exeDir() + "\\Проверка MB+.log";
    if (!o.logPath.empty()) {
        g_con.log = openUtf8(o.logPath, "ab");
        if (!g_con.log) out("ПРЕДУПРЕЖДЕНИЕ: не удалось открыть журнал «%s»\n", o.logPath.c_str());
        else { const char nl = '\n'; std::fwrite(&nl, 1, 1, g_con.log); }
    }

    int rc = 0;
    if (o.mode.empty()) {
        out("Меню. Всё, что здесь выводится, дописывается в журнал:\n  %s\n", o.logPath.c_str());
        rc = menu(o);
    } else {
        rc = runMode(o);
    }
    if (g_con.log) std::fclose(g_con.log);
    return rc;
}
