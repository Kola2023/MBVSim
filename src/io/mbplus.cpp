#include "mbplus.h"

#include <cstdio>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#endif

namespace mb {

// ------------------------------------------------------------------ Маршрут --
std::string mbPlusRouteText(const uint8_t route[5]) {
    char b[32];
    std::snprintf(b, sizeof(b), "%u.%u.%u.%u.%u",
                  unsigned(route[0]), unsigned(route[1]), unsigned(route[2]),
                  unsigned(route[3]), unsigned(route[4]));
    return b;
}

// Принимаем и «8.3», и «8.3.0.0.0»: недостающие переходы — нули. Нулём внутри
// маршрута путь обрывается, поэтому «0.3» бессмысленно и отвергается.
bool mbPlusRouteParse(const std::string& text, uint8_t out[5], std::string& err) {
    uint8_t tmp[5] = {0, 0, 0, 0, 0};
    size_t  n = 0;
    size_t  i = 0;
    const size_t len = text.size();

    while (i < len && n < 5) {
        while (i < len && (text[i] == ' ' || text[i] == '\t')) ++i;
        if (i >= len) break;
        if (!(text[i] >= '0' && text[i] <= '9')) {
            err = "В маршруте допустимы только числа, разделённые точками";
            return false;
        }
        unsigned v = 0;
        while (i < len && text[i] >= '0' && text[i] <= '9') {
            v = v * 10 + unsigned(text[i] - '0');
            if (v > 255) { err = "Номер узла в маршруте больше 255"; return false; }
            ++i;
        }
        if (v > 64) {
            err = "Адрес узла Modbus Plus — от 1 до 64";
            return false;
        }
        tmp[n++] = uint8_t(v);
        while (i < len && (text[i] == ' ' || text[i] == '\t')) ++i;
        if (i < len) {
            if (text[i] != '.') { err = "Переходы маршрута разделяются точкой"; return false; }
            ++i;
        }
    }
    if (i < len) { err = "В маршруте не больше пяти переходов"; return false; }
    if (!n) { err = "Маршрут пуст: нужен хотя бы адрес узла"; return false; }
    if (!tmp[0]) { err = "Первый переход маршрута — адрес узла, он не может быть нулём"; return false; }

    // Ноль обрывает маршрут: после него переходов быть не должно.
    bool ended = false;
    for (size_t k = 0; k < 5; ++k) {
        if (!tmp[k]) ended = true;
        else if (ended) { err = "После нулевого перехода маршрут продолжаться не может"; return false; }
    }

    std::memcpy(out, tmp, sizeof(tmp));
    return true;
}

bool mbPlusSlavePathValid(int n) {
    return n >= 1 && n <= kMbPlusSlavePaths;
}

std::string mbPlusPathName(const MbPlusConfig& cfg, Role role) {
    // «DM» — путь данных, мастер; «PS» — путь программы, слейв, и так далее.
    const char type0 = cfg.programPath ? 'P' : 'D';
    const char type1 = (role == ROLE_MASTER) ? 'M' : 'S';
    std::string s;
    s += type0;
    s += type1;
    s += '.';
    if (role == ROLE_MASTER) {
        // Мастер адресует чужой узел — в имени идёт маршрут.
        s += mbPlusRouteText(cfg.route);
    } else {
        // Слейв занимает свой путь — в имени идёт его номер, остальное нули.
        // Ровно так это делает пример Cyberlogic: «DS.1.0.0.0.0».
        uint8_t own[5] = {cfg.slavePath, 0, 0, 0, 0};
        if (!mbPlusSlavePathValid(int(cfg.slavePath))) own[0] = 1;
        s += mbPlusRouteText(own);
    }
    return s;
}

bool        mbPlusAvailable()          { return netlib::Api::instance().available(); }
const char* mbPlusUnavailableReason()  { return netlib::Api::instance().unavailableReason(); }

// ------------------------------------------------------------ MbPlusChannel --
namespace {

// Тайм-ауты NETLIB задаются шагами по 0.5 с — это видно и в руководстве, и в
// коде библиотеки (принятое значение умножается на 500). Ноль там означает не
// «ждать вечно», а «уже истёк», поэтому меньше одного шага не просим.
uint8_t toTicks(int timeoutMs) {
    if (timeoutMs <= 0) return 1;
    const int t = (timeoutMs + 499) / 500;
    return uint8_t(t > 255 ? 255 : t);
}

}  // namespace

bool MbPlusChannel::openPath(const MbPlusConfig& cfg, Role role, std::string& err) {
    close();

    const netlib::Api& api = netlib::Api::instance();
    if (!api.available()) {
        err = api.unavailableReason();
        return false;
    }

    const std::string name = mbPlusPathName(cfg, role);
    ncb_ = api.open(name.c_str(), cfg.adapter);
    if (!ncb_) {
        err = "Не удалось занять путь " + name +
              ": все восемь путей этого типа заняты, либо адаптер не отвечает";
        return false;
    }
    cfg_    = cfg;
    role_   = role;
    unitId_ = cfg.unitId;
    peer_   = name;
    err_.clear();

    // Слейв должен объявить себя в сети, иначе запросы к нему не придут.
    if (role == ROLE_SLAVE && api.setSlaveLogin) {
        const int rc = api.setSlaveLogin(ncb_, 1);
        if (rc != netlib::ERR_SUCCESS) {
            err = std::string("Не удалось войти в сеть как узел: ") + netlib::retcodeText(uint8_t(rc));
            close();
            return false;
        }
    }
    return true;
}

void MbPlusChannel::close() {
    if (!ncb_) return;
    const netlib::Api& api = netlib::Api::instance();
    if (api.available() && api.close) api.close(ncb_);
    ncb_ = nullptr;
}

// Выбросить всё, что уже пришло, но ещё не прочитано. Мастер зовёт это перед
// каждым запросом: опоздавший ответ на прошлый вопрос иначе достанется
// следующему, и дальше все ответы поедут на один запрос. Транзакционного номера,
// по которому можно было бы отличить свой ответ от чужого, в Modbus Plus нет —
// значит, чистить очередь обязательно.
//
// Берём неблокирующий ncb_receive: у ncb_receive_wait наименьший тайм-аут — пол
// секунды, и очистка очереди стоила бы дороже самого обмена.
void MbPlusChannel::purge() {
    if (!ncb_) return;
    const netlib::Api& api = netlib::Api::instance();
    if (!api.available() || !api.receive) return;

    // Предел на всякий случай: если драйвер почему-то всегда возвращает успех,
    // цикл не должен стать бесконечным.
    for (int i = 0; i < 64; ++i) {
        const int rc = api.receive(ncb_, reinterpret_cast<char*>(rx_));
        if (rc != netlib::ERR_SUCCESS) break;
    }
}

// Закрыть путь и занять его заново. Драйвер при закрытии снимает незавершённый
// обмен, поэтому опоздавший ответ на прошлый запрос до нас уже не дойдёт.
bool MbPlusChannel::reset(std::string& err) {
    const MbPlusConfig cfg = cfg_;
    const Role role = role_;
    close();
    return openPath(cfg, role, err);
}

// Читает одно сообщение целиком — не поток байт. Возвращает длину PDU.
int MbPlusChannel::read(uint8_t* buf, int cap, int timeoutMs) {
    if (!ncb_ || cap <= 0) return CH_ERROR;
    const netlib::Api& api = netlib::Api::instance();
    if (!api.available()) return CH_ERROR;

    const int rc = api.receiveWait(ncb_, reinterpret_cast<char*>(rx_), toTicks(timeoutMs));
    if (rc == netlib::ERR_TIMEOUT) return CH_TIMEOUT;
    if (rc != netlib::ERR_SUCCESS) {
        rc_  = uint8_t(rc);
        err_ = netlib::retcodeText(uint8_t(rc));
        return CH_ERROR;
    }
    rc_ = 0;

    int n = int(ncb_->length);
    if (n < 0) n = 0;
    if (n > int(sizeof(rx_)) - 1) n = int(sizeof(rx_)) - 1;
    if (n > cap) n = cap;
    // Данные лежат со второго байта: первый драйвер не передаёт.
    std::memcpy(buf, rx_ + 1, size_t(n));
    return n;
}

// Принимает готовый PDU. Адресный байт дописывается перед ним: драйвер его
// отбрасывает, но без него сместится всё сообщение.
int MbPlusChannel::write(const uint8_t* buf, int len) {
    if (!ncb_ || len <= 0 || len > int(sizeof(tx_)) - 1) return -1;
    const netlib::Api& api = netlib::Api::instance();
    if (!api.available()) return -1;

    tx_[0] = unitId_;
    std::memcpy(tx_ + 1, buf, size_t(len));

    const int rc = api.send(ncb_, len + 1, reinterpret_cast<const char*>(tx_), toTicks(2000));
    if (rc != netlib::ERR_SUCCESS) {
        rc_  = uint8_t(rc);
        err_ = netlib::retcodeText(uint8_t(rc));
        return -1;
    }
    rc_ = 0;
    return len;
}

bool mbPlusRetcodeIsNode(uint8_t rc) {
    switch (rc) {
        case netlib::ERR_TIMEOUT:
        case netlib::ERR_NO_ANSWER:
        case netlib::ERR_NO_LISTEN:
        case netlib::ERR_SESSION_CLOSED:
        case netlib::ERR_ABNORMAL_END:
            return true;
        default:
            return false;
    }
}

// --------------------------------------------------- Журнал драйвера ---------
#ifdef _WIN32
static std::string wideToUtf8(const wchar_t* w) {
    if (!w) return std::string();
    const int u = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(u > 0 ? u - 1 : 0), '\0');
    if (u > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, &s[0], u, nullptr, nullptr);
    return s;
}
#endif

bool mbPlusDriverEvent(std::string& text) {
    text.clear();
#ifndef _WIN32
    return false;
#else
    HANDLE h = OpenEventLogW(nullptr, L"Application");
    if (!h) return false;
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
                // Смысл кодов — из таблицы сообщений самой DLL (facts, §2.4).
                const unsigned id = r->EventID & 0xFFFF;
                const char* meaning = nullptr;
                switch (id) {
                case 0: meaning = "DLL регистрации не загрузилась — ввод-вывод драйвера отключён"; break;
                case 1: meaning = "проверка лицензии продукта не пройдена — ввод-вывод драйвера "
                                  "отключён («Reinstall the product»)"; break;
                case 2: meaning = "пробная копия на N часов — драйвер остановится по таймеру"; break;
                case 3: meaning = "срок пробной копии истёк — ввод-вывод драйвера отключён"; break;
                case 8: meaning = "сервер лицензий Cyberlogic не ответил — ввод-вывод отключён"; break;
                default: break;
                }
                disabled = (id == 0 || id == 1 || id == 3 || id == 8);
                char when[40] = "";
                {
                    const time_t t = time_t(r->TimeGenerated);
                    struct tm tmv;
                    if (localtime_s(&tmv, &t) == 0)
                        std::strftime(when, sizeof(when), "%d.%m.%Y %H:%M:%S", &tmv);
                }
                text = std::string(when) + "  " + wideToUtf8(src) + "  событие " +
                       std::to_string(id);
                if (meaning) text += std::string(" — ") + meaning;
                found = true;
                break;
            }
            off += r->Length;
        }
    }
    CloseEventLog(h);
    return disabled;
#endif
}

}  // namespace mb
