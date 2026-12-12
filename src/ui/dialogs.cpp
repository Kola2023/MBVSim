// Диалоги настройки: канал, устройство, блок регистров, опрос, запись,
// симуляция, инжектор отказов, ввод значения.
#include "resource.h"
#include "../proto/iec/command.h"
#include "ui.h"

#include "../io/mbplus.h"
#include "../io/mbplus_scan.h"
#include "../io/socket.h"   // parseIpv4 — адреса BACnet/IP

#include <windowsx.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <thread>

namespace ui {

// ========================================= Всплывающие подсказки в диалогах ==
// Одна подсказка на поле: что означает значение и что будет, если ошибиться.
// Создаём одно окно подсказок на диалог и цепляем к нему нужные поля.
struct FieldHint { int id; const wchar_t* text; };

static void attachHints(HWND dlg, const FieldHint* hints, size_t count) {
    HWND tip = CreateWindowExW(WS_EX_TOPMOST, TOOLTIPS_CLASSW, nullptr,
                               WS_POPUP | TTS_NOPREFIX | TTS_ALWAYSTIP,
                               CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                               dlg, nullptr, App::get().hInst, nullptr);
    if (!tip) return;
    // Без этого длинный текст вытягивается в одну строку через весь экран.
    SendMessageW(tip, TTM_SETMAXTIPWIDTH, 0, 360);
    SendMessageW(tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);
    for (size_t i = 0; i < count; ++i) {
        HWND ctl = GetDlgItem(dlg, hints[i].id);
        if (!ctl) continue;
        TOOLINFOW ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
        ti.hwnd = dlg;
        ti.uId = UINT_PTR(ctl);
        ti.lpszText = const_cast<wchar_t*>(hints[i].text);
        SendMessageW(tip, TTM_ADDTOOLW, 0, LPARAM(&ti));
    }
}

template <size_t N>
static void attachHints(HWND dlg, const FieldHint (&hints)[N]) {
    attachHints(dlg, hints, N);
}

static const FieldHint kLinkHints[] = {
    {IDC_LINK_NAME, L"Как канал будет называться в дереве проекта. На обмен не влияет."},
    {IDC_LINK_KIND, L"COM-порт — обмен по последовательной линии (RS-232/RS-485).\n"
                    L"TCP-сервер — программа слушает порт и ждёт подключения.\n"
                    L"TCP-клиент — программа сама подключается к указанному адресу.\n"
                    L"Modbus Plus — обмен через плату Modbus Plus этого компьютера. "
                    L"Требует установленного драйвера сети; если его нет, пункт так и назван."},
    {IDC_LINK_ROLE, L"Slave — программа отвечает на запросы, эмулируя приборы.\n"
                    L"Master — программа сама опрашивает и пишет в чужие приборы."},
    {IDC_LINK_MODE, L"Чем обрамлён кадр. Список зависит от типа канала:\n"
                    L"COM-порт — RTU (двоичные кадры с CRC) или ASCII (текстовые, с LRC);\n"
                    L"сеть — TCP (MBAP, без контрольной суммы), а также RTU и ASCII поверх TCP;\n"
                    L"Modbus Plus — обрамления нет, кадр собирает драйвер;\n"
                    L"МЭК 104 — обрамление своё и задано стандартом."},
    {IDC_LINK_PORT, L"Имя COM-порта. Список собирается из системы; «Обновить» перечитывает его.\n"
                    L"Занятый другой программой порт помечен."},
    {IDC_LINK_BAUD, L"Скорость в бодах. Должна совпадать с настройкой прибора."},
    {IDC_LINK_DATABITS, L"Биты данных. Для RTU — 8, для ASCII допустимо 7."},
    {IDC_LINK_PARITY, L"Контроль чётности. Типично: Even с одним стоп-битом либо None с двумя."},
    {IDC_LINK_STOP, L"Стоп-биты. При отсутствии чётности стандарт требует два."},
    {IDC_LINK_FLOW, L"Аппаратное управление потоком. Для Modbus обычно не используется."},
    {IDC_LINK_RTSTOGGLE, L"Для RS-485 без автонаправления: поднимать RTS на время передачи.\n"
                         L"Если хвост кадра обрезается — включите."},
    {IDC_LINK_T35, L"Межкадровая пауза в микросекундах. 0 — рассчитать по скорости (3,5 символа)."},
    {IDC_LINK_HOST, L"TCP-сервер: на каком интерфейсе этого компьютера слушать.\n"
                    L"0.0.0.0 — на всех сразу; можно указать адрес конкретной сетевой карты.\n\n"
                    L"TCP-клиент: адрес чужого прибора, к которому подключаемся.\n"
                    L"Свой собственный адрес здесь означает попытку подключиться к самому себе — "
                    L"если никто не слушает этот порт, будет «соединение отклонено»."},
    {IDC_LINK_PORTNUM, L"Номер TCP-порта. Стандартный для Modbus TCP — 502."},
    {IDC_LINK_MAXCLI, L"Сколько одновременных подключений принимает сервер."},
    {IDC_LINK_NODELAY, L"Отключить алгоритм Нагла: кадр уходит сразу, без ожидания попутных данных."},
    {IDC_LINK_TIMEOUT, L"Сколько ждать ответа на запрос, мс. Истёк — считается тайм-аутом."},
    {IDC_LINK_DELAY, L"Пауза между запросами, мс. Помогает медленным приборам."},
    {IDC_LINK_RETRIES, L"Сколько раз повторить запрос при тайм-ауте, прежде чем засчитать ошибку."},
    {IDC_LINK_RECONNECT, L"Через сколько мс пробовать переподключиться после обрыва."},
    {IDC_LINK_MAXREGS, L"Сколько регистров устройство принимает за один запрос (у ABB Advant по "
                       L"Modbus Plus — 15). Чтение длиннее уходит частями; значение float, int32, "
                       L"double не разрезается. Запись длиннее не отправляется. 0 — 125, как в стандарте."},
    {IDC_LINK_AUTOSTART, L"Запускать этот канал сразу при открытии файла проекта."},
    {IDC_LINK_MBP_ADAPTER, L"«Устройство MBX N» — номер логического устройства драйвера Cyberlogic "
                           L"(LogicalDevice<N> в его настройках): именно его NETLIB передаёт в MbxOpen. "
                           L"Это не адрес узла в сети и не номер платы в диспетчере устройств. "
                           L"У USB-адаптера TSXCUSBMBP это 0.\n\n"
                           L"«Виртуальная сеть» — работа без платы вовсе: каналы Modbus Plus "
                           L"находят друг друга по тем же маршрутам, по каким находили бы через "
                           L"адаптер. Сеть одна, и у неё есть адрес — поле «Сеть». Настоящий "
                           L"драйвер при этом не нужен и не вызывается."},
    {IDC_LINK_MBP_NET, L"Где сходится виртуальная сеть: «узел:порт».\n"
                       L"Кто первым занял этот порт, тот сеть и держит; остальные подключаются "
                       L"к нему. Порядок запуска не важен.\n"
                       L"127.0.0.1:5010 — сеть в пределах этого компьютера: так видят друг друга "
                       L"MBVSim в соседних окнах и MBVGate. Менять не нужно.\n"
                       L"Между разными компьютерами — у всех пишется адрес того, который держит "
                       L"сеть, например 192.168.0.5:5010."},
    {IDC_LINK_MBP_NODE, L"Каким узлом мы притворяемся в виртуальной сети, 1–64.\n"
                        L"На настоящей плате этот адрес задаёт сама плата, поэтому поле работает "
                        L"только в виртуальной сети и только у роли Slave.\n"
                        L"Мастер найдёт нас маршрутом «<этот узел>.<номер пути>»."},
    {IDC_LINK_MBP_ROUTE, L"У роли Master это МАРШРУТ до чужого узла: до пяти переходов через "
                         L"Bridge Plus, через точку.\n"
                         L"«23» — узел 23 своей сети; «15.37» — через мост на узле 15 к узлу 37 "
                         L"соседней сети; «5.42.17.3.29» — через четыре моста.\n"
                         L"Номера узлов 1–64, нули в конце можно не писать.\n\n"
                         L"У роли Slave это НОМЕР СВОЕГО ПУТИ, 1–8: какой из восьми путей "
                         L"адаптера занять. Чужой мастер будет обращаться к нам маршрутом "
                         L"«<наш узел>.<этот номер>»."},
    {IDC_LINK_MBP_PATH, L"Путь данных — обычный обмен Modbus. Путь программы — тот, которым "
                        L"пользуются средства программирования.\n"
                        L"У каждого адаптера своя восьмёрка тех и других, и занимаются они "
                        L"отдельно."},
    {IDC_LINK_MBP_UNIT, L"Каким адресом подписывать сообщения. В сеть он не передаётся: "
                        L"в Modbus Plus адресует маршрут.\n"
                        L"Нужен затем, чтобы в мониторе было видно, о ком речь, и чтобы слейв "
                        L"знал, какое из эмулируемых устройств отвечает."},
};

static const FieldHint kDevHints[] = {
    {IDC_DEV_NAME, L"Название устройства в дереве проекта."},
    {IDC_DEV_UNIT, L"Адрес устройства в кадре (Unit ID, он же Slave ID), 1–247.\n"
                   L"На одном канале адреса не должны повторяться."},
    {IDC_DEV_LINK, L"На каком канале отвечать. «На всех каналах» — отвечать везде, где совпал Unit ID."},
    {IDC_DEV_ENABLED, L"Выключенное устройство не отвечает вовсе — удобно, чтобы проверить поведение мастера."},
    {IDC_DEV_STRICT, L"Отвечать исключением 02 на адреса, которые не объявлены блоками.\n"
                     L"Выключено — устройство принимает любой адрес."},
    {IDC_DEV_BROADCAST, L"Обрабатывать запросы на адрес 0 (широковещательные). Ответ на них не посылается."},
    {IDC_DEV_EXCSTATUS, L"Байт, который вернёт функция 07 «Read Exception Status»."},
    {IDC_DEV_SERVERID, L"Строка, которую вернёт функция 17 «Report Server ID»."},
    {IDC_DEV_RUNIND, L"Признак «устройство работает» в ответе функции 17."},
    {IDC_DEV_VENDOR, L"Объект 0 в ответе функции 43/14 «Read Device Identification»."},
    {IDC_DEV_PRODUCT, L"Объект 1 в ответе функции 43/14."},
    {IDC_DEV_REV, L"Объект 2 в ответе функции 43/14."},
};

static const FieldHint kBlockHints[] = {
    {IDC_BLK_TABLE, L"Таблица: 0x — катушки (чтение и запись бит), 1x — дискретные входы (только чтение),\n"
                    L"3x — входные регистры (только чтение), 4x — регистры хранения (чтение и запись)."},
    {IDC_BLK_START, L"Первый адрес блока. Принимается десятичная запись, 0x… и 0b…"},
    {IDC_BLK_COUNT, L"Сколько значений объявить начиная с первого адреса. Значение типа в два или четыре\n"
                    L"регистра занимает соответственно два или четыре адреса."},
    {IDC_BLK_FORMAT, L"Тип каждого значения блока. Потом его можно поменять любому регистру по отдельности\n"
                     L"(F4) или сразу выбранным — списком «Тип» над окном данных."},
    {IDC_BLK_ORDER, L"Порядок слов и байт для значений длиннее одного регистра."},
    {IDC_BLK_COMMENT, L"Пояснение к значению: что это за величина. Если значений несколько, к комментарию\n"
                      L"добавляется номер."},
    {IDC_BLK_FILL, L"Чем заполнить объявленный блок: нулями, одним значением или возрастающей последовательностью."},
    {IDC_BLK_VALUE, L"Значение для заполнения — смысл зависит от выбранного способа."},
};

static const FieldHint kPollHints[] = {
    {IDC_POLL_NAME, L"Название определения в дереве проекта."},
    {IDC_POLL_LINK, L"Канал, по которому пойдёт запрос. В списке только каналы с ролью master."},
    {IDC_POLL_UNIT, L"Адрес опрашиваемого прибора (Unit ID)."},
    {IDC_POLL_FC, L"Код функции чтения. От него зависит, из какой таблицы прибора читаются данные."},
    {IDC_POLL_ADDR, L"Начальный адрес. Принимается десятичная запись, 0x… и 0b…"},
    {IDC_POLL_QTY, L"Сколько значений читать за один запрос. Пределы задаёт стандарт: 2000 бит, 125 регистров."},
    {IDC_POLL_PERIOD, L"Как часто повторять запрос, мс. Минимум 10."},
    {IDC_POLL_FORMAT, L"Как показывать прочитанное в таблице. На сам запрос не влияет."},
    {IDC_POLL_ORDER, L"Порядок слов и байт для многорегистровых значений: ABCD, CDAB, BADC, DCBA."},
    {IDC_POLL_ENABLED, L"Выключенное определение остаётся в проекте, но не опрашивается."},
    {IDC_POLL_MODE, L"Циклически — повторять с заданным периодом. Однократно — выполнить один раз при подключении канала и по команде «Общий опрос»: так читают то, что не меняется, не занимая линию."},
    {IDC_POLL_TRACE, L"Писать каждое изменение значения в журнал событий. Для быстрых опросов на много регистров журнал забьётся за секунды — включайте там, где следите за конкретными адресами."},
};

static const FieldHint kWriteDefHints[] = {
    {IDC_WD_NAME, L"Название определения в дереве проекта."},
    {IDC_WD_LINK, L"Канал, по которому пойдёт запись. В списке только каналы с ролью master."},
    {IDC_WD_UNIT, L"Адрес прибора, в который пишем (Unit ID)."},
    {IDC_WD_FC, L"Код функции записи. 05/06 пишут одно значение, 15/16 — группу,\n"
                L"22 меняет биты по маске, 23 пишет и читает одним запросом."},
    {IDC_WD_ADDR, L"Начальный адрес записи."},
    {IDC_WD_QTY, L"Сколько значений отправлять. Столько строк и будет в таблице значений."},
    {IDC_WD_FORMAT, L"Как вводить и показывать значения в таблице. На кадр влияет только через пересчёт числа в регистры."},
    {IDC_WD_ORDER, L"Порядок слов и байт для многорегистровых значений."},
    {IDC_WD_AND, L"Маска AND для функции 22: единицы сохраняют текущие биты."},
    {IDC_WD_OR, L"Маска OR для функции 22: единицы устанавливают биты там, где маска AND нулевая."},
    {IDC_WD_RADDR, L"Функция 23: с какого адреса читать в том же запросе."},
    {IDC_WD_RQTY, L"Функция 23: сколько регистров читать. 0 — читать по адресу записи."},
    {IDC_WD_PERIODIC, L"Отправлять автоматически с указанным периодом.\n"
                      L"Выключено — запись уходит только по команде «Отправить» (F9)."},
    {IDC_WD_PERIOD, L"Период автоматической отправки, мс. Минимум 10."},
    {IDC_WD_ENABLED, L"Выключенное определение остаётся в проекте, но периодически не отправляется."},
};

static const FieldHint kSimHints[] = {
    {IDC_SIM_TABLE, L"В какой таблице менять значения."},
    {IDC_SIM_ADDR, L"Первый адрес, к которому применяется закон."},
    {IDC_SIM_COUNT, L"Сколько значений менять начиная с первого адреса."},
    {IDC_SIM_KIND, L"Закон изменения: возрастание, убывание, случайное, синус, пила, треугольник,\n"
                   L"меандр, переключение бита или копирование из другой таблицы."},
    {IDC_SIM_FORMAT, L"В каком формате трактовать значение при пересчёте: целое, float и так далее."},
    {IDC_SIM_ORDER, L"Порядок слов и байт при записи многорегистрового значения."},
    {IDC_SIM_MIN, L"Нижняя граница диапазона изменения."},
    {IDC_SIM_MAX, L"Верхняя граница. При выходе за неё возрастание начинается заново с минимума."},
    {IDC_SIM_STEP, L"Шаг за один такт — для возрастания и убывания."},
    {IDC_SIM_PERIOD, L"Такт: как часто пересчитывается значение. Для возрастания это время\n"
                     L"одного шага, для волн — насколько гладко рисуется кривая."},
    {IDC_SIM_CYCLE, L"Период волны: сколько длится полный цикл синуса, пилы, треугольника\n"
                    L"или меандра. Это не то же самое, что такт: за такт проходится только\n"
                    L"часть цикла. Когда поле было одно, волна стояла на месте."},
    {IDC_SIM_SRCTABLE, L"Откуда брать значение для закона «Копия». Род таблицы должен совпадать:\n"
                       L"биты копируются из битов, регистры — из регистров."},
    {IDC_SIM_SRCADDR, L"Первый адрес источника. Дальше адреса идут подряд, как и у приёмника."},
    {IDC_SIM_ENABLED, L"Выключенный закон сохраняется, но значения не меняет."},
};

static const FieldHint kFaultHints[] = {
    {IDC_FLT_ENABLED, L"Общий выключатель инжектора: снят — устройство отвечает нормально."},
    {IDC_FLT_DELAY, L"Задержка перед ответом, мс. Проверка тайм-аутов мастера."},
    {IDC_FLT_JITTER, L"Случайный разброс задержки, мс: фактическая задержка = задержка ± разброс."},
    {IDC_FLT_DROP, L"Доля запросов, на которые ответ не посылается вовсе, %."},
    {IDC_FLT_CORRUPT, L"Доля ответов с намеренно испорченной контрольной суммой, %."},
    {IDC_FLT_EXC, L"Код исключения, который возвращать вместо нормального ответа. 0 — не подменять."},
    {IDC_FLT_FCLIST, L"Если отмечены отдельные функции, подмена исключением касается только их."},
    {IDC_FLT_LISTEN, L"Режим Listen Only: устройство принимает кадры, но не отвечает ни на один."},
};

// ======================================================= Мелкие помощники ===
static void setText(HWND d, int id, const std::wstring& s) {
    SetDlgItemTextW(d, id, s.c_str());
}
static std::wstring getText(HWND d, int id) {
    wchar_t b[512] = {0};
    GetDlgItemTextW(d, id, b, 511);
    return b;
}
static void setNum(HWND d, int id, long long v) { setText(d, id, fmt(L"%lld", v)); }

// Разбор числа: поддерживаются десятичная запись, 0x… и 0b…
static long long parseNum(const std::wstring& s, long long def = 0) {
    std::wstring t = s;
    while (!t.empty() && iswspace(t.front())) t.erase(t.begin());
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    if (t.empty()) return def;
    wchar_t* e = nullptr;
    long long v;
    if (t.size() > 2 && t[0] == L'0' && (t[1] == L'x' || t[1] == L'X'))
        v = (long long)wcstoull(t.c_str() + 2, &e, 16);
    else if (t.size() > 2 && t[0] == L'0' && (t[1] == L'b' || t[1] == L'B'))
        v = (long long)wcstoull(t.c_str() + 2, &e, 2);
    else
        v = wcstoll(t.c_str(), &e, 10);
    if (e && *e) return def;
    return v;
}
static long long getNum(HWND d, int id, long long def = 0) { return parseNum(getText(d, id), def); }

static void setCheck(HWND d, int id, bool v) {
    CheckDlgButton(d, id, v ? BST_CHECKED : BST_UNCHECKED);
}
static bool getCheck(HWND d, int id) { return IsDlgButtonChecked(d, id) == BST_CHECKED; }

static void cbFill(HWND d, int id, const std::vector<std::wstring>& items, int sel) {
    HWND c = GetDlgItem(d, id);
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    for (const auto& s : items) SendMessageW(c, CB_ADDSTRING, 0, LPARAM(s.c_str()));
    SendMessageW(c, CB_SETCURSEL, WPARAM(sel), 0);
}
static int cbSel(HWND d, int id) {
    return int(SendMessageW(GetDlgItem(d, id), CB_GETCURSEL, 0, 0));
}
static void cbFillData(HWND d, int id, const std::vector<std::pair<std::wstring, int>>& items,
                       int selData) {
    HWND c = GetDlgItem(d, id);
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    int sel = 0;
    for (size_t i = 0; i < items.size(); ++i) {
        SendMessageW(c, CB_ADDSTRING, 0, LPARAM(items[i].first.c_str()));
        SendMessageW(c, CB_SETITEMDATA, WPARAM(i), LPARAM(items[i].second));
        if (items[i].second == selData) sel = int(i);
    }
    SendMessageW(c, CB_SETCURSEL, WPARAM(sel), 0);
}
static int cbSelData(HWND d, int id, int def = 0) {
    HWND c = GetDlgItem(d, id);
    const int i = int(SendMessageW(c, CB_GETCURSEL, 0, 0));
    if (i < 0) return def;
    return int(SendMessageW(c, CB_GETITEMDATA, WPARAM(i), 0));
}
// Выбрать пункт по связанному с ним значению. Уведомление CBN_SELCHANGE при
// этом не приходит — вызывающая сторона сама решает, что обновить.
static void cbSelectData(HWND d, int id, int data) {
    HWND c = GetDlgItem(d, id);
    const int n = int(SendMessageW(c, CB_GETCOUNT, 0, 0));
    for (int i = 0; i < n; ++i)
        if (int(SendMessageW(c, CB_GETITEMDATA, WPARAM(i), 0)) == data) {
            SendMessageW(c, CB_SETCURSEL, WPARAM(i), 0);
            return;
        }
}

static std::vector<std::wstring> formatList() {
    std::vector<std::wstring> v;
    for (int i = 0; i < FMT_COUNT; ++i) v.push_back(toW(formatName(Format(i))));
    return v;
}
static std::vector<std::wstring> orderList() {
    std::vector<std::wstring> v;
    for (int i = 0; i < BO_COUNT; ++i) v.push_back(toW(byteOrderName(ByteOrder(i))));
    return v;
}
static std::vector<std::wstring> tableList() {
    std::vector<std::wstring> v;
    for (int i = 0; i < TBL_COUNT; ++i) v.push_back(toW(tableName(Table(i))));
    return v;
}

// ===========================================================================
//                           Настройка канала связи
// ===========================================================================
struct LinkCtx {
    LinkConfig* cfg   = nullptr;
    bool        isNew = false;

    // У Modbus Plus поле имени пути одно, а значений за ним два: маршрут для
    // мастера и номер своего пути для слейва. Держим оба, чтобы переключение
    // роли туда и обратно не затирало то, что уже введено.
    std::wstring mbpRoute;
    std::wstring mbpSlave;
    Role         mbpShown = ROLE_SLAVE;   // чьё значение сейчас в поле

    uint64_t portsSeq = 0;                // какой список портов сейчас показан
};

// Переложить содержимое поля в ту половину, которой оно принадлежит, и
// показать значение для новой роли.
static void linkSwapMbpField(HWND d, LinkCtx* ctx, Role now) {
    if (!ctx) return;
    if (ctx->mbpShown == ROLE_MASTER) ctx->mbpRoute = getText(d, IDC_LINK_MBP_ROUTE);
    else                              ctx->mbpSlave = getText(d, IDC_LINK_MBP_ROUTE);
    ctx->mbpShown = now;
    setText(d, IDC_LINK_MBP_ROUTE, now == ROLE_MASTER ? ctx->mbpRoute : ctx->mbpSlave);
}

// Список обрамления зависит от того, какой это канал, и собирать его надо
// ОДИН раз в одном месте — при открытии диалога тоже.
//
// Раньше список заполнялся всеми тремя пунктами, а лишнее убиралось задним
// числом: только когда пользователь уже выбрал «TCP (MBAP)» на COM-порту, тот
// пункт пропадал. Со стороны это выглядело как исчезающий пункт меню — и было
// честной ошибкой: показывать то, чего выбрать нельзя, нельзя.
static void linkFillModes(HWND d, LinkKind k, ProtoKind proto, Mode want) {
    if (proto == PROTO_IEC104) {
        // У 104 обрамление своё и заданное стандартом — выбирать нечего.
        cbFillData(d, IDC_LINK_MODE, {{L"Задано стандартом 104", MODE_TCP}}, MODE_TCP);
        return;
    }
    if (proto == PROTO_IEC101) {
        cbFillData(d, IDC_LINK_MODE, {{L"Кадры FT1.2 (101)", MODE_RTU}}, MODE_RTU);
        return;
    }
    if (proto == PROTO_MBUS) {
        cbFillData(d, IDC_LINK_MODE, {{L"Кадры M-Bus (EN 13757-2)", MODE_RTU}}, MODE_RTU);
        return;
    }
    if (proto == PROTO_BACNET) {
        cbFillData(d, IDC_LINK_MODE, {{L"BVLL/NPDU (приложение J)", MODE_TCP}}, MODE_TCP);
        return;
    }
    if (proto == PROTO_EIP) {
        cbFillData(d, IDC_LINK_MODE, {{L"Инкапсуляция EtherNet/IP", MODE_TCP}}, MODE_TCP);
        return;
    }
    switch (k) {
        case LINK_SERIAL:
            // MBAP по последовательной линии не бывает: заголовок с номером
            // транзакции придуман для TCP, а границу кадра на линии задаёт пауза.
            cbFillData(d, IDC_LINK_MODE, {{L"RTU", MODE_RTU}, {L"ASCII", MODE_ASCII}},
                       want == MODE_ASCII ? MODE_ASCII : MODE_RTU);
            break;
        case LINK_MBPLUS:
            // Обрамления нет вовсе: в сеть уходит голый PDU, кадр вокруг него
            // собирает драйвер. Говорим это прямо, а не оставляем «RTU».
            cbFillData(d, IDC_LINK_MODE, {{L"Кадры собирает драйвер", MODE_RTU}}, MODE_RTU);
            break;
        default:
            cbFillData(d, IDC_LINK_MODE,
                       {{L"TCP (MBAP)", MODE_TCP}, {L"RTU поверх TCP", MODE_RTU},
                        {L"ASCII поверх TCP", MODE_ASCII}}, want);
            break;
    }
}

// Список протоколов зависит от типа канала — и по той же причине собирается
// одним вызовом в одном месте.
//
// В Modbus Plus кадр собирает драйвер сети, и в неё уходит голый PDU Modbus:
// ни МЭК 104 (ему нужно соединение TCP), ни МЭК 101 (ему нужна кадровая
// структура FT1.2 на линии) поверх неё не живут. Значит, они не должны там и
// предлагаться: выбранный «МЭК 101» на плате SA85 — это настройка, которая
// заведомо не запустится, а диалог обязан не давать её набрать.
static void linkFillProtos(HWND d, LinkKind k, ProtoKind want) {
    if (k == LINK_MBPLUS) {
        cbFillData(d, IDC_LINK_PROTO, {{L"Modbus", PROTO_MODBUS}}, PROTO_MODBUS);
        return;
    }
    if (k == LINK_SERIAL) {
        // 104 — это APCI поверх TCP, по COM-порту его не бывает вовсе.
        cbFillData(d, IDC_LINK_PROTO,
                   {{L"Modbus", PROTO_MODBUS}, {L"МЭК 101", PROTO_IEC101},
                    {L"M-Bus", PROTO_MBUS}}, want);
        return;
    }
    if (k == LINK_UDP) {
        // Датаграммы: единственный протокол, который у нас на них говорит, —
        // BACnet/IP. Modbus UDP не делаем: его почти никто не использует.
        cbFillData(d, IDC_LINK_PROTO, {{L"BACnet/IP", PROTO_BACNET}}, PROTO_BACNET);
        return;
    }
    // Сеть: 101 и M-Bus тоже оставляем — через прозрачный преобразователь
    // те же кадры ходят и по TCP, так устроены шлюзы M-Bus ↔ Ethernet.
    cbFillData(d, IDC_LINK_PROTO,
               {{L"Modbus", PROTO_MODBUS}, {L"МЭК 104", PROTO_IEC104},
                {L"МЭК 101", PROTO_IEC101}, {L"M-Bus", PROTO_MBUS},
                {L"BACnet/IP", PROTO_BACNET}, {L"EtherNet/IP", PROTO_EIP}}, want);
}

static void linkEnableGroups(HWND d) {
    const LinkKind k = LinkKind(cbSelData(d, IDC_LINK_KIND, LINK_SERIAL));
    const bool serial = (k == LINK_SERIAL);
    const bool mbplus = (k == LINK_MBPLUS);
    const bool net    = (k == LINK_TCP_SERVER || k == LINK_TCP_CLIENT || k == LINK_UDP);
    const int serialIds[] = {IDC_LINK_PORT, IDC_LINK_BAUD, IDC_LINK_DATABITS, IDC_LINK_PARITY,
                             IDC_LINK_STOP, IDC_LINK_FLOW, IDC_LINK_RTSTOGGLE, IDC_LINK_T35,
                             IDC_LINK_GRP_SERIAL, IDC_LINK_REFRESH};
    const int netIds[] = {IDC_LINK_HOST, IDC_LINK_PORTNUM, IDC_LINK_MAXCLI, IDC_LINK_NODELAY,
                          IDC_LINK_GRP_NET};
    const int mbpIds[] = {IDC_LINK_MBP_ADAPTER, IDC_LINK_MBP_ROUTE, IDC_LINK_MBP_PATH,
                          IDC_LINK_MBP_UNIT, IDC_LINK_GRP_MBP, IDC_LINK_MBP_ROUTELBL};
    for (int id : serialIds) EnableWindow(GetDlgItem(d, id), serial);
    for (int id : netIds)    EnableWindow(GetDlgItem(d, id), net);
    for (int id : mbpIds)    EnableWindow(GetDlgItem(d, id), mbplus);
    EnableWindow(GetDlgItem(d, IDC_LINK_MAXCLI), k == LINK_TCP_SERVER);

    // Обрамление выбирает протокол только там, где кадр собирает программа. В
    // Modbus Plus кадр собирает драйвер, а у МЭК 104 обрамление своё и выбору
    // не подлежит — там и выбирать нечего.
    const ProtoKind proto = ProtoKind(cbSelData(d, IDC_LINK_PROTO, PROTO_MODBUS));
    const bool iec104 = (proto != PROTO_MODBUS);
    EnableWindow(GetDlgItem(d, IDC_LINK_MODE), !mbplus && !iec104);
    EnableWindow(GetDlgItem(d, IDC_LINK_MODELBL), !mbplus && !iec104);
    EnableWindow(GetDlgItem(d, IDC_LINK_IECBTN), iec104);

    const Role role = Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE));
    const bool master = (role == ROLE_MASTER);
    EnableWindow(GetDlgItem(d, IDC_LINK_TIMEOUT), master);
    EnableWindow(GetDlgItem(d, IDC_LINK_DELAY), master);
    EnableWindow(GetDlgItem(d, IDC_LINK_RETRIES), master);
    EnableWindow(GetDlgItem(d, IDC_LINK_MAXREGS), master && !iec104);
    EnableWindow(GetDlgItem(d, IDC_LINK_MAXREGSLBL), master && !iec104);
    EnableWindow(GetDlgItem(d, IDC_LINK_RECONNECT), k != LINK_TCP_SERVER);

    // Поле адреса значит разное у сервера и у клиента, и перепутать их легко:
    // сервер слушает на своём интерфейсе, клиент подключается к чужому адресу.
    // Поэтому подпись и заголовок группы меняются вместе с типом канала.
    if (k == LINK_UDP) {
        // У датаграмм нет ни «сервера», ни «клиента»: порт занимается на своём
        // интерфейсе, и по нему же и отвечают. Адрес прибора живёт не здесь, а
        // у самого устройства — в BACnet/IP прибор адресуется своим IP.
        setText(d, IDC_LINK_HOSTLBL, L"Свой интерфейс:");
        setText(d, IDC_LINK_GRP_NET, L"Сеть — свой UDP-порт");
    } else if (net) {
        const bool server = (k == LINK_TCP_SERVER);
        setText(d, IDC_LINK_HOSTLBL, server ? L"Слушать на:" : L"Адрес прибора:");
        setText(d, IDC_LINK_GRP_NET,
                server ? L"Сеть — ждём подключения к нам"
                       : L"Сеть — подключаемся сами");
    } else {
        setText(d, IDC_LINK_HOSTLBL, L"Адрес / интерфейс:");
        setText(d, IDC_LINK_GRP_NET, L"Сеть");
    }

    // В группе Modbus Plus показываем либо готовое имя пути — то самое, которое
    // будет запрошено у драйвера, — либо причину, по которой запросить его не у
    // кого. Проект при этом остаётся редактируемым: настроить канал можно и на
    // машине без адаптера, ошибку выдаст запуск.
    // Одно и то же поле у мастера и у слейва значит разное, и это не прихоть
    // интерфейса, а устройство самой сети: мастер адресует чужой узел маршрутом,
    // а слейв занимает один из восьми своих путей по номеру. Раз уж смысл
    // меняется, вместе с ролью меняется и подпись — иначе номер пути легко
    // принять за адрес узла.
    if (mbplus) {
        setText(d, IDC_LINK_MBP_ROUTELBL, master ? L"Маршрут:" : L"Путь №:");

        // Свой узел есть только у слейва виртуальной сети: на настоящей плате
        // адрес узла задаёт сама плата, а мастера по адресу никто не ищет.
        const int adap = int(cbSelData(d, IDC_LINK_MBP_ADAPTER, 0));
        const bool virt = adap < 0;
        // Адрес сети нужен обеим ролям: и мастер, и слейв должны сойтись в
        // одном месте. Свой узел — только слейву: мастера по адресу никто не
        // ищет, он сам всех находит маршрутом.
        const bool needNode = virt && !master;
        EnableWindow(GetDlgItem(d, IDC_LINK_MBP_NET), virt);
        EnableWindow(GetDlgItem(d, IDC_LINK_MBP_NETLBL), virt);
        EnableWindow(GetDlgItem(d, IDC_LINK_MBP_NODE), needNode);
        EnableWindow(GetDlgItem(d, IDC_LINK_MBP_NODELBL), needNode);

        MbPlusConfig m;
        m.adapter     = virt ? adap : 0;
        m.programPath = cbSelData(d, IDC_LINK_MBP_PATH, 0) != 0;
        const std::wstring field = getText(d, IDC_LINK_MBP_ROUTE);
        std::string err;
        bool okField = false;
        if (master) {
            okField = mbPlusRouteParse(toU8(field), m.route, err);
        } else {
            const long long n = parseNum(field, 0);
            okField = mbPlusSlavePathValid(int(n));
            if (okField) m.slavePath = uint8_t(n);
            else err = "Путь слейва — номер от 1 до 8";
        }

        if (!okField) {
            setText(d, IDC_LINK_MBP_NOTE, toW(err));
        } else if (!virt && !mbPlusAvailable()) {
            setText(d, IDC_LINK_MBP_NOTE, toW(mbPlusUnavailableReason()));
        } else {
            std::wstring s = L"Путь: " + toW(mbPlusPathName(m, role));
            if (virt) {
                s += L"  — виртуальная сеть " + getText(d, IDC_LINK_MBP_NET);
                if (!master)
                    s += fmt(L", нас найдут маршрутом %lld.%s", getNum(d, IDC_LINK_MBP_NODE, 1),
                             getText(d, IDC_LINK_MBP_ROUTE).c_str());
            }
            setText(d, IDC_LINK_MBP_NOTE, s);
        }
    } else {
        setText(d, IDC_LINK_MBP_ROUTELBL, L"Маршрут:");
        setText(d, IDC_LINK_MBP_NOTE, L"");
    }

}

// Список COM-портов собирается в фоне. Опрос системы — SetupDi плюс пробное
// открытие каждого порта — на машине с виртуальными портами Bluetooth длится
// секунды, и когда он шёл в потоке окна, диалог свойств канала «зависал» на
// это время. Теперь диалог показывает то, что уже известно, а свежий список
// подставляется, когда фоновый поток закончит.
static std::mutex             g_portsMtx;
static std::vector<PortInfo>  g_ports;
static uint64_t               g_portsSeq = 0;      // растёт с каждым обновлением
static std::atomic<bool>      g_portsBusy{false};

void portsRefreshAsync() {
    if (g_portsBusy.exchange(true)) return;         // уже собирается
    std::thread([] {
        std::vector<PortInfo> fresh = SerialPort::enumerate(true);
        {
            std::lock_guard g(g_portsMtx);
            g_ports = std::move(fresh);
            ++g_portsSeq;
        }
        g_portsBusy.store(false);
    }).detach();
}

static uint64_t linkFillPorts(HWND d, const std::wstring& current) {
    HWND c = GetDlgItem(d, IDC_LINK_PORT);
    std::vector<PortInfo> ports;
    uint64_t seq = 0;
    {
        std::lock_guard g(g_portsMtx);
        ports = g_ports;
        seq = g_portsSeq;
    }
    SendMessageW(c, CB_RESETCONTENT, 0, 0);
    for (const auto& p : ports) {
        std::wstring s = toW(p.friendly);
        if (p.busy) s += L"  — занят";
        SendMessageW(c, CB_ADDSTRING, 0, LPARAM(s.c_str()));
    }
    if (ports.empty())
        SendMessageW(c, CB_ADDSTRING, 0,
                     LPARAM(g_portsBusy.load() ? L"список портов собирается…"
                                               : L"COM-порты не найдены"));
    SetWindowTextW(c, current.c_str());
    return seq;
}

static constexpr UINT_PTR kLinkPortsTimer = 7;

// Из строки вида «USB Serial Port (COM7)» достаём «COM7».
static std::wstring extractPort(const std::wstring& s) {
    const size_t lp = s.rfind(L'(');
    if (lp != std::wstring::npos) {
        const size_t rp = s.find(L')', lp);
        if (rp != std::wstring::npos) return s.substr(lp + 1, rp - lp - 1);
    }
    std::wstring t = s;
    const size_t dash = t.find(L"  —");
    if (dash != std::wstring::npos) t.resize(dash);
    while (!t.empty() && iswspace(t.back())) t.pop_back();
    return t;
}

static INT_PTR CALLBACK linkProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<LinkCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<LinkCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        LinkConfig& c = *ctx->cfg;

        attachHints(d, kLinkHints);
        setText(d, IDC_LINK_NAME, toW(c.name));
        // Modbus Plus присутствует в списке всегда, и когда драйвера нет — тоже:
        // проект настраивают на одной машине, а запускают на другой. Отсутствие
        // драйвера сказано прямо в названии пункта, а не спрятано.
        cbFillData(d, IDC_LINK_KIND,
                   {{L"COM-порт (RTU/ASCII)", LINK_SERIAL},
                    {L"TCP-сервер (слушает порт)", LINK_TCP_SERVER},
                    {L"TCP-клиент (подключается)", LINK_TCP_CLIENT},
                    {L"UDP (датаграммы, BACnet/IP)", LINK_UDP},
                    {mbPlusAvailable() ? L"Modbus Plus (плата SA85/PCI/USB)"
                                       : L"Modbus Plus — драйвер не найден",
                     LINK_MBPLUS}},
                   c.kind);
        cbFillData(d, IDC_LINK_ROLE,
                   {{L"Slave — эмуляция приборов", ROLE_SLAVE},
                    {L"Master — опрос приборов", ROLE_MASTER}},
                   c.role);
        linkFillProtos(d, c.kind, c.protocol);
        linkFillModes(d, c.kind, ProtoKind(cbSelData(d, IDC_LINK_PROTO, PROTO_MODBUS)),
                      c.mode);

        portsRefreshAsync();
        ctx->portsSeq = linkFillPorts(d, toW(c.serial.port));
        SetTimer(d, kLinkPortsTimer, 300, nullptr);
        {
            std::vector<std::wstring> bauds;
            for (int i = 0; i < kStandardBaudCount; ++i) bauds.push_back(fmt(L"%u", kStandardBauds[i]));
            cbFill(d, IDC_LINK_BAUD, bauds, -1);
            setText(d, IDC_LINK_BAUD, fmt(L"%u", c.serial.baud));
        }
        cbFillData(d, IDC_LINK_DATABITS, {{L"5", 5}, {L"6", 6}, {L"7", 7}, {L"8", 8}}, c.serial.dataBits);
        cbFillData(d, IDC_LINK_PARITY,
                   {{L"None", PAR_NONE}, {L"Even", PAR_EVEN}, {L"Odd", PAR_ODD},
                    {L"Mark", PAR_MARK}, {L"Space", PAR_SPACE}}, c.serial.parity);
        cbFillData(d, IDC_LINK_STOP, {{L"1", STOP_1}, {L"1.5", STOP_1_5}, {L"2", STOP_2}},
                   c.serial.stopBits);
        cbFillData(d, IDC_LINK_FLOW,
                   {{L"Нет", FLOW_NONE}, {L"RTS/CTS", FLOW_RTSCTS},
                    {L"XON/XOFF", FLOW_XONXOFF}, {L"DTR/DSR", FLOW_DTRDSR}}, c.serial.flow);
        setCheck(d, IDC_LINK_RTSTOGGLE, c.serial.rtsToggle);
        setNum(d, IDC_LINK_T35, c.serial.t35Us);

        setText(d, IDC_LINK_HOST, toW(c.net.host));
        setNum(d, IDC_LINK_PORTNUM, c.net.port);
        setNum(d, IDC_LINK_MAXCLI, c.net.maxClients);
        setCheck(d, IDC_LINK_NODELAY, c.net.noDelay);

        cbFillData(d, IDC_LINK_MBP_ADAPTER,
                   {{L"Виртуальная сеть", kMbPlusVirtualAdapter},
                    {L"Устройство MBX 0", 0},
                    {L"Устройство MBX 1", 1}},
                   c.mbplus.adapter);
        setNum(d, IDC_LINK_MBP_NODE, c.mbplus.virtualNode);
        setText(d, IDC_LINK_MBP_NET,
                toW(c.mbplus.netHost + ":" + std::to_string(c.mbplus.netPort)));
        ctx->mbpRoute  = toW(mbPlusRouteText(c.mbplus.route));
        ctx->mbpSlave  = fmt(L"%u", unsigned(c.mbplus.slavePath));
        ctx->mbpShown  = c.role;
        setText(d, IDC_LINK_MBP_ROUTE, c.role == ROLE_MASTER ? ctx->mbpRoute : ctx->mbpSlave);
        cbFillData(d, IDC_LINK_MBP_PATH,
                   {{L"Данные", 0}, {L"Программа", 1}}, c.mbplus.programPath ? 1 : 0);
        setNum(d, IDC_LINK_MBP_UNIT, c.mbplus.unitId);

        setNum(d, IDC_LINK_TIMEOUT, c.responseTimeoutMs);
        setNum(d, IDC_LINK_DELAY, c.interFrameDelayMs);
        setNum(d, IDC_LINK_RETRIES, c.retries);
        setNum(d, IDC_LINK_MAXREGS, c.maxRegsPerRequest);
        setNum(d, IDC_LINK_RECONNECT, c.reconnectMs);
        setCheck(d, IDC_LINK_AUTOSTART, c.autoStart);

        linkEnableGroups(d);
        return TRUE;
    }

    case WM_TIMER:
        if (w == kLinkPortsTimer && ctx) {
            uint64_t seq = 0;
            {
                std::lock_guard g(g_portsMtx);
                seq = g_portsSeq;
            }
            if (seq != ctx->portsSeq) {
                // Список обновился в фоне — подставляем, не трогая набранное.
                ctx->portsSeq = linkFillPorts(d, getText(d, IDC_LINK_PORT));
            }
        }
        return TRUE;
    case WM_DESTROY:
        KillTimer(d, kLinkPortsTimer);
        break;
    case WM_COMMAND: {
        const int id = LOWORD(w);
        // Имя пути пересобирается по мере правки: видно сразу, что именно будет
        // запрошено у драйвера, и опечатка в маршруте заметна до запуска.
        if (HIWORD(w) == EN_CHANGE &&
            (id == IDC_LINK_MBP_ROUTE || id == IDC_LINK_MBP_NODE)) {
            linkEnableGroups(d);
            return TRUE;
        }
        if (HIWORD(w) == CBN_SELCHANGE &&
            (id == IDC_LINK_MBP_PATH || id == IDC_LINK_MBP_ADAPTER)) {
            linkEnableGroups(d);
            return TRUE;
        }
        // Смена протокола: у 104 своё обрамление и свои параметры, поэтому
        // заодно подставляем порт по умолчанию — 2404, как в стандарте.
        if (HIWORD(w) == CBN_SELCHANGE && id == IDC_LINK_PROTO) {
            const ProtoKind p = ProtoKind(cbSelData(d, IDC_LINK_PROTO, PROTO_MODBUS));
            const LinkKind k = LinkKind(cbSelData(d, IDC_LINK_KIND, LINK_SERIAL));
            if (p == PROTO_IEC104) {
                // 104 живёт только поверх TCP, и порт у него свой — 2404.
                if (k != LINK_TCP_SERVER && k != LINK_TCP_CLIENT) {
                    const Role r = Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE));
                    cbSelectData(d, IDC_LINK_KIND,
                                 r == ROLE_MASTER ? LINK_TCP_CLIENT : LINK_TCP_SERVER);
                }
                if (getNum(d, IDC_LINK_PORTNUM, 502) == 502) setNum(d, IDC_LINK_PORTNUM, 2404);
            } else if (p == PROTO_BACNET) {
                // BACnet/IP живёт на UDP, порт 47808 (BAC0h) — весь сегмент
                // сидит на одном порту, и прибор, и клиент.
                if (k != LINK_UDP) cbSelectData(d, IDC_LINK_KIND, LINK_UDP);
                const long long port = getNum(d, IDC_LINK_PORTNUM, 502);
                if (port == 502 || port == 2404) setNum(d, IDC_LINK_PORTNUM, bac::DEFAULT_PORT);
            } else if (p == PROTO_EIP) {
                // EtherNet/IP живёт на TCP, порт 44818: адаптер слушает его,
                // сканер к нему подключается.
                if (k != LINK_TCP_SERVER && k != LINK_TCP_CLIENT) {
                    const Role r = Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE));
                    cbSelectData(d, IDC_LINK_KIND,
                                 r == ROLE_MASTER ? LINK_TCP_CLIENT : LINK_TCP_SERVER);
                }
                const long long port = getNum(d, IDC_LINK_PORTNUM, 502);
                if (port == 502 || port == 2404 || port == bac::DEFAULT_PORT)
                    setNum(d, IDC_LINK_PORTNUM, eip::TCP_PORT);
            } else if (p == PROTO_MBUS) {
                // M-Bus — тоже последовательная линия, через преобразователь
                // уровня; по TCP — через прозрачный шлюз.
                if (k == LINK_MBPLUS) cbSelectData(d, IDC_LINK_KIND, LINK_SERIAL);
                if (getNum(d, IDC_LINK_PORTNUM, 502) == 2404) setNum(d, IDC_LINK_PORTNUM, 502);
            } else if (p == PROTO_IEC101) {
                // 101 — последовательная линия. Через прозрачный преобразователь
                // те же кадры ходят и по TCP, поэтому TCP не запрещаем, но по
                // умолчанию предлагаем COM-порт: так этот протокол и работает.
                if (k == LINK_MBPLUS) cbSelectData(d, IDC_LINK_KIND, LINK_SERIAL);
            } else {
                if (getNum(d, IDC_LINK_PORTNUM, 502) == 2404) setNum(d, IDC_LINK_PORTNUM, 502);
            }
            // MBAP как пожелание: для последовательного канала список сам
            // подставит RTU, для 104 — единственный свой пункт.
            linkFillModes(d, LinkKind(cbSelData(d, IDC_LINK_KIND, LINK_SERIAL)), p, MODE_TCP);
            linkEnableGroups(d);
            return TRUE;
        }
        if (id == IDC_LINK_IECBTN) {
            const ProtoKind pk = ProtoKind(cbSelData(d, IDC_LINK_PROTO, PROTO_MODBUS));
            if (ctx && pk == PROTO_BACNET) {
                dlgBacnetParams(d, *ctx->cfg, Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE)));
                return TRUE;
            }
            if (ctx && pk == PROTO_EIP) {
                dlgEipParams(d, *ctx->cfg, Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE)));
                return TRUE;
            }
            if (ctx && pk == PROTO_MBUS) {
                dlgMbusParams(d, ctx->cfg->mbus, Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE)));
                return TRUE;
            }
            if (ctx && dlgIec104(d, ctx->cfg->iec, Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE)),
                                 pk))
                linkEnableGroups(d);
            return TRUE;
        }
        if (HIWORD(w) == CBN_SELCHANGE && (id == IDC_LINK_KIND || id == IDC_LINK_ROLE ||
                                           id == IDC_LINK_MODE)) {
            if (id == IDC_LINK_ROLE) {
                // Слейв почти всегда ждёт подключения, мастер — подключается
                // сам. Обратное сочетание допустимо (так работают некоторые
                // шлюзы), поэтому тип только подставляется, а не запрещается.
                const Role r = Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE));
                const LinkKind k = LinkKind(cbSelData(d, IDC_LINK_KIND, LINK_SERIAL));
                if (r == ROLE_SLAVE && k == LINK_TCP_CLIENT) {
                    cbSelectData(d, IDC_LINK_KIND, LINK_TCP_SERVER);
                    if (getText(d, IDC_LINK_HOST) == L"127.0.0.1")
                        setText(d, IDC_LINK_HOST, L"0.0.0.0");
                } else if (r == ROLE_MASTER && k == LINK_TCP_SERVER) {
                    cbSelectData(d, IDC_LINK_KIND, LINK_TCP_CLIENT);
                    if (getText(d, IDC_LINK_HOST) == L"0.0.0.0")
                        setText(d, IDC_LINK_HOST, L"127.0.0.1");
                }
                // Смена роли меняет смысл поля Modbus Plus — подставляем то
                // значение, которое для новой роли и нужно.
                linkSwapMbpField(d, ctx, r);
            }
            if (id == IDC_LINK_KIND) {
                // Разумные значения по умолчанию под выбранный тип.
                const LinkKind k = LinkKind(cbSelData(d, IDC_LINK_KIND, LINK_SERIAL));
                const Mode had = Mode(cbSelData(d, IDC_LINK_MODE, MODE_RTU));
                // Сначала протоколы: на Modbus Plus остаётся только Modbus, на
                // COM-порту пропадает 104. Если выбранный протокол новому типу
                // не подходит, список сам вернёт Modbus — и обрамление ниже
                // собирается уже под тот протокол, который в итоге выбран, а не
                // под тот, что был.
                linkFillProtos(d, k, ProtoKind(cbSelData(d, IDC_LINK_PROTO, PROTO_MODBUS)));
                const ProtoKind pk = ProtoKind(cbSelData(d, IDC_LINK_PROTO, PROTO_MODBUS));
                if (pk == PROTO_MODBUS && getNum(d, IDC_LINK_PORTNUM, 502) == 2404)
                    setNum(d, IDC_LINK_PORTNUM, 502);
                // При переходе на сеть разумнее всего MBAP; при переходе на
                // линию — то, что было, если оно там возможно.
                linkFillModes(d, k, pk,
                              (k == LINK_TCP_SERVER || k == LINK_TCP_CLIENT) ? MODE_TCP : had);
                if (k == LINK_TCP_SERVER || k == LINK_TCP_CLIENT) {
                    if (getText(d, IDC_LINK_HOST).empty())
                        setText(d, IDC_LINK_HOST, k == LINK_TCP_SERVER ? L"0.0.0.0" : L"127.0.0.1");
                    if (getNum(d, IDC_LINK_PORTNUM) == 0) setNum(d, IDC_LINK_PORTNUM, 502);
                }
            }
            linkEnableGroups(d);
            return TRUE;
        }
        if (id == IDC_LINK_REFRESH) {
            portsRefreshAsync();
            ctx->portsSeq = linkFillPorts(d, getText(d, IDC_LINK_PORT));
            return TRUE;
        }
        if (id == IDOK) {
            LinkConfig& c = *ctx->cfg;
            c.name = toU8(getText(d, IDC_LINK_NAME));
            if (c.name.empty()) c.name = "Канал";
            c.kind = LinkKind(cbSelData(d, IDC_LINK_KIND, LINK_SERIAL));
            c.role = Role(cbSelData(d, IDC_LINK_ROLE, ROLE_SLAVE));
            c.mode = Mode(cbSelData(d, IDC_LINK_MODE, MODE_RTU));

            c.serial.port = toU8(extractPort(getText(d, IDC_LINK_PORT)));
            c.serial.baud = uint32_t(parseNum(getText(d, IDC_LINK_BAUD), 9600));
            if (c.serial.baud < 50) c.serial.baud = 9600;
            c.serial.dataBits = uint8_t(cbSelData(d, IDC_LINK_DATABITS, 8));
            c.serial.parity = Parity(cbSelData(d, IDC_LINK_PARITY, PAR_EVEN));
            c.serial.stopBits = StopBits(cbSelData(d, IDC_LINK_STOP, STOP_1));
            c.serial.flow = FlowCtl(cbSelData(d, IDC_LINK_FLOW, FLOW_NONE));
            c.serial.rtsToggle = getCheck(d, IDC_LINK_RTSTOGGLE);
            c.serial.t35Us = uint32_t(getNum(d, IDC_LINK_T35));

            c.net.host = toU8(getText(d, IDC_LINK_HOST));
            if (c.net.host.empty()) c.net.host = (c.kind == LINK_TCP_SERVER) ? "0.0.0.0" : "127.0.0.1";
            const long long port = getNum(d, IDC_LINK_PORTNUM, 502);
            if (port < 1 || port > 65535) {
                messageError(d, L"Номер TCP-порта должен быть от 1 до 65535.");
                return TRUE;
            }
            c.net.port = uint16_t(port);
            c.net.maxClients = int(getNum(d, IDC_LINK_MAXCLI, 32));
            if (c.net.maxClients < 1) c.net.maxClients = 1;
            c.net.noDelay = getCheck(d, IDC_LINK_NODELAY);

            c.mbplus.adapter     = int(cbSelData(d, IDC_LINK_MBP_ADAPTER, 0));
            c.mbplus.programPath = cbSelData(d, IDC_LINK_MBP_PATH, 0) != 0;
            {
                // Забираем то, что сейчас в поле, в нужную половину — и разбираем
                // обе: сохраняются они тоже обе, чтобы переключение роли позже не
                // потеряло введённое. Ругаемся только на ту, которая при этой
                // роли действительно работает.
                linkSwapMbpField(d, ctx, c.role);

                uint8_t route[5];
                std::string rerr;
                const bool routeOk = mbPlusRouteParse(toU8(ctx->mbpRoute), route, rerr);
                if (routeOk) std::memcpy(c.mbplus.route, route, sizeof(route));

                const long long sp = parseNum(ctx->mbpSlave, 0);
                const bool slaveOk = mbPlusSlavePathValid(int(sp));
                if (slaveOk) c.mbplus.slavePath = uint8_t(sp);

                if (c.kind == LINK_MBPLUS) {
                    if (c.role == ROLE_MASTER && !routeOk) {
                        messageError(d, toW(rerr).c_str());
                        return TRUE;
                    }
                    if (c.role == ROLE_SLAVE && !slaveOk) {
                        messageError(d, L"Путь слейва — номер от 1 до 8: "
                                        L"столько их у адаптера.");
                        return TRUE;
                    }
                }

                const long long unit = getNum(d, IDC_LINK_MBP_UNIT, 1);
                if (c.kind == LINK_MBPLUS && (unit < 1 || unit > 247)) {
                    messageError(d, L"Адрес устройства должен быть от 1 до 247.");
                    return TRUE;
                }
                c.mbplus.unitId = uint8_t(unit < 1 ? 1 : (unit > 247 ? 247 : unit));

                // Свой узел нужен только слейву виртуальной сети: на плате его
                // задаёт сама плата, а мастера никто не ищет по адресу.
                const long long node = getNum(d, IDC_LINK_MBP_NODE, 1);
                if (c.kind == LINK_MBPLUS && mbPlusIsVirtual(c.mbplus) &&
                    c.role == ROLE_SLAVE && (node < 1 || node > 64)) {
                    messageError(d, L"Свой узел в виртуальной сети — адрес от 1 до 64.");
                    return TRUE;
                }
                c.mbplus.virtualNode = uint8_t(node < 1 ? 1 : (node > 64 ? 64 : node));

                // Адрес сети — одной строкой «узел:порт»: так его и
                // переписывают из окна в окно, и лишнее поле не нужно.
                {
                    const std::string t = toU8(getText(d, IDC_LINK_MBP_NET));
                    const size_t colon = t.rfind(':');
                    std::string host = (colon == std::string::npos) ? t : t.substr(0, colon);
                    long long port = (colon == std::string::npos)
                                         ? 5010 : atoll(t.c_str() + colon + 1);
                    if (host.empty()) host = "127.0.0.1";
                    if (port < 1 || port > 65535) {
                        if (c.kind == LINK_MBPLUS && mbPlusIsVirtual(c.mbplus)) {
                            messageError(d, L"Адрес сети — «узел:порт», порт от 1 до 65535.");
                            return TRUE;
                        }
                        port = 5010;
                    }
                    c.mbplus.netHost = host;
                    c.mbplus.netPort = uint16_t(port);
                }
            }

            c.protocol = ProtoKind(cbSelData(d, IDC_LINK_PROTO, PROTO_MODBUS));
            if (c.protocol == PROTO_IEC104) {
                // 104 живёт только поверх TCP: ни COM-порта, ни Modbus Plus под
                // ним не бывает.
                if (c.kind != LINK_TCP_SERVER && c.kind != LINK_TCP_CLIENT) {
                    messageError(d, L"МЭК 104 работает только по TCP:\n"
                                    L"выберите TCP-сервер (станция) или TCP-клиент (пункт управления).");
                    return TRUE;
                }
            }
            if (c.protocol == PROTO_MBUS && c.kind == LINK_MBPLUS) {
                messageError(d, L"M-Bus по сети Modbus Plus не ходит:\n"
                                L"выберите COM-порт (через преобразователь M-Bus) или TCP (через шлюз).");
                return TRUE;
            }
            if (c.protocol == PROTO_IEC101 && c.kind == LINK_MBPLUS) {
                messageError(d, L"МЭК 101 по Modbus Plus не передаётся:\n"
                                L"выберите COM-порт или TCP через преобразователь.");
                return TRUE;
            }

            c.responseTimeoutMs = uint32_t(getNum(d, IDC_LINK_TIMEOUT, 1000));
            if (c.responseTimeoutMs < 10) c.responseTimeoutMs = 10;
            c.interFrameDelayMs = uint32_t(getNum(d, IDC_LINK_DELAY));
            c.retries = int(getNum(d, IDC_LINK_RETRIES));
            {
                const long long m = getNum(d, IDC_LINK_MAXREGS, 0);
                if (m < 0 || m > 125) {
                    messageError(d, L"Регистров в запросе: от 1 до 125, или 0 — без своего предела.");
                    return TRUE;
                }
                c.maxRegsPerRequest = uint16_t(m);
            }
            c.reconnectMs = uint32_t(getNum(d, IDC_LINK_RECONNECT, 3000));
            c.autoStart = getCheck(d, IDC_LINK_AUTOSTART);

            if (c.kind == LINK_SERIAL && c.serial.port.empty()) {
                messageError(d, L"Укажите COM-порт.");
                return TRUE;
            }
            if (c.kind == LINK_SERIAL && c.mode == MODE_TCP) c.mode = MODE_RTU;

            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgLink(HWND parent, LinkConfig& cfg, bool isNew) {
    LinkCtx ctx;
    ctx.cfg   = &cfg;
    ctx.isNew = isNew;
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_LINK), parent,
                           linkProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                          Эмулируемое устройство
// ===========================================================================
struct DevCtx {
    SlaveDevice* dev;
    Project* proj;
    bool isNew;
};

static INT_PTR CALLBACK devProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<DevCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<DevCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        SlaveDevice& v = *ctx->dev;
        attachHints(d, kDevHints);
        setText(d, IDC_DEV_NAME, toW(v.name));
        setNum(d, IDC_DEV_UNIT, v.unitId);

        std::vector<std::pair<std::wstring, int>> links;
        links.push_back({L"Все каналы slave", -1});
        // У МЭК и M-Bus устройства есть и у мастера: картина станции, опрашиваемый прибор.
        for (const auto& lc : ctx->proj->links)
            if (lc.role == ROLE_SLAVE || lc.protocol != PROTO_MODBUS)
                links.push_back({fmt(L"%s — %s", toW(lc.name).c_str(), toW(lc.describe()).c_str()), lc.id});
        cbFillData(d, IDC_DEV_LINK, links, v.linkId);

        setCheck(d, IDC_DEV_ENABLED, v.enabled);
        setCheck(d, IDC_DEV_STRICT, v.strictAddress);
        setCheck(d, IDC_DEV_BROADCAST, v.allowBroadcast);
        setText(d, IDC_DEV_EXCSTATUS, fmt(L"%02X", unsigned(v.exceptionStatus)));
        setText(d, IDC_DEV_SERVERID, toW(v.serverIdString));
        setCheck(d, IDC_DEV_RUNIND, v.runIndicator);
        setText(d, IDC_DEV_VENDOR, toW(v.deviceIdent.count(0) ? v.deviceIdent[0] : ""));
        setText(d, IDC_DEV_PRODUCT, toW(v.deviceIdent.count(1) ? v.deviceIdent[1] : ""));
        setText(d, IDC_DEV_REV, toW(v.deviceIdent.count(2) ? v.deviceIdent[2] : ""));
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            SlaveDevice& v = *ctx->dev;
            const long long unit = getNum(d, IDC_DEV_UNIT, 1);
            const int linkId = cbSelData(d, IDC_DEV_LINK, -1);
            // У M-Bus первичный адрес — 0…250: ноль там не широковещание, а
            // «прибор не настроен», и такие приборы на шине бывают.
            bool mbusLink = false;
            for (const auto& lc : ctx->proj->links)
                if (lc.id == linkId && lc.protocol == PROTO_MBUS) mbusLink = true;
            if (mbusLink ? (unit < 0 || unit > 250) : (unit < 1 || unit > 247)) {
                messageError(d, mbusLink
                                    ? L"Первичный адрес M-Bus — от 0 до 250."
                                    : L"Unit ID должен быть от 1 до 247.\n"
                                      L"Адрес 0 зарезервирован под широковещательные запросы.");
                return TRUE;
            }
            // Проверка уникальности адреса на канале.
            for (const auto& o : ctx->proj->devices) {
                if (o.get() == &v) continue;
                if (o->unitId != uint8_t(unit)) continue;
                if (o->linkId == linkId || o->linkId < 0 || linkId < 0) {
                    if (!askYesNo(d, fmt(L"Unit ID %lld уже занят устройством «%s» на этом канале.\n"
                                         L"Всё равно применить?", unit, toW(o->name).c_str())))
                        return TRUE;
                    break;
                }
            }
            v.name = toU8(getText(d, IDC_DEV_NAME));
            if (v.name.empty()) v.name = "Устройство";
            v.unitId = uint8_t(unit);
            v.linkId = linkId;
            v.enabled = getCheck(d, IDC_DEV_ENABLED);
            v.strictAddress = getCheck(d, IDC_DEV_STRICT);
            v.allowBroadcast = getCheck(d, IDC_DEV_BROADCAST);
            v.exceptionStatus = uint8_t(parseNum(L"0x" + getText(d, IDC_DEV_EXCSTATUS), 0) & 0xFF);
            v.serverIdString = toU8(getText(d, IDC_DEV_SERVERID));
            v.runIndicator = getCheck(d, IDC_DEV_RUNIND);
            v.deviceIdent[0] = toU8(getText(d, IDC_DEV_VENDOR));
            v.deviceIdent[1] = toU8(getText(d, IDC_DEV_PRODUCT));
            v.deviceIdent[2] = toU8(getText(d, IDC_DEV_REV));
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgDevice(HWND parent, SlaveDevice& dev, Project& proj, bool isNew) {
    DevCtx ctx{&dev, &proj, isNew};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_DEVICE), parent,
                           devProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                            Блок регистров
// ===========================================================================
struct BlockCtx {
    SlaveDevice* dev;
    Table table;
    uint32_t start, count;
    int fill;
    double value;
    Format order_format = FMT_UNSIGNED;
    ByteOrder order = BO_BIG;
    std::wstring comment;
};

// Сколько адресов займёт блок: при типе в два и четыре регистра это не то же
// самое, что количество значений, и сказать об этом надо до нажатия «ОК».
static void blockUpdateNote(HWND d, BlockCtx* ctx) {
    const Table t = Table(cbSel(d, IDC_BLK_TABLE));
    const bool bits = SlaveDevice::isBitTable(t);
    const Format f = Format(cbSel(d, IDC_BLK_FORMAT));
    const int span = bits ? 1 : formatRegCount(f);
    EnableWindow(GetDlgItem(d, IDC_BLK_FORMAT), !bits);
    EnableWindow(GetDlgItem(d, IDC_BLK_ORDER), !bits && span > 1);
    const long long count = getNum(d, IDC_BLK_COUNT, 0);
    if (bits) {
        setText(d, IDC_BLK_NOTE, L"Лист битов: у катушек и дискретных входов тип один — бит.");
    } else if (span > 1) {
        setText(d, IDC_BLK_NOTE,
                fmt(L"Количество — это количество значений: %lld × %d регистра = %lld адресов.",
                    count, span, count * span));
    } else {
        setText(d, IDC_BLK_NOTE,
                L"Количество — это количество значений: тип в два или четыре регистра займёт больше адресов.");
    }
    (void)ctx;
}

static INT_PTR CALLBACK blockProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<BlockCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG:
        ctx = reinterpret_cast<BlockCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kBlockHints);
        cbFill(d, IDC_BLK_TABLE, tableList(), int(ctx->table));
        setNum(d, IDC_BLK_START, ctx->start);
        setNum(d, IDC_BLK_COUNT, ctx->count ? ctx->count : 10);
        cbFill(d, IDC_BLK_FORMAT, formatList(), int(ctx->order_format));
        cbFill(d, IDC_BLK_ORDER, orderList(), int(ctx->order));
        setText(d, IDC_BLK_COMMENT, ctx->comment);
        cbFill(d, IDC_BLK_FILL,
               {L"Оставить как есть", L"Нулями", L"Заданным значением",
                L"Инкремент от значения", L"Случайными"}, 0);
        setText(d, IDC_BLK_VALUE, L"0");
        blockUpdateNote(d, ctx);
        return TRUE;

    case WM_COMMAND:
        if (ctx && HIWORD(w) == CBN_SELCHANGE &&
            (LOWORD(w) == IDC_BLK_TABLE || LOWORD(w) == IDC_BLK_FORMAT)) {
            ctx->table = Table(cbSel(d, IDC_BLK_TABLE));
            ctx->order_format = Format(cbSel(d, IDC_BLK_FORMAT));
            blockUpdateNote(d, ctx);
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            const long long start = getNum(d, IDC_BLK_START, 0);
            const long long count = getNum(d, IDC_BLK_COUNT, 0);
            const Table t = Table(cbSel(d, IDC_BLK_TABLE));
            const Format f = Format(cbSel(d, IDC_BLK_FORMAT));
            const int span = SlaveDevice::isBitTable(t) ? 1 : formatRegCount(f);
            if (start < 0 || start > 65535) {
                messageError(d, L"Адрес должен быть от 0 до 65535.");
                return TRUE;
            }
            if (count < 1 || start + count * span > 65536) {
                messageError(d, L"Блок выходит за пределы адресного пространства (65536).");
                return TRUE;
            }
            ctx->table = t;
            ctx->start = uint32_t(start);
            ctx->count = uint32_t(count);
            ctx->order_format = f;
            ctx->order = ByteOrder(cbSel(d, IDC_BLK_ORDER));
            ctx->comment = getText(d, IDC_BLK_COMMENT);
            ctx->fill = cbSel(d, IDC_BLK_FILL);
            ctx->value = double(parseNum(getText(d, IDC_BLK_VALUE), 0));
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgBlock(HWND parent, SlaveDevice& dev, Table& table, uint32_t& start, uint32_t& count) {
    BlockCtx ctx{&dev, table, start, count, 0, 0,
                 App::get().gridFormat, App::get().gridOrder, L""};
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_BLOCK), parent,
                        blockProc, LPARAM(&ctx)) != IDOK)
        return false;
    table = ctx.table;
    start = ctx.start;
    count = ctx.count;

    std::lock_guard g(dev.mtx);
    const bool bits = SlaveDevice::isBitTable(table);
    const uint32_t span = uint32_t(bits ? 1 : formatRegCount(ctx.order_format));
    // Каждое значение объявляется своим: со своим типом, порядком байт и
    // пояснением. Номер к пояснению добавляем, только если значений несколько —
    // «Температура 1» при единственном значении выглядело бы нелепо.
    for (uint32_t i = 0; i < count; ++i) {
        CellMeta m;
        m.format = bits ? FMT_UNSIGNED : ctx.order_format;
        m.order  = ctx.order;
        if (!ctx.comment.empty())
            m.comment = toU8(count > 1 ? ctx.comment + L" " + std::to_wstring(i + 1) : ctx.comment);
        dev.defineValue(table, start + i * span, m);
    }
    if (ctx.fill > 0) {
        uint32_t seed = uint32_t(nowMicros()) | 1u;
        for (uint32_t i = 0; i < count * span; ++i) {
            const uint16_t a = uint16_t(start + i);
            if (bits) {
                bool v = false;
                switch (ctx.fill) {
                    case 1: v = false; break;
                    case 2: v = (ctx.value != 0); break;
                    case 3: v = ((i & 1) != 0); break;
                    default: { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
                               v = (seed & 1) != 0; }
                }
                dev.bits(table).set(a, v);
            } else {
                uint16_t v = 0;
                switch (ctx.fill) {
                    case 1: v = 0; break;
                    case 2: v = uint16_t(int64_t(ctx.value) & 0xFFFF); break;
                    case 3: v = uint16_t((int64_t(ctx.value) + int64_t(i)) & 0xFFFF); break;
                    default: { seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
                               v = uint16_t(seed & 0xFFFF); }
                }
                dev.regs(table).set(a, v);
            }
        }
    }
    return true;
}


// ===========================================================================
//                            Свойства регистра
// ===========================================================================
// Адрес, тип, порядок байт и пояснение одного значения. Адрес можно изменить:
// регистр переезжает вместе со значением, типом и комментарием — так карту
// прибора правят, а не набирают заново.
struct RegCtx {
    SlaveDevice* dev;
    Table    table;
    uint32_t addr;
    CellMeta meta;
    bool     bits;
    // Значение окна опроса: адрес принадлежит диапазону опроса и здесь не
    // правится, а значение должно поместиться до конца опроса (это проверяет
    // вызывающий — он знает диапазон).
    bool     remote = false;
    // Заголовок окна в этом режиме: «Значение опроса» или «Значение записи».
    const wchar_t* caption = L"Значение опроса";
};

static const FieldHint kRegHints[] = {
    {IDC_REG_ADDR, L"Адрес значения. Меняется прямо здесь: регистр переезжает вместе со значением,\n"
                   L"типом и комментарием. Занятый адрес программа не отдаст."},
    {IDC_REG_FORMAT, L"Тип значения. Long, Float — два регистра, Double и Long Long — четыре:\n"
                     L"соседние адреса займёт то же самое значение."},
    {IDC_REG_ORDER, L"Порядок слов и байт для значений длиннее одного регистра."},
    {IDC_REG_COMMENT, L"Пояснение: что это за величина. Видно в колонке «Комментарий» окна данных."},
};

static void regUpdateSpan(HWND d, RegCtx* ctx) {
    if (ctx->bits) {
        setText(d, IDC_REG_SPAN, L"Бит — один адрес.");
        return;
    }
    const Format f = Format(cbSel(d, IDC_REG_FORMAT));
    const int span = formatRegCount(f);
    EnableWindow(GetDlgItem(d, IDC_REG_ORDER), span > 1);
    setText(d, IDC_REG_SPAN, span > 1 ? fmt(L"Занимает адресов: %d", span)
                                      : L"Занимает один адрес.");
}

static INT_PTR CALLBACK regProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<RegCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<RegCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kRegHints);
        setText(d, IDC_REG_TABLE, toW(tableName(ctx->table)));
        setNum(d, IDC_REG_ADDR, ctx->addr);
        cbFill(d, IDC_REG_FORMAT, formatList(), int(ctx->meta.format));
        cbFill(d, IDC_REG_ORDER, orderList(), int(ctx->meta.order));
        setText(d, IDC_REG_COMMENT, toW(ctx->meta.comment));
        EnableWindow(GetDlgItem(d, IDC_REG_FORMAT), !ctx->bits);
        if (ctx->remote) {
            // Адрес показываем так же, как в таблице (с учётом «Адреса ПЛК»).
            setText(d, IDC_REG_ADDR, formatAddress(ctx->table, ctx->addr, App::get().plcAddresses));
            EnableWindow(GetDlgItem(d, IDC_REG_ADDR), FALSE);
            SetWindowTextW(d, ctx->caption);
        }
        regUpdateSpan(d, ctx);
        return TRUE;
    }
    case WM_COMMAND:
        if (ctx && HIWORD(w) == CBN_SELCHANGE && LOWORD(w) == IDC_REG_FORMAT) {
            regUpdateSpan(d, ctx);
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            const long long addr = ctx->remote ? (long long)ctx->addr : getNum(d, IDC_REG_ADDR, -1);
            const Format f = ctx->bits ? FMT_UNSIGNED : Format(cbSel(d, IDC_REG_FORMAT));
            const int span = ctx->bits ? 1 : formatRegCount(f);
            if (addr < 0 || addr + span > 65536) {
                messageError(d, L"Адрес должен быть от 0 до 65535, и значение должно поместиться "
                                L"до конца таблицы.");
                return TRUE;
            }
            ctx->addr = uint32_t(addr);
            ctx->meta.format  = f;
            ctx->meta.order   = ByteOrder(cbSel(d, IDC_REG_ORDER));
            ctx->meta.comment = toU8(getText(d, IDC_REG_COMMENT));
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgRegister(HWND parent, SlaveDevice& dev, Table table, uint32_t& addr) {
    RegCtx ctx{&dev, table, addr, CellMeta(), SlaveDevice::isBitTable(table)};
    {
        std::lock_guard g(dev.mtx);
        ctx.meta = dev.cellMeta(table, uint16_t(addr));
    }
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_REG), parent,
                        regProc, LPARAM(&ctx)) != IDOK)
        return false;

    std::lock_guard g(dev.mtx);
    // Сначала переезд, потом новые свойства: переехавшее значение должно
    // оказаться на новом адресе целиком, вместе с данными.
    if (ctx.addr != addr) {
        std::string why;
        if (!dev.moveValue(table, uint16_t(addr), uint16_t(ctx.addr), why)) {
            messageError(parent, L"Адрес не изменён: " + toW(why));
            return false;
        }
        addr = ctx.addr;
    }
    dev.defineValue(table, addr, ctx.meta);
    return true;
}

bool dlgPollRegister(HWND parent, Table table, uint32_t addr, Format& format, ByteOrder& order,
                     std::string& comment, const wchar_t* caption) {
    RegCtx ctx{nullptr, table, addr, CellMeta(), false};
    ctx.remote = true;
    if (caption) ctx.caption = caption;
    ctx.meta.format  = format;
    ctx.meta.order   = order;
    ctx.meta.comment = comment;
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_REG), parent,
                        regProc, LPARAM(&ctx)) != IDOK)
        return false;
    format  = ctx.meta.format;
    order   = ctx.meta.order;
    comment = ctx.meta.comment;
    return true;
}


// ===========================================================================
//                              Биты слова
// ===========================================================================
// Регистр Modbus — это не только число. В щите половина регистров — слова
// признаков: бит 0 «насос работает», бит 3 «авария», бит 7 «ручной режим». В
// таблице это видно как 137, и наладчик считает биты в уме. Это окно
// раскладывает слово на шестнадцать флажков и пишет его обратно — можно и
// щёлкать биты, и набрать число в любой из трёх записей.
//
// Многорегистровое значение (float, long) разбирается по словам: в списке
// сверху видно, какое слово сейчас правится, и все изменённые слова уходят в
// устройство разом.
struct WordBitsCtx {
    SlaveDevice* dev = nullptr;
    Table        table = TBL_HOLDING;
    uint32_t     start = 0;
    int          span = 1;
    uint16_t     value[4] = {0, 0, 0, 0};   // то, что правим
    uint16_t     saved[4] = {0, 0, 0, 0};   // то, что было при открытии
    int          cur = 0;                   // какое слово показано
    bool         busy = false;              // идёт обновление полей окна
    bool         wrote = false;
    std::wstring comment;
    // Значение чужого прибора (окно опроса мастера): устройства нет, слова
    // отправляет apply. Пустой apply — только просмотр.
    bool         remote = false;
    std::function<bool(const uint16_t* words, int span)> apply;
    // Подпись кнопки применения: в прибор — «Записать», в определение записи —
    // «Применить» (в прибор оно уйдёт отдельной отправкой).
    const wchar_t* applyLabel = L"Записать";
};

static const FieldHint kWordBitsHints[] = {
    {IDC_WB_WORD, L"Какое слово значения правим. У одного регистра выбора нет, у float и long\n"
                  L"слов два или четыре — и у каждого свои шестнадцать битов."},
    {IDC_WB_DEC, L"То же слово десятичным числом без знака (0…65535). Введите — флажки встанут сами."},
    {IDC_WB_HEX, L"То же слово шестнадцатеричным: 0x1F4 или просто 1F4."},
    {IDC_WB_BIN, L"То же слово двоичным, старший бит слева. Пробелы между тетрадами можно не ставить."},
    {IDC_WB_APPLY, L"Записать в устройство, не закрывая окно: удобно, когда мастер опрашивает\n"
                   L"его прямо сейчас и видно, что он прочитал."},
};

static void wbShow(HWND d, WordBitsCtx* ctx) {
    ctx->busy = true;
    const uint16_t v = ctx->value[ctx->cur];
    for (int i = 0; i < 16; ++i)
        CheckDlgButton(d, IDC_WB_FIRST + i, wordBit(v, i) ? BST_CHECKED : BST_UNCHECKED);
    setText(d, IDC_WB_DEC, fmt(L"%u", unsigned(v)));
    setText(d, IDC_WB_HEX, fmt(L"%04X", unsigned(v)));
    setText(d, IDC_WB_BIN, toW(wordBitsText(v)));
    const std::string on = wordBitsList(v);
    setText(d, IDC_WB_INFO, on.empty() ? L"нет включённых битов"
                                       : L"включены: " + toW(on));
    ctx->busy = false;
}

// Поля десятичного, шестнадцатеричного и двоичного — три записи одного и того
// же слова, и правка любой из них меняет остальные. Поле, в котором сейчас
// набирают, не трогаем: иначе курсор прыгал бы на каждую цифру.
static void wbFromText(HWND d, WordBitsCtx* ctx, int fromId) {
    if (ctx->busy) return;
    const std::wstring t = getText(d, fromId);
    long long v = -1;
    if (fromId == IDC_WB_DEC) {
        v = parseNum(t, -1);
    } else if (fromId == IDC_WB_HEX) {
        std::wstring h = t;
        if (h.size() > 1 && h[0] == L'0' && (h[1] == L'x' || h[1] == L'X')) h = h.substr(2);
        if (!h.empty() && h.find_first_not_of(L"0123456789abcdefABCDEF") == std::wstring::npos)
            v = std::wcstoll(h.c_str(), nullptr, 16);
    } else {
        std::wstring b;
        for (wchar_t c : t)
            if (c == L'0' || c == L'1') b.push_back(c);
        if (!b.empty() && b.size() <= 16) v = std::wcstoll(b.c_str(), nullptr, 2);
    }
    if (v < 0 || v > 65535) return;
    ctx->value[ctx->cur] = uint16_t(v);

    ctx->busy = true;
    const uint16_t x = ctx->value[ctx->cur];
    for (int i = 0; i < 16; ++i)
        CheckDlgButton(d, IDC_WB_FIRST + i, wordBit(x, i) ? BST_CHECKED : BST_UNCHECKED);
    if (fromId != IDC_WB_DEC) setText(d, IDC_WB_DEC, fmt(L"%u", unsigned(x)));
    if (fromId != IDC_WB_HEX) setText(d, IDC_WB_HEX, fmt(L"%04X", unsigned(x)));
    if (fromId != IDC_WB_BIN) setText(d, IDC_WB_BIN, toW(wordBitsText(x)));
    const std::string on = wordBitsList(x);
    setText(d, IDC_WB_INFO, on.empty() ? L"нет включённых битов" : L"включены: " + toW(on));
    ctx->busy = false;
}

// Записать изменённые слова в устройство. Пишется только то, что отличается
// от записанного в прошлый раз: раньше после первого «Применить» каждое
// следующее «ОК» переписывало все слова заново — и затирало то, что мастер
// успел записать в регистр, пока окно было открыто.
static bool wbApply(WordBitsCtx* ctx) {
    bool any = false;
    for (int i = 0; i < ctx->span; ++i)
        if (ctx->value[i] != ctx->saved[i]) any = true;
    if (!any) return false;

    if (ctx->remote) {
        // Чужой прибор: значение уходит целиком одной записью.
        if (!ctx->apply || !ctx->apply(ctx->value, ctx->span)) return false;
    } else {
        SlaveDevice& dev = *ctx->dev;
        std::lock_guard g(dev.mtx);
        for (int i = 0; i < ctx->span; ++i) {
            if (ctx->value[i] == ctx->saved[i]) continue;
            dev.regs(ctx->table).set(uint16_t(ctx->start + uint32_t(i)), ctx->value[i]);
        }
        dev.noteLocalWrite(ctx->table, ctx->start, uint32_t(ctx->span));
    }
    for (int i = 0; i < 4; ++i) ctx->saved[i] = ctx->value[i];
    return true;
}

static INT_PTR CALLBACK wordBitsProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<WordBitsCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<WordBitsCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kWordBitsHints);
        std::vector<std::wstring> words;
        for (int i = 0; i < ctx->span; ++i) {
            words.push_back(fmt(L"%s%s", formatAddress(ctx->table, ctx->start + uint32_t(i),
                                                       App::get().plcAddresses).c_str(),
                                ctx->span > 1 ? fmt(L"  (слово %d из %d)", i + 1, ctx->span).c_str()
                                              : L""));
        }
        cbFill(d, IDC_WB_WORD, words, 0);
        EnableWindow(GetDlgItem(d, IDC_WB_WORD), ctx->span > 1);
        std::wstring cap = L"Биты слова — " + toW(tableName(ctx->table)) + L", адрес " +
                           formatAddress(ctx->table, ctx->start, App::get().plcAddresses);
        if (!ctx->comment.empty()) cap += L" — " + ctx->comment;
        if (ctx->remote && !ctx->apply) {
            // Входные регистры: записать нельзя, окно показывает разложение.
            cap += L" (только просмотр)";
            EnableWindow(GetDlgItem(d, IDC_WB_APPLY), FALSE);
            SetDlgItemTextW(d, IDCANCEL, L"Закрыть");
            ShowWindow(GetDlgItem(d, IDOK), SW_HIDE);
        } else if (ctx->remote) {
            SetDlgItemTextW(d, IDC_WB_APPLY, ctx->applyLabel);
        }
        SetWindowTextW(d, cap.c_str());
        wbShow(d, ctx);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (!ctx) break;
        if (HIWORD(w) == BN_CLICKED && id >= IDC_WB_FIRST && id <= IDC_WB_LAST) {
            if (ctx->busy) return TRUE;
            const int bit = id - IDC_WB_FIRST;
            ctx->value[ctx->cur] =
                wordSetBit(ctx->value[ctx->cur], bit, IsDlgButtonChecked(d, id) == BST_CHECKED);
            wbShow(d, ctx);
            return TRUE;
        }
        if (HIWORD(w) == EN_CHANGE &&
            (id == IDC_WB_DEC || id == IDC_WB_HEX || id == IDC_WB_BIN)) {
            wbFromText(d, ctx, id);
            return TRUE;
        }
        if (HIWORD(w) == CBN_SELCHANGE && id == IDC_WB_WORD) {
            const int sel = cbSel(d, IDC_WB_WORD);
            if (sel >= 0 && sel < ctx->span) ctx->cur = sel;
            wbShow(d, ctx);
            return TRUE;
        }
        if (id == IDC_WB_ZERO)   { ctx->value[ctx->cur] = 0;      wbShow(d, ctx); return TRUE; }
        if (id == IDC_WB_ONES)   { ctx->value[ctx->cur] = 0xFFFF; wbShow(d, ctx); return TRUE; }
        if (id == IDC_WB_INVERT) {
            ctx->value[ctx->cur] = uint16_t(~ctx->value[ctx->cur]);
            wbShow(d, ctx);
            return TRUE;
        }
        if (id == IDC_WB_APPLY) {
            if (wbApply(ctx)) ctx->wrote = true;
            return TRUE;
        }
        if (id == IDOK) {
            if (wbApply(ctx)) ctx->wrote = true;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgWordBits(HWND parent, SlaveDevice& dev, Table table, uint32_t addr) {
    if (SlaveDevice::isBitTable(table)) {
        messageInfo(parent, L"Биты слова есть только у регистров: в таблицах 0x и 1x "
                            L"и так один бит на адрес.");
        return false;
    }
    WordBitsCtx ctx;
    ctx.dev = &dev;
    ctx.table = table;
    ctx.start = addr;
    {
        std::lock_guard g(dev.mtx);
        ctx.span = dev.cellSpan(table, uint16_t(addr));
        if (ctx.span < 1 || ctx.span > 4) ctx.span = 1;
        if (addr + uint32_t(ctx.span) > 65536) ctx.span = 1;
        for (int i = 0; i < ctx.span; ++i)
            ctx.saved[i] = ctx.value[i] = dev.regs(table).get(uint16_t(addr + uint32_t(i)));
        ctx.comment = toW(dev.cellMeta(table, uint16_t(addr)).comment);
    }
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_WORDBITS), parent,
                    wordBitsProc, LPARAM(&ctx));
    return ctx.wrote;
}

bool dlgWordBitsRemote(HWND parent, Table table, uint32_t addr, int span, uint16_t* words,
                       const std::wstring& comment,
                       const std::function<bool(const uint16_t* words, int span)>& apply,
                       const wchar_t* applyLabel) {
    WordBitsCtx ctx;
    if (applyLabel) ctx.applyLabel = applyLabel;
    ctx.table = table;
    ctx.start = addr;
    ctx.span = (span >= 1 && span <= 4) ? span : 1;
    for (int i = 0; i < ctx.span; ++i) ctx.saved[i] = ctx.value[i] = words[i];
    ctx.comment = comment;
    ctx.remote = true;
    ctx.apply = apply;
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_WORDBITS), parent,
                    wordBitsProc, LPARAM(&ctx));
    for (int i = 0; i < ctx.span; ++i) words[i] = ctx.value[i];
    return ctx.wrote;
}

// ===========================================================================
//                            Листы устройства
// ===========================================================================
// Какие таблицы у прибора есть. Лист можно завести пустым и наполнять его
// блоками, а можно убрать целиком — вместе со всеми его регистрами.
struct SheetCtx {
    SlaveDevice* dev;
    bool on[TBL_COUNT] = {false, false, false, false};
    uint32_t count[TBL_COUNT] = {0, 0, 0, 0};
};

static const int kSheetIds[TBL_COUNT] = {IDC_SH_COIL, IDC_SH_DISCRETE, IDC_SH_INPUT,
                                         IDC_SH_HOLDING};

static void sheetUpdateNote(HWND d, SheetCtx* ctx) {
    std::wstring s;
    for (int i = 0; i < TBL_COUNT; ++i) {
        const bool want = IsDlgButtonChecked(d, kSheetIds[i]) == BST_CHECKED;
        if (!want && ctx->on[i] && ctx->count[i]) {
            if (!s.empty()) s += L", ";
            s += fmt(L"%s (регистров: %u)", toW(tableName(Table(i))).c_str(), unsigned(ctx->count[i]));
        }
    }
    setText(d, IDC_SH_NOTE, s.empty()
                ? L"Снятый лист удаляется вместе со всеми своими регистрами и законами симуляции."
                : L"Будут удалены со всем содержимым: " + s);
}

static INT_PTR CALLBACK sheetsProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<SheetCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG:
        ctx = reinterpret_cast<SheetCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        for (int i = 0; i < TBL_COUNT; ++i)
            CheckDlgButton(d, kSheetIds[i], ctx->on[i] ? BST_CHECKED : BST_UNCHECKED);
        sheetUpdateNote(d, ctx);
        return TRUE;
    case WM_COMMAND:
        if (ctx && HIWORD(w) == BN_CLICKED) {
            for (int i = 0; i < TBL_COUNT; ++i)
                if (LOWORD(w) == kSheetIds[i]) { sheetUpdateNote(d, ctx); return TRUE; }
        }
        if (LOWORD(w) == IDOK) {
            for (int i = 0; i < TBL_COUNT; ++i)
                ctx->on[i] = IsDlgButtonChecked(d, kSheetIds[i]) == BST_CHECKED;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgSheets(HWND parent, SlaveDevice& dev) {
    SheetCtx ctx{&dev, {}, {}};
    {
        std::lock_guard g(dev.mtx);
        for (int i = 0; i < TBL_COUNT; ++i) {
            ctx.on[i] = dev.sheetExists(Table(i));
            ctx.count[i] = dev.definedCount(Table(i));
        }
    }
    bool before[TBL_COUNT];
    for (int i = 0; i < TBL_COUNT; ++i) before[i] = ctx.on[i];
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_SHEETS), parent,
                        sheetsProc, LPARAM(&ctx)) != IDOK)
        return false;

    // Лист с данными не исчезает молча: подтверждение спрашивается один раз на
    // все снятые листы, и в нём видно, что именно потеряется.
    std::wstring lost;
    for (int i = 0; i < TBL_COUNT; ++i) {
        if (before[i] && !ctx.on[i] && ctx.count[i]) {
            if (!lost.empty()) lost += L", ";
            lost += fmt(L"%s — %u", toW(tableName(Table(i))).c_str(), unsigned(ctx.count[i]));
        }
    }
    if (!lost.empty() &&
        !askYesNo(parent, L"Удалить листы вместе с регистрами и значениями?\n\n" + lost))
        return false;

    bool changed = false;
    {
        std::lock_guard g(dev.mtx);
        for (int i = 0; i < TBL_COUNT; ++i) {
            if (ctx.on[i] == before[i]) continue;
            if (ctx.on[i]) dev.sheetCreate(Table(i));
            else           dev.sheetRemove(Table(i));
            changed = true;
        }
    }
    return changed;
}

// ===========================================================================
//                          Определение опроса
// ===========================================================================
struct PollCtx {
    PollDef* p;
    Project* proj;
    bool isNew;
};

static std::vector<std::pair<std::wstring, int>> pollFcList() {
    const uint8_t fcs[] = {FC_READ_COILS, FC_READ_DISCRETE_INPUTS, FC_READ_HOLDING, FC_READ_INPUT,
                           FC_READ_EXCEPTION_STATUS, FC_DIAGNOSTICS, FC_GET_COMM_EVENT_CNT,
                           FC_GET_COMM_EVENT_LOG, FC_REPORT_SERVER_ID, FC_READ_FILE_RECORD,
                           FC_READ_FIFO_QUEUE, FC_ENCAPSULATED};
    // Функции 23 здесь нет: она обязана что-то записать, а у опроса писать
    // нечего. Раньше опрос с ней в каждом цикле писал ноль в первый регистр
    // диапазона. Чтение вместе с записью задаётся определением записи.
    std::vector<std::pair<std::wstring, int>> v;
    for (uint8_t f : fcs) v.push_back({toW(fcName(f)), f});
    return v;
}

static void pollUpdateLabels(HWND d) {
    const uint8_t fc = uint8_t(cbSelData(d, IDC_POLL_FC, FC_READ_HOLDING));
    const wchar_t* s1 = L"Параметр 1:";
    const wchar_t* s2 = L"Параметр 2:";
    bool en1 = false, en2 = false, enAddr = true, enQty = true;
    switch (fc) {
        case FC_DIAGNOSTICS:      s1 = L"Подфункция:"; s2 = L"Данные:"; en1 = en2 = true;
                                  enAddr = enQty = false; break;
        case FC_READ_FILE_RECORD: s1 = L"Номер файла:"; s2 = L"Номер записи:"; en1 = en2 = true;
                                  enAddr = false; break;
        case FC_ENCAPSULATED:     s1 = L"Код чтения (1–4):"; s2 = L"ID объекта:"; en1 = en2 = true;
                                  enAddr = enQty = false; break;
        case FC_READ_FIFO_QUEUE:  enQty = false; break;
        case FC_READ_EXCEPTION_STATUS:
        case FC_GET_COMM_EVENT_CNT:
        case FC_GET_COMM_EVENT_LOG:
        case FC_REPORT_SERVER_ID: enAddr = enQty = false; break;
        default: break;
    }
    setText(d, IDC_POLL_SUB1LBL, s1);
    setText(d, IDC_POLL_SUB2LBL, s2);
    EnableWindow(GetDlgItem(d, IDC_POLL_SUB1), en1);
    EnableWindow(GetDlgItem(d, IDC_POLL_SUB2), en2);
    EnableWindow(GetDlgItem(d, IDC_POLL_ADDR), enAddr);
    EnableWindow(GetDlgItem(d, IDC_POLL_QTY), enQty);
}

static INT_PTR CALLBACK pollProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<PollCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<PollCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        PollDef& p = *ctx->p;
        attachHints(d, kPollHints);
        setText(d, IDC_POLL_NAME, toW(p.name));
        setNum(d, IDC_POLL_UNIT, p.unitId);

        std::vector<std::pair<std::wstring, int>> links;
        for (const auto& lc : ctx->proj->links)
            if (lc.role == ROLE_MASTER)
                links.push_back({fmt(L"%s — %s", toW(lc.name).c_str(), toW(lc.describe()).c_str()), lc.id});
        if (links.empty()) links.push_back({L"(нет каналов master)", -1});
        cbFillData(d, IDC_POLL_LINK, links, p.linkId);

        cbFillData(d, IDC_POLL_FC, pollFcList(), p.fc);
        setNum(d, IDC_POLL_ADDR, p.address);
        setNum(d, IDC_POLL_QTY, p.quantity);
        setNum(d, IDC_POLL_PERIOD, p.periodMs);
        cbFill(d, IDC_POLL_FORMAT, formatList(), int(p.format));
        cbFill(d, IDC_POLL_ORDER, orderList(), int(p.order));
        setNum(d, IDC_POLL_SUB1, p.sub1);
        setNum(d, IDC_POLL_SUB2, p.sub2);
        setCheck(d, IDC_POLL_ENABLED, p.enabled);
        // Спонтанного режима в списке нет: в Modbus устройство само ничего не
        // передаёт, и предлагать заведомо неработающий выбор нечестно.
        cbFill(d, IDC_POLL_MODE,
               {L"Циклически, по периоду", L"Однократно (общий опрос)"},
               p.mode == XM_INTERROGATION ? 1 : 0);
        setCheck(d, IDC_POLL_TRACE, p.traceChanges);
        EnableWindow(GetDlgItem(d, IDC_POLL_PERIOD), p.mode != XM_INTERROGATION);
        pollUpdateLabels(d);
        return TRUE;
    }
    case WM_COMMAND:
        if (HIWORD(w) == CBN_SELCHANGE && LOWORD(w) == IDC_POLL_FC) {
            pollUpdateLabels(d);
            return TRUE;
        }
        // У однократного определения периода нет — поле гасим, чтобы не
        // создавать впечатления, будто оно на что-то влияет.
        if (HIWORD(w) == CBN_SELCHANGE && LOWORD(w) == IDC_POLL_MODE) {
            const bool cyclic = cbSel(d, IDC_POLL_MODE) != 1;
            EnableWindow(GetDlgItem(d, IDC_POLL_PERIOD), cyclic);
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            PollDef& p = *ctx->p;
            const int linkId = cbSelData(d, IDC_POLL_LINK, -1);
            if (linkId < 0) {
                messageError(d, L"Сначала создайте канал с ролью master.");
                return TRUE;
            }
            const long long unit = getNum(d, IDC_POLL_UNIT, 1);
            // 1–247 — приборы на последовательной линии, 0 — широковещательная
            // запись; 255 (и 0) — обращение к самому прибору в Modbus TCP.
            if (unit < 0 || unit > 255) {
                messageError(d, L"Unit ID должен быть от 0 до 255.\n"
                                L"На линии RS-485 приборы занимают адреса 1–247; в Modbus TCP "
                                L"к самому прибору обращаются с адресом 255 или 0.");
                return TRUE;
            }
            const uint8_t fc = uint8_t(cbSelData(d, IDC_POLL_FC, FC_READ_HOLDING));
            const long long addr = getNum(d, IDC_POLL_ADDR, 0);
            long long qty = getNum(d, IDC_POLL_QTY, 1);
            if (addr < 0 || addr > 65535) {
                messageError(d, L"Адрес должен быть от 0 до 65535.");
                return TRUE;
            }
            const bool bitFc = (fc == FC_READ_COILS || fc == FC_READ_DISCRETE_INPUTS);
            const long long maxQty = bitFc ? 2000 : 125;
            if (fc >= FC_READ_COILS && fc <= FC_READ_INPUT) {
                if (qty < 1 || qty > maxQty) {
                    messageError(d, fmt(L"Для этой функции количество должно быть от 1 до %lld.", maxQty));
                    return TRUE;
                }
                if (addr + qty > 65536) {
                    messageError(d, L"Диапазон выходит за адресное пространство.");
                    return TRUE;
                }
            }
            if (qty < 1) qty = 1;

            p.name = toU8(getText(d, IDC_POLL_NAME));
            if (p.name.empty()) p.name = "Опрос";
            p.linkId = linkId;
            p.unitId = uint8_t(unit);
            p.fc = fc;
            p.address = uint16_t(addr);
            p.quantity = uint16_t(qty);
            p.periodMs = uint32_t(getNum(d, IDC_POLL_PERIOD, 1000));
            if (p.periodMs < 10) p.periodMs = 10;
            p.format = Format(cbSel(d, IDC_POLL_FORMAT));
            p.order = ByteOrder(cbSel(d, IDC_POLL_ORDER));
            p.sub1 = uint16_t(getNum(d, IDC_POLL_SUB1));
            p.sub2 = uint16_t(getNum(d, IDC_POLL_SUB2));
            p.enabled = getCheck(d, IDC_POLL_ENABLED);
            p.mode = (cbSel(d, IDC_POLL_MODE) == 1) ? XM_INTERROGATION : XM_POLL;
            p.traceChanges = getCheck(d, IDC_POLL_TRACE);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgPoll(HWND parent, PollDef& p, Project& proj, bool isNew) {
    PollCtx ctx{&p, &proj, isNew};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_POLL), parent,
                           pollProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                        Определение записи (master)
// ===========================================================================
// Устроено так же, как определение опроса: живёт в проекте, значения правятся
// в таблице, отправка — по команде или по периоду.
struct WriteDefCtx {
    WriteDef* w;
    Project*  proj;
    bool      isNew;
};

static std::vector<std::pair<std::wstring, int>> writeDefFcList() {
    const uint8_t fcs[] = {FC_WRITE_SINGLE_COIL, FC_WRITE_SINGLE_REG, FC_WRITE_MULTI_COILS,
                           FC_WRITE_MULTI_REGS, FC_MASK_WRITE_REG, FC_RW_MULTI_REGS};
    std::vector<std::pair<std::wstring, int>> v;
    for (uint8_t f : fcs) v.push_back({toW(fcName(f)), f});
    return v;
}

static void writeDefUpdateLabels(HWND d) {
    const uint8_t fc = uint8_t(cbSelData(d, IDC_WD_FC, FC_WRITE_MULTI_REGS));
    const bool mask   = (fc == FC_MASK_WRITE_REG);
    const bool single = (fc == FC_WRITE_SINGLE_REG || fc == FC_WRITE_SINGLE_COIL);
    const bool bits   = WriteDef::fcIsBit(fc);
    const bool rw     = (fc == FC_RW_MULTI_REGS);

    EnableWindow(GetDlgItem(d, IDC_WD_QTY), !mask && !single);
    EnableWindow(GetDlgItem(d, IDC_WD_AND), mask);
    EnableWindow(GetDlgItem(d, IDC_WD_OR), mask);
    EnableWindow(GetDlgItem(d, IDC_WD_RADDR), rw);
    EnableWindow(GetDlgItem(d, IDC_WD_RQTY), rw);
    EnableWindow(GetDlgItem(d, IDC_WD_FORMAT), !bits && !mask);
    EnableWindow(GetDlgItem(d, IDC_WD_ORDER), !bits && !mask);
    if (single) setNum(d, IDC_WD_QTY, 1);

    const wchar_t* hint =
        mask   ? L"Маскированная запись: результат = (текущее AND маска_AND) OR (маска_OR AND NOT маска_AND)."
      : single ? L"Одно значение. Правится прямо в таблице: F2 или двойной щелчок, Enter — записать."
      : bits   ? L"Значения битов правятся в таблице двойным щелчком; отправка — F9 или «Отправить сейчас»."
               : L"Значения правятся прямо в таблице: F2 или двойной щелчок, Enter — следующая строка. Отправка — F9.";
    setText(d, IDC_WD_HINT, hint);
}

static INT_PTR CALLBACK writeDefProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<WriteDefCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<WriteDefCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        WriteDef& wd = *ctx->w;
        attachHints(d, kWriteDefHints);
        setText(d, IDC_WD_NAME, toW(wd.name));
        setNum(d, IDC_WD_UNIT, wd.unitId);

        std::vector<std::pair<std::wstring, int>> links;
        for (const auto& lc : ctx->proj->links)
            if (lc.role == ROLE_MASTER)
                links.push_back({fmt(L"%s — %s", toW(lc.name).c_str(), toW(lc.describe()).c_str()), lc.id});
        if (links.empty()) links.push_back({L"(нет каналов master)", -1});
        cbFillData(d, IDC_WD_LINK, links, wd.linkId);

        cbFillData(d, IDC_WD_FC, writeDefFcList(), wd.fc);
        setNum(d, IDC_WD_ADDR, wd.address);
        setNum(d, IDC_WD_QTY, wd.quantity);
        cbFill(d, IDC_WD_FORMAT, formatList(), int(wd.format));
        cbFill(d, IDC_WD_ORDER, orderList(), int(wd.order));
        setText(d, IDC_WD_AND, fmt(L"0x%04X", wd.andMask));
        setText(d, IDC_WD_OR, fmt(L"0x%04X", wd.orMask));
        setNum(d, IDC_WD_RADDR, wd.readAddress);
        setNum(d, IDC_WD_RQTY, wd.readQuantity);
        setCheck(d, IDC_WD_PERIODIC, wd.periodic);
        setNum(d, IDC_WD_PERIOD, wd.periodMs);
        setCheck(d, IDC_WD_ENABLED, wd.enabled);
        writeDefUpdateLabels(d);
        return TRUE;
    }
    case WM_COMMAND:
        if (HIWORD(w) == CBN_SELCHANGE && LOWORD(w) == IDC_WD_FC) {
            writeDefUpdateLabels(d);
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            WriteDef& wd = *ctx->w;
            const int linkId = cbSelData(d, IDC_WD_LINK, -1);
            if (linkId < 0) {
                messageError(d, L"Сначала создайте канал в режиме master.");
                return TRUE;
            }
            const int unit = getNum(d, IDC_WD_UNIT, 1);
            if (unit < 0 || unit > 255) {
                messageError(d, L"Unit ID должен быть от 0 до 255.\n"
                                L"На линии RS-485 приборы занимают адреса 1–247, 0 — "
                                L"широковещательная запись; в Modbus TCP к самому прибору "
                                L"обращаются с адресом 255 или 0.");
                return TRUE;
            }
            const uint8_t fc = uint8_t(cbSelData(d, IDC_WD_FC, FC_WRITE_MULTI_REGS));
            const int addr = getNum(d, IDC_WD_ADDR, 0);
            if (addr < 0 || addr > 65535) {
                messageError(d, L"Адрес должен быть в диапазоне 0–65535.");
                return TRUE;
            }
            int qty = getNum(d, IDC_WD_QTY, 1);
            if (fc == FC_WRITE_SINGLE_REG || fc == FC_WRITE_SINGLE_COIL) qty = 1;
            if (fc == FC_MASK_WRITE_REG) qty = 1;
            // Пределы одного кадра — те же, что проверяет слейв.
            const int maxQty = (fc == FC_WRITE_MULTI_COILS) ? 0x07B0
                             : (fc == FC_WRITE_MULTI_REGS)  ? 123
                             : (fc == FC_RW_MULTI_REGS)     ? 121 : 1;
            if (qty < 1 || qty > maxQty) {
                messageError(d, fmt(L"Для %s количество должно быть от 1 до %d.", toW(fcName(fc)).c_str(), maxQty));
                return TRUE;
            }
            if (addr + qty > 65536) {
                messageError(d, L"Адрес и количество выходят за границу адресного пространства.");
                return TRUE;
            }
            const int rQty = getNum(d, IDC_WD_RQTY, 0);
            if (fc == FC_RW_MULTI_REGS && (rQty < 0 || rQty > 125)) {
                messageError(d, L"Для FC23 количество читаемых регистров — от 0 до 125.");
                return TRUE;
            }
            // Предел канала (у ABB Advant — 15 регистров): длинную запись не
            // сохраняем, по частям она не атомарна.
            {
                uint16_t lim = 0;
                for (const auto& lc : ctx->proj->links)
                    if (lc.id == linkId) { lim = lc.maxRegsPerRequest; break; }
                int regs = 0;
                if (fc == FC_WRITE_MULTI_REGS) regs = qty;
                if (fc == FC_RW_MULTI_REGS)    regs = std::max(qty, rQty);
                if (lim && regs > lim) {
                    messageError(d, fmt(L"Канал принимает не больше %u регистров в запросе "
                                        L"(«Регистров в запросе» в настройках канала).\n"
                                        L"Запись по частям не делается: она не атомарна. "
                                        L"Разбейте её на несколько записей.", unsigned(lim)));
                    return TRUE;
                }
            }

            const uint16_t oldAddr = wd.address;
            const bool     oldBits = wd.isBitFc();

            wd.name = toU8(getText(d, IDC_WD_NAME));
            if (wd.name.empty()) wd.name = "Запись";
            wd.linkId  = linkId;
            wd.unitId  = uint8_t(unit);
            wd.fc      = fc;
            wd.address = uint16_t(addr);
            wd.quantity = uint16_t(qty);
            wd.format  = Format(cbSel(d, IDC_WD_FORMAT));
            wd.order   = ByteOrder(cbSel(d, IDC_WD_ORDER));
            wd.andMask = uint16_t(getNum(d, IDC_WD_AND, 0xFFFF));
            wd.orMask  = uint16_t(getNum(d, IDC_WD_OR, 0));
            wd.readAddress  = uint16_t(getNum(d, IDC_WD_RADDR, 0));
            wd.readQuantity = uint16_t(rQty);
            wd.periodic = getCheck(d, IDC_WD_PERIODIC);
            wd.periodMs = uint32_t(getNum(d, IDC_WD_PERIOD, 1000));
            if (wd.periodMs < 10) wd.periodMs = 10;
            wd.enabled  = getCheck(d, IDC_WD_ENABLED);

            // Уже набранные значения сохраняем, если адрес и вид не менялись.
            if (oldBits != wd.isBitFc() || oldAddr != wd.address) { wd.regs.clear(); wd.bits.clear(); }
            wd.normalize();
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgWriteDef(HWND parent, WriteDef& wd, Project& proj, bool isNew) {
    WriteDefCtx ctx{&wd, &proj, isNew};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_WRITEDEF), parent,
                           writeDefProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                     Разовая запись в устройство (master)
// ===========================================================================
struct WriteCtx {
    App* app;
    const PollDef* p;
    uint16_t address;
    int count;
};

static std::vector<std::pair<std::wstring, int>> writeFcList() {
    const uint8_t fcs[] = {FC_WRITE_SINGLE_REG, FC_WRITE_MULTI_REGS, FC_WRITE_SINGLE_COIL,
                           FC_WRITE_MULTI_COILS, FC_MASK_WRITE_REG, FC_RW_MULTI_REGS,
                           FC_WRITE_FILE_RECORD, FC_DIAGNOSTICS};
    std::vector<std::pair<std::wstring, int>> v;
    for (uint8_t f : fcs) v.push_back({toW(fcName(f)), f});
    return v;
}

static void writeUpdateHint(HWND d) {
    const uint8_t fc = uint8_t(cbSelData(d, IDC_WR_FC, FC_WRITE_SINGLE_REG));
    const bool mask = (fc == FC_MASK_WRITE_REG);
    const bool bits = (fc == FC_WRITE_SINGLE_COIL || fc == FC_WRITE_MULTI_COILS);
    EnableWindow(GetDlgItem(d, IDC_WR_AND), mask);
    EnableWindow(GetDlgItem(d, IDC_WR_OR), mask);
    EnableWindow(GetDlgItem(d, IDC_WR_VALUES), !mask);
    EnableWindow(GetDlgItem(d, IDC_WR_FORMAT), !mask && !bits);
    EnableWindow(GetDlgItem(d, IDC_WR_ORDER), !mask && !bits);
    setText(d, IDC_WR_HINT, bits ? L"Для битов вводите 0/1, ON/OFF."
                                 : (mask ? L"Результат = (текущее AND маска_AND) OR (маска_OR AND NOT маска_AND)"
                                         : L"Несколько значений разделяйте запятой или пробелом."));
}

static INT_PTR CALLBACK writeProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<WriteCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<WriteCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        setNum(d, IDC_WR_UNIT, ctx->p->unitId);
        const uint8_t defFc = ctx->p->isBitFc() ? FC_WRITE_SINGLE_COIL : FC_WRITE_SINGLE_REG;
        cbFillData(d, IDC_WR_FC, writeFcList(), defFc);
        setNum(d, IDC_WR_ADDR, ctx->address);
        setNum(d, IDC_WR_QTY, 1);
        cbFill(d, IDC_WR_FORMAT, formatList(), int(App::get().gridFormat));
        cbFill(d, IDC_WR_ORDER, orderList(), int(App::get().gridOrder));
        setText(d, IDC_WR_AND, L"0xFFFF");
        setText(d, IDC_WR_OR, L"0x0000");
        writeUpdateHint(d);
        return TRUE;
    }
    case WM_COMMAND:
        if (HIWORD(w) == CBN_SELCHANGE && LOWORD(w) == IDC_WR_FC) {
            writeUpdateHint(d);
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            App& a = *ctx->app;
            auto req = std::make_shared<WriteRequest>();
            req->linkId = ctx->p->linkId;
            {
                // Без проверки 300 молча превращалось в 44 — запись уходила
                // другому прибору.
                const long long unit = getNum(d, IDC_WR_UNIT, -1);
                if (unit < 0 || unit > 255) {
                    messageError(d, L"Unit ID должен быть от 0 до 255.");
                    return TRUE;
                }
                req->unitId = uint8_t(unit);
            }
            req->fc = uint8_t(cbSelData(d, IDC_WR_FC, FC_WRITE_SINGLE_REG));
            req->address = uint16_t(getNum(d, IDC_WR_ADDR, 0));
            req->andMask = uint16_t(getNum(d, IDC_WR_AND, 0xFFFF));
            req->orMask = uint16_t(getNum(d, IDC_WR_OR, 0));

            const Format f = Format(cbSel(d, IDC_WR_FORMAT));
            const ByteOrder o = ByteOrder(cbSel(d, IDC_WR_ORDER));
            const bool bits = (req->fc == FC_WRITE_SINGLE_COIL || req->fc == FC_WRITE_MULTI_COILS);

            if (req->fc != FC_MASK_WRITE_REG && req->fc != FC_DIAGNOSTICS) {
                // Разбираем список значений.
                std::wstring text = getText(d, IDC_WR_VALUES);
                std::vector<std::wstring> parts;
                std::wstring cur;
                for (wchar_t c : text) {
                    if (c == L',' || c == L' ' || c == L'\t' || c == L'\r' || c == L'\n') {
                        if (!cur.empty()) { parts.push_back(cur); cur.clear(); }
                    } else cur += c;
                }
                if (!cur.empty()) parts.push_back(cur);
                if (parts.empty()) {
                    messageError(d, L"Введите хотя бы одно значение.");
                    return TRUE;
                }
                if (bits) {
                    for (auto& s : parts) {
                        bool on;
                        if (s == L"1" || s == L"ON" || s == L"on" || s == L"true") on = true;
                        else if (s == L"0" || s == L"OFF" || s == L"off" || s == L"false") on = false;
                        else {
                            messageError(d, fmt(L"Не удалось разобрать значение бита: «%s»", s.c_str()));
                            return TRUE;
                        }
                        req->bits.push_back(on ? 1 : 0);
                    }
                    req->quantity = uint16_t(req->bits.size());
                    if (req->fc == FC_WRITE_SINGLE_COIL) req->quantity = 1;
                } else {
                    const int rn = formatRegCount(f);
                    for (auto& s : parts) {
                        double v = 0;
                        if (!parseValue(s, f, v)) {
                            messageError(d, fmt(L"Не удалось разобрать значение: «%s»", s.c_str()));
                            return TRUE;
                        }
                        uint16_t r[4] = {0, 0, 0, 0};
                        valueToRegs(v, f, o, r);
                        for (int k = 0; k < rn; ++k) req->regs.push_back(r[k]);
                    }
                    req->quantity = uint16_t(req->regs.size());
                    if (req->fc == FC_WRITE_SINGLE_REG) {
                        req->quantity = 1;
                        req->regs.resize(1);
                    }
                }
            } else if (req->fc == FC_DIAGNOSTICS) {
                req->sub1 = uint16_t(getNum(d, IDC_WR_ADDR, 0));
                req->sub2 = uint16_t(getNum(d, IDC_WR_QTY, 0));
            }

            if (!a.engine || !a.engine->queueWrite(req->linkId, req)) {
                messageError(d, L"Канал не запущен — запись выполнить нельзя.");
                return TRUE;
            }
            // Ждём результат, не блокируя интерфейс полностью.
            const uint64_t deadline = nowMillis() + 5000;
            while (req->state.load() == 0 && nowMillis() < deadline) {
                MSG msg;
                while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                    TranslateMessage(&msg);
                    DispatchMessageW(&msg);
                }
                Sleep(10);
            }
            if (req->state.load() == 1) {
                setText(d, IDC_WR_HINT, L"Записано успешно.");
            } else if (req->state.load() == 2) {
                std::lock_guard g(req->mtx);
                messageError(d, L"Ошибка записи: " + toW(req->error));
            } else {
                messageError(d, L"Запись не завершилась за 5 секунд.");
            }
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgWrite(HWND parent, App& app, const PollDef& p, uint16_t address, int count) {
    WriteCtx ctx{&app, &p, address, count};
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_WRITE), parent,
                    writeProc, LPARAM(&ctx));
    return true;
}

// ===========================================================================
//                             Симуляция
// ===========================================================================
struct SimCtx {
    SimEntry* s;
    bool      canRemove;   // закон уже существует — можно удалить
};

// Какие поля этому закону нужны, а какие для него не значат ничего. Гасить
// лишнее важнее, чем кажется: включённое поле «Шаг» у синуса заставляет искать
// смысл там, где его нет.
static void simSyncFields(HWND d) {
    const SimKind k = SimKind(cbSel(d, IDC_SIM_KIND));
    const Table   t = Table(cbSel(d, IDC_SIM_TABLE));
    const bool bits = (t == TBL_COIL || t == TBL_DISCRETE);
    const bool wave = (k == SIM_SINE || k == SIM_SAWTOOTH ||
                       k == SIM_TRIANGLE || k == SIM_SQUARE);
    const bool ramp = (k == SIM_INCREMENT || k == SIM_DECREMENT);
    const bool copy = (k == SIM_COPY);
    const bool range = !copy && !bits && k != SIM_TOGGLE;

    EnableWindow(GetDlgItem(d, IDC_SIM_MIN),      range);
    EnableWindow(GetDlgItem(d, IDC_SIM_MAX),      range);
    EnableWindow(GetDlgItem(d, IDC_SIM_MINLBL),   range);
    EnableWindow(GetDlgItem(d, IDC_SIM_MAXLBL),   range);
    EnableWindow(GetDlgItem(d, IDC_SIM_STEP),     ramp && !bits);
    EnableWindow(GetDlgItem(d, IDC_SIM_STEPLBL),  ramp && !bits);
    EnableWindow(GetDlgItem(d, IDC_SIM_CYCLE),    wave);
    EnableWindow(GetDlgItem(d, IDC_SIM_CYCLELBL), wave);
    EnableWindow(GetDlgItem(d, IDC_SIM_SRCTABLE),   copy);
    EnableWindow(GetDlgItem(d, IDC_SIM_SRCADDR),    copy);
    EnableWindow(GetDlgItem(d, IDC_SIM_SRCLBL),     copy);
    EnableWindow(GetDlgItem(d, IDC_SIM_SRCADDRLBL), copy);

    std::wstring note;
    if (wave) {
        const long long per = getNum(d, IDC_SIM_PERIOD, 200);
        const long long cyc = getNum(d, IDC_SIM_CYCLE, 10000);
        if (per > 0 && cyc > 0)
            note = fmt(L"Полный период за %g с, %lld шагов на цикл",
                       double(cyc) / 1000.0, cyc / (per ? per : 1));
    } else if (ramp) {
        note = L"Шаг раз в такт; дойдя до края, значение начинается заново";
    } else if (copy) {
        note = bits ? L"Биты копируются как есть" : L"Значение копируется как есть";
    } else if (k == SIM_RANDOM) {
        note = L"Каждый такт — новое число в пределах диапазона";
    }
    setText(d, IDC_SIM_NOTE, note);
}

// Подставить значения по умолчанию для выбранного закона. Вызывается при смене
// закона: руками подобрать осмысленные числа с первого раза не выходит, а
// править подставленное — дело одной минуты.
static void simApplyDefaults(HWND d) {
    SimEntry tmp;
    tmp.table   = Table(cbSel(d, IDC_SIM_TABLE));
    tmp.kind    = SimKind(cbSel(d, IDC_SIM_KIND));
    tmp.format  = Format(cbSel(d, IDC_SIM_FORMAT));
    tmp.address = uint16_t(getNum(d, IDC_SIM_ADDR, 0));
    simFillDefaults(tmp);
    setText(d, IDC_SIM_MIN,  fmt(L"%g", tmp.minValue));
    setText(d, IDC_SIM_MAX,  fmt(L"%g", tmp.maxValue));
    setText(d, IDC_SIM_STEP, fmt(L"%g", tmp.step));
    setNum(d, IDC_SIM_PERIOD, tmp.periodMs);
    setNum(d, IDC_SIM_CYCLE,  tmp.cycleMs);
    cbFill(d, IDC_SIM_SRCTABLE, tableList(), int(tmp.srcTable));
    setNum(d, IDC_SIM_SRCADDR, tmp.srcAddress);
}

static INT_PTR CALLBACK simProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<SimCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    SimEntry* s = ctx ? ctx->s : nullptr;
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<SimCtx*>(l);
        s = ctx->s;
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        EnableWindow(GetDlgItem(d, IDC_SIM_DELETE), ctx->canRemove);
        attachHints(d, kSimHints);
        cbFill(d, IDC_SIM_TABLE, tableList(), int(s->table));
        setNum(d, IDC_SIM_ADDR, s->address);
        setNum(d, IDC_SIM_COUNT, s->count);
        std::vector<std::wstring> kinds;
        for (int i = 0; i < SIM_COUNT; ++i) kinds.push_back(toW(simKindName(SimKind(i))));
        cbFill(d, IDC_SIM_KIND, kinds, int(s->kind));
        cbFill(d, IDC_SIM_FORMAT, formatList(), int(s->format));
        cbFill(d, IDC_SIM_ORDER, orderList(), int(s->order));
        setText(d, IDC_SIM_MIN, fmt(L"%g", s->minValue));
        setText(d, IDC_SIM_MAX, fmt(L"%g", s->maxValue));
        setText(d, IDC_SIM_STEP, fmt(L"%g", s->step));
        setNum(d, IDC_SIM_PERIOD, s->periodMs);
        setNum(d, IDC_SIM_CYCLE, s->cycleMs);
        cbFill(d, IDC_SIM_SRCTABLE, tableList(), int(s->srcTable));
        setNum(d, IDC_SIM_SRCADDR, s->srcAddress);
        setCheck(d, IDC_SIM_ENABLED, s->enabled);
        simSyncFields(d);
        return TRUE;
    }
    case WM_COMMAND:
        // Сменили закон — подставляем его значения по умолчанию. Сменили
        // таблицу — только пересобираем набор полей: числа пользователь уже
        // мог поправить, и терять их из-за смены таблицы обидно.
        if (LOWORD(w) == IDC_SIM_KIND && HIWORD(w) == CBN_SELCHANGE) {
            simApplyDefaults(d);
            simSyncFields(d);
            return TRUE;
        }
        if ((LOWORD(w) == IDC_SIM_TABLE || LOWORD(w) == IDC_SIM_FORMAT) &&
            HIWORD(w) == CBN_SELCHANGE) {
            simSyncFields(d);
            return TRUE;
        }
        if ((LOWORD(w) == IDC_SIM_PERIOD || LOWORD(w) == IDC_SIM_CYCLE) &&
            HIWORD(w) == EN_CHANGE) {
            simSyncFields(d);
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            const long long addr = getNum(d, IDC_SIM_ADDR, 0);
            const long long cnt = getNum(d, IDC_SIM_COUNT, 1);
            if (addr < 0 || addr > 65535 || cnt < 1 || cnt > 65536) {
                messageError(d, L"Проверьте адрес и количество элементов.");
                return TRUE;
            }
            s->table = Table(cbSel(d, IDC_SIM_TABLE));
            s->address = uint16_t(addr);
            s->count = uint16_t(cnt);
            s->kind = SimKind(cbSel(d, IDC_SIM_KIND));
            s->format = Format(cbSel(d, IDC_SIM_FORMAT));
            s->order = ByteOrder(cbSel(d, IDC_SIM_ORDER));
            double v = 0;
            parseValue(getText(d, IDC_SIM_MIN), FMT_DOUBLE, v); s->minValue = v;
            parseValue(getText(d, IDC_SIM_MAX), FMT_DOUBLE, v); s->maxValue = v;
            parseValue(getText(d, IDC_SIM_STEP), FMT_DOUBLE, v); s->step = v;
            if (s->maxValue <= s->minValue) s->maxValue = s->minValue + 1;
            s->periodMs = uint32_t(getNum(d, IDC_SIM_PERIOD, 1000));
            if (s->periodMs < 10) s->periodMs = 10;
            s->cycleMs = uint32_t(getNum(d, IDC_SIM_CYCLE, 10000));
            if (s->cycleMs < s->periodMs) s->cycleMs = s->periodMs;
            s->srcTable = Table(cbSel(d, IDC_SIM_SRCTABLE));
            s->srcAddress = uint16_t(getNum(d, IDC_SIM_SRCADDR, 0));
            if (s->kind == SIM_COPY) {
                const bool dstBits = (s->table == TBL_COIL || s->table == TBL_DISCRETE);
                const bool srcBits = (s->srcTable == TBL_COIL || s->srcTable == TBL_DISCRETE);
                if (dstBits != srcBits) {
                    messageError(d, L"Копировать можно только между таблицами одного рода:\n"
                                    L"биты из битов, регистры из регистров.");
                    return TRUE;
                }
                if (s->srcTable == s->table && s->srcAddress == s->address) {
                    messageError(d, L"Источник совпадает с приёмником — копировать нечего.");
                    return TRUE;
                }
            }
            s->enabled = getCheck(d, IDC_SIM_ENABLED);
            s->nextTick = 0;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDC_SIM_DELETE) {
            if (askYesNo(d, L"Удалить закон симуляции для этой таблицы?\n"
                            L"Значения регистров останутся как есть."))
                EndDialog(d, IDC_SIM_DELETE);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

SimResult dlgSim(HWND parent, SimEntry& s, bool canRemove) {
    SimCtx ctx{&s, canRemove};
    const INT_PTR r = DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_SIM), parent,
                                      simProc, LPARAM(&ctx));
    if (r == IDOK) return SIM_SAVE;
    if (r == IDC_SIM_DELETE) return SIM_REMOVE;
    return SIM_CANCEL;
}

// ===========================================================================
//                           Инжектор отказов
// ===========================================================================
static INT_PTR CALLBACK faultProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* f = reinterpret_cast<FaultConfig*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        f = reinterpret_cast<FaultConfig*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(f));
        attachHints(d, kFaultHints);
        setCheck(d, IDC_FLT_ENABLED, f->enabled);
        setNum(d, IDC_FLT_DELAY, f->responseDelayMs);
        setNum(d, IDC_FLT_JITTER, f->jitterMs);
        setNum(d, IDC_FLT_DROP, f->dropPercent);
        setNum(d, IDC_FLT_CORRUPT, f->corruptPercent);
        setCheck(d, IDC_FLT_LISTEN, f->listenOnly);
        setCheck(d, IDC_FLT_ALLFC, f->forcedFcMask == 0);

        std::vector<std::pair<std::wstring, int>> excs;
        excs.push_back({L"— не подменять ответ —", 0});
        for (uint8_t c : {EX_ILLEGAL_FUNCTION, EX_ILLEGAL_DATA_ADDRESS, EX_ILLEGAL_DATA_VALUE,
                          EX_SERVER_FAILURE, EX_ACKNOWLEDGE, EX_SERVER_BUSY, EX_NEGATIVE_ACK,
                          EX_MEMORY_PARITY, EX_GATEWAY_PATH, EX_GATEWAY_TARGET})
            excs.push_back({toW(excName(c)), c});
        cbFillData(d, IDC_FLT_EXC, excs, f->forcedException);

        HWND lv = GetDlgItem(d, IDC_FLT_FCLIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_CHECKBOXES | LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        RECT lr{};
        GetClientRect(lv, &lr);
        LVCOLUMNW c{};
        c.mask = LVCF_WIDTH;
        // Ширина по клиентской области минус место под вертикальную полосу —
        // иначе появляется лишняя горизонтальная прокрутка.
        c.cx = (lr.right - lr.left) - GetSystemMetrics(SM_CXVSCROLL) - 4;
        ListView_InsertColumn(lv, 0, &c);
        for (int i = 0; i < kFaultFcCount; ++i) {
            LVITEMW it{};
            it.mask = LVIF_TEXT;
            it.iItem = i;
            std::wstring name = toW(fcName(kFaultFcList[i]));
            it.pszText = const_cast<wchar_t*>(name.c_str());
            ListView_InsertItem(lv, &it);
            ListView_SetCheckState(lv, i, (f->forcedFcMask >> i) & 1u);
        }
        EnableWindow(lv, f->forcedFcMask != 0);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDC_FLT_ALLFC) {
            EnableWindow(GetDlgItem(d, IDC_FLT_FCLIST), !getCheck(d, IDC_FLT_ALLFC));
            return TRUE;
        }
        if (LOWORD(w) == IDOK) {
            f->enabled = getCheck(d, IDC_FLT_ENABLED);
            f->responseDelayMs = uint32_t(getNum(d, IDC_FLT_DELAY));
            f->jitterMs = uint32_t(getNum(d, IDC_FLT_JITTER));
            long long dp = getNum(d, IDC_FLT_DROP);
            long long cp = getNum(d, IDC_FLT_CORRUPT);
            dp = (dp < 0) ? 0 : (dp > 100 ? 100 : dp);
            cp = (cp < 0) ? 0 : (cp > 100 ? 100 : cp);
            f->dropPercent = uint8_t(dp);
            f->corruptPercent = uint8_t(cp);
            f->forcedException = uint8_t(cbSelData(d, IDC_FLT_EXC, 0));
            f->listenOnly = getCheck(d, IDC_FLT_LISTEN);
            if (getCheck(d, IDC_FLT_ALLFC)) {
                f->forcedFcMask = 0;
            } else {
                HWND lv = GetDlgItem(d, IDC_FLT_FCLIST);
                uint32_t mask = 0;
                for (int i = 0; i < kFaultFcCount; ++i)
                    if (ListView_GetCheckState(lv, i)) mask |= (1u << i);
                if (mask == 0) mask = 0xFFFFFFFFu;   // «ничего не выбрано» = ко всем
                f->forcedFcMask = mask;
            }
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgFault(HWND parent, FaultConfig& f) {
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_FAULT), parent,
                           faultProc, LPARAM(&f)) == IDOK;
}

// ===========================================================================
//                            Ввод значения
// ===========================================================================
struct ValCtx {
    std::wstring caption;
    Format f;
    ByteOrder o;
    double value;
};

static INT_PTR CALLBACK valProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* c = reinterpret_cast<ValCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        c = reinterpret_cast<ValCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(c));
        SetWindowTextW(d, c->caption.c_str());
        setText(d, IDC_VAL_HINT, fmt(L"Формат: %s, порядок: %s.\nДопустимы 0x… и 0b…",
                                     toW(formatName(c->f)).c_str(),
                                     toW(byteOrderName(c->o)).c_str()));
        uint16_t r[4] = {0, 0, 0, 0};
        valueToRegs(c->value, c->f, c->o, r);
        setText(d, IDC_VAL_TEXT, formatValue(r, formatRegCount(c->f), c->f, c->o));
        SendMessageW(GetDlgItem(d, IDC_VAL_TEXT), EM_SETSEL, 0, -1);
        SetFocus(GetDlgItem(d, IDC_VAL_TEXT));
        return FALSE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            double v = 0;
            if (!parseValue(getText(d, IDC_VAL_TEXT), c->f, v)) {
                messageError(d, L"Не удалось разобрать значение.");
                return TRUE;
            }
            c->value = v;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgSetValue(HWND parent, const std::wstring& caption, Format f, ByteOrder o, double& value) {
    ValCtx c{caption, f, o, value};
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_VALUE), parent,
                        valProc, LPARAM(&c)) != IDOK)
        return false;
    value = c.value;
    return true;
}

// ===========================================================================
//                            Свойства проекта

// ===========================================================================
//                      МЭК 60870-5-104: параметры канала
// ===========================================================================
static const FieldHint kIec104Hints[] = {
    {IDC_I104_CA, L"Общий адрес ASDU — адрес станции. У пункта управления это адрес той\n"
                  L"станции, которую опрашиваем; у самой станции адрес задаётся у устройства."},
    {IDC_I104_ORIG, L"Адрес источника — второй байт причины передачи. Ноль означает «не\n"
                    L"используется»; так настроено у большинства систем."},
    {IDC_I104_K, L"Сколько своих кадров можно оставить неподтверждёнными. Дойдя до k,\n"
                 L"сторона умолкает и ждёт подтверждения. Стандартное значение — 12."},
    {IDC_I104_W, L"Через сколько принятых кадров отправить подтверждение.\n"
                 L"Стандарт советует примерно две трети от k; по умолчанию 8."},
    {IDC_I104_T0, L"Тайм-аут установления соединения, секунды."},
    {IDC_I104_T1, L"Сколько ждать подтверждения переданного кадра. Не дождались —\n"
                  L"соединение считается потерянным и закрывается."},
    {IDC_I104_T2, L"Через сколько подтвердить принятое, если кадров пришло меньше w.\n"
                  L"Обязано быть меньше t1."},
    {IDC_I104_T3, L"Сколько молчания до проверки связи кадром TESTFR."},
    {IDC_I104_GI, L"Как часто пункт управления просит общий опрос — полную картину.\n"
                  L"0 — только один раз, сразу после разрешения передачи."},
    {IDC_I104_TIMESYNC, L"Пункт управления будет задавать станции время (C_CS_NA_1)."},
};

struct Iec104Ctx {
    IecConfig* cfg;
    Role       role;
    ProtoKind  proto;
};

static void iec104Sync(HWND d) {
    auto* ctx = reinterpret_cast<Iec104Ctx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    const bool master = ctx && ctx->role == ROLE_MASTER;
    const bool is101  = ctx && ctx->proto == PROTO_IEC101;
    EnableWindow(GetDlgItem(d, IDC_I104_GI), master);
    EnableWindow(GetDlgItem(d, IDC_I104_TIMESYNC), master && !is101);
    EnableWindow(GetDlgItem(d, IDC_I104_TIMESYNCMS),
                 master && !is101 && getCheck(d, IDC_I104_TIMESYNC));
    EnableWindow(GetDlgItem(d, IDC_I104_CLASS2), master && is101);
    // Общий адрес нужен только пункту управления: у станции он у устройства, и
    // показывать его здесь значило бы завести вторую правду об одном адресе.
    EnableWindow(GetDlgItem(d, IDC_I104_CA), master);
    EnableWindow(GetDlgItem(d, IDC_I104_CALBL), master);

    // Окна и тайм-ауты — только у 104: на последовательной линии нумерации
    // кадров нет вовсе, там за потерю отвечает бит FCB.
    for (int id : {IDC_I104_GRP104, IDC_I104_K, IDC_I104_W, IDC_I104_T0,
                   IDC_I104_T1, IDC_I104_T2, IDC_I104_T3})
        EnableWindow(GetDlgItem(d, id), !is101);
    // Канальный адрес и размеры полей — только у 101: у 104 они закреплены
    // стандартом (2/2/3), и выбирать там нечего.
    for (int id : {IDC_I104_GRP101, IDC_I104_LINKADDR, IDC_I104_LINKSIZE,
                   IDC_I104_COTSIZE, IDC_I104_CASIZE, IDC_I104_IOASIZE})
        EnableWindow(GetDlgItem(d, id), is101);

    iec::T104Params p;
    p.k  = uint16_t(getNum(d, IDC_I104_K, 12));
    p.w  = uint16_t(getNum(d, IDC_I104_W, 8));
    p.t0 = uint16_t(getNum(d, IDC_I104_T0, 30));
    p.t1 = uint16_t(getNum(d, IDC_I104_T1, 15));
    p.t2 = uint16_t(getNum(d, IDC_I104_T2, 10));
    p.t3 = uint16_t(getNum(d, IDC_I104_T3, 20));
    std::wstring note;
    if (is101) {
        note = master
            ? L"Пункт управления: сбрасывает канал, опрашивает классы 2 и 1"
            : L"Станция: молчит, пока не спросят; события копит и помечает битом ACD";
    } else {
        const std::string bad = p.check();
        note = bad.empty()
            ? (master ? L"Пункт управления: подключается, разрешает передачу, просит общий опрос"
                      : L"Станция: ждёт подключения, шлёт изменения сама")
            : toW("Не сходится: " + bad);
    }
    setText(d, IDC_I104_NOTE, note);
}

static INT_PTR CALLBACK iec104Proc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<Iec104Ctx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<Iec104Ctx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kIec104Hints);
        const IecConfig& c = *ctx->cfg;
        setNum(d, IDC_I104_CA, c.commonAddress);
        setNum(d, IDC_I104_ORIG, c.originator);
        setNum(d, IDC_I104_K, c.t104.k);
        setNum(d, IDC_I104_W, c.t104.w);
        setNum(d, IDC_I104_T0, c.t104.t0);
        setNum(d, IDC_I104_T1, c.t104.t1);
        setNum(d, IDC_I104_T2, c.t104.t2);
        setNum(d, IDC_I104_T3, c.t104.t3);
        setNum(d, IDC_I104_GI, c.interrogationMs);
        setNum(d, IDC_I104_CLASS2, c.class2PollMs);
        setCheck(d, IDC_I104_TIMESYNC, c.timeSync);
        setNum(d, IDC_I104_TIMESYNCMS, c.timeSyncMs);
        setNum(d, IDC_I104_LINKADDR, c.linkAddress);
        cbFillData(d, IDC_I104_LINKSIZE,
                   {{L"нет (0)", 0}, {L"1", 1}, {L"2", 2}}, c.linkAddrSize);
        cbFillData(d, IDC_I104_COTSIZE, {{L"1", 1}, {L"2", 2}}, c.cotSize);
        cbFillData(d, IDC_I104_CASIZE,  {{L"1", 1}, {L"2", 2}}, c.caSize);
        cbFillData(d, IDC_I104_IOASIZE, {{L"1", 1}, {L"2", 2}, {L"3", 3}}, c.ioaSize);
        iec104Sync(d);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (HIWORD(w) == EN_CHANGE || id == IDC_I104_TIMESYNC) { iec104Sync(d); }
        if (id == IDOK) {
            IecConfig& c = *ctx->cfg;
            iec::T104Params p;
            p.k  = uint16_t(getNum(d, IDC_I104_K, 12));
            p.w  = uint16_t(getNum(d, IDC_I104_W, 8));
            p.t0 = uint16_t(getNum(d, IDC_I104_T0, 30));
            p.t1 = uint16_t(getNum(d, IDC_I104_T1, 15));
            p.t2 = uint16_t(getNum(d, IDC_I104_T2, 10));
            p.t3 = uint16_t(getNum(d, IDC_I104_T3, 20));
            const bool is101 = (ctx->proto == PROTO_IEC101);
            if (!is101) {
                const std::string bad = p.check();
                if (!bad.empty()) {
                    messageError(d, (L"Параметры не сходятся: " + toW(bad) + L".").c_str());
                    return TRUE;
                }
            }
            const long long ca = getNum(d, IDC_I104_CA, 1);
            if (ca < 0 || ca > 65535) {
                messageError(d, L"Общий адрес — от 0 до 65535.");
                return TRUE;
            }
            c.t104 = p;
            c.commonAddress = uint16_t(ca);
            c.originator = uint8_t(getNum(d, IDC_I104_ORIG, 0));
            c.interrogationMs = uint32_t(getNum(d, IDC_I104_GI, 60000));
            c.timeSync = getCheck(d, IDC_I104_TIMESYNC);
            c.timeSyncMs = uint32_t(getNum(d, IDC_I104_TIMESYNCMS, 3600000));
            if (c.timeSyncMs < 1000) c.timeSyncMs = 1000;
            c.class2PollMs = uint32_t(getNum(d, IDC_I104_CLASS2, 1000));
            const long long la = getNum(d, IDC_I104_LINKADDR, 1);
            if (la < 0 || la > 65535) {
                messageError(d, L"Адрес канала — от 0 до 65535.");
                return TRUE;
            }
            c.linkAddress  = uint16_t(la);
            c.linkAddrSize = uint8_t(cbSelData(d, IDC_I104_LINKSIZE, 1));
            c.cotSize = uint8_t(cbSelData(d, IDC_I104_COTSIZE, 2));
            c.caSize  = uint8_t(cbSelData(d, IDC_I104_CASIZE, 2));
            c.ioaSize = uint8_t(cbSelData(d, IDC_I104_IOASIZE, 3));
            // Адрес канала в один октет не вмещает больше 255 — сказать об этом
            // надо здесь, а не оставлять станцию неотвечающей.
            if (c.linkAddrSize == 1 && c.linkAddress > 255) {
                messageError(d, L"В один октет адрес канала больше 255 не влезет.");
                return TRUE;
            }
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default: break;
    }
    return FALSE;
}

bool dlgIec104(HWND parent, IecConfig& cfg, Role role, ProtoKind proto) {
    Iec104Ctx ctx{&cfg, role, proto};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_IEC104), parent,
                           iec104Proc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                      МЭК 60870-5: одна точка
// ===========================================================================
// Список типов для выбора. Держим его коротким и осмысленным: типы, которых в
// направлении контроля не бывает, в списке точки не нужны — команда задаётся
// не типом объекта, а галочкой «принимать команды».
static std::vector<std::pair<std::wstring, int>> iecTypeList() {
    return {
        {L"M_SP_NA_1 — одноэлементная (бит)", iec::M_SP_NA_1},
        {L"M_SP_TB_1 — одноэлементная + метка времени", iec::M_SP_TB_1},
        {L"M_DP_NA_1 — двухэлементная", iec::M_DP_NA_1},
        {L"M_DP_TB_1 — двухэлементная + метка времени", iec::M_DP_TB_1},
        {L"M_ST_NA_1 — положение отпайки", iec::M_ST_NA_1},
        {L"M_ST_TB_1 — положение отпайки + метка", iec::M_ST_TB_1},
        {L"M_ME_NA_1 — измерение, нормализованное", iec::M_ME_NA_1},
        {L"M_ME_NB_1 — измерение, масштабированное", iec::M_ME_NB_1},
        {L"M_ME_NC_1 — измерение, с плавающей запятой", iec::M_ME_NC_1},
        {L"M_ME_TD_1 — нормализованное + метка", iec::M_ME_TD_1},
        {L"M_ME_TE_1 — масштабированное + метка", iec::M_ME_TE_1},
        {L"M_ME_TF_1 — с плавающей запятой + метка", iec::M_ME_TF_1},
    };
}

static const FieldHint kIecPointHints[] = {
    {IDC_IPT_IOA, L"Адрес объекта информации. У 104 он трёхбайтный: 1…16777215.\n"
                  L"Это главный адрес точки — по нему её спрашивают и ею управляют."},
    {IDC_IPT_TYPE, L"Каким типом объекта точка отдаётся в линию. Тип решает и то, что\n"
                   L"можно передать: бит, двухпозиционное состояние или число."},
    {IDC_IPT_GROUP, L"Группа общего опроса, 1…16. Ноль — точка отдаётся только по\n"
                    L"общему опросу без группы (QOI 20)."},
    {IDC_IPT_SPONT, L"Отдавать изменения сразу, как они случились. Так и работает МЭК:\n"
                    L"опрос здесь — исключение. Выключите для того, что меняется непрерывно."},
    {IDC_IPT_CMD, L"Принимать команды и уставки на этот адрес. Для измерений обычно не нужно."},
    {IDC_IPT_BIND, L"Брать значение из таблицы Modbus этого же устройства.\n"
                   L"Тогда одно устройство видно сразу по обоим протоколам, а команда\n"
                   L"по МЭК пишет в ту же таблицу — получается шлюз."},
    {IDC_IPT_SCALE, L"Значение МЭК = значение из таблицы × множитель + смещение.\n"
                    L"Например, в регистре ток в десятых долях ампера — множитель 0,1."},
};

struct IecPointCtx {
    IecPoint* p;
    bool      isNew;
};

static void iecPointSync(HWND d) {
    const bool bind = getCheck(d, IDC_IPT_BIND);
    for (int id : {IDC_IPT_TABLE, IDC_IPT_ADDR, IDC_IPT_FORMAT, IDC_IPT_ORDER,
                   IDC_IPT_SCALE, IDC_IPT_OFFSET})
        EnableWindow(GetDlgItem(d, id), bind);

    const bool bitTable = bind && (Table(cbSel(d, IDC_IPT_TABLE)) == TBL_COIL ||
                                   Table(cbSel(d, IDC_IPT_TABLE)) == TBL_DISCRETE);
    EnableWindow(GetDlgItem(d, IDC_IPT_FORMAT), bind && !bitTable);
    EnableWindow(GetDlgItem(d, IDC_IPT_ORDER), bind && !bitTable);

    IecPoint tmp;
    tmp.type = uint8_t(cbSelData(d, IDC_IPT_TYPE, iec::M_SP_NA_1));
    tmp.bind.enabled = bind;
    tmp.bind.table = Table(cbSel(d, IDC_IPT_TABLE));
    tmp.bind.format = Format(cbSel(d, IDC_IPT_FORMAT));
    const std::string bad = iecBindingCheck(tmp);

    std::wstring note;
    if (!bad.empty()) note = toW(bad);
    else if (!bind)   note = L"Значение хранится в самой точке — так удобно тому, чего в Modbus нет";
    else if (bitTable) note = L"Бит таблицы: не ноль — «включено»";
    else {
        double sc = 1.0, of = 0.0;
        parseValue(getText(d, IDC_IPT_SCALE), FMT_DOUBLE, sc);
        parseValue(getText(d, IDC_IPT_OFFSET), FMT_DOUBLE, of);
        note = fmt(L"Значение = регистр × %g + %g", sc, of);
    }
    setText(d, IDC_IPT_NOTE, note);
}

static INT_PTR CALLBACK iecPointProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<IecPointCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<IecPointCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kIecPointHints);
        const IecPoint& p = *ctx->p;
        setNum(d, IDC_IPT_IOA, p.ioa);
        setText(d, IDC_IPT_NAME, toW(p.name));
        cbFillData(d, IDC_IPT_TYPE, iecTypeList(), p.type);
        setNum(d, IDC_IPT_GROUP, p.group);
        setCheck(d, IDC_IPT_SPONT, p.spontaneous);
        setCheck(d, IDC_IPT_CMD, p.acceptCommands);
        setCheck(d, IDC_IPT_BIND, p.bind.enabled);
        cbFill(d, IDC_IPT_TABLE, tableList(), int(p.bind.table));
        setNum(d, IDC_IPT_ADDR, p.bind.address);
        cbFill(d, IDC_IPT_FORMAT, formatList(), int(p.bind.format));
        cbFill(d, IDC_IPT_ORDER, orderList(), int(p.bind.order));
        setText(d, IDC_IPT_SCALE, fmt(L"%g", p.bind.scale));
        setText(d, IDC_IPT_OFFSET, fmt(L"%g", p.bind.offset));
        iecPointSync(d);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_IPT_BIND || (HIWORD(w) == CBN_SELCHANGE &&
                                   (id == IDC_IPT_TABLE || id == IDC_IPT_TYPE ||
                                    id == IDC_IPT_FORMAT)) ||
            (HIWORD(w) == EN_CHANGE && (id == IDC_IPT_SCALE || id == IDC_IPT_OFFSET))) {
            iecPointSync(d);
            return TRUE;
        }
        if (id == IDOK) {
            IecPoint& p = *ctx->p;
            const long long ioa = getNum(d, IDC_IPT_IOA, 1);
            if (ioa < 1 || ioa > 16777215) {
                messageError(d, L"Адрес объекта — от 1 до 16777215.");
                return TRUE;
            }
            const long long grp = getNum(d, IDC_IPT_GROUP, 0);
            if (grp < 0 || grp > 16) {
                messageError(d, L"Группа опроса — от 0 до 16.");
                return TRUE;
            }
            p.ioa  = uint32_t(ioa);
            p.name = toU8(getText(d, IDC_IPT_NAME));
            p.type = uint8_t(cbSelData(d, IDC_IPT_TYPE, iec::M_SP_NA_1));
            p.group = uint8_t(grp);
            p.spontaneous = getCheck(d, IDC_IPT_SPONT);
            p.acceptCommands = getCheck(d, IDC_IPT_CMD);
            p.bind.enabled = getCheck(d, IDC_IPT_BIND);
            p.bind.table = Table(cbSel(d, IDC_IPT_TABLE));
            p.bind.address = uint16_t(getNum(d, IDC_IPT_ADDR, 0));
            p.bind.format = Format(cbSel(d, IDC_IPT_FORMAT));
            p.bind.order = ByteOrder(cbSel(d, IDC_IPT_ORDER));
            double sc = 1.0, of = 0.0;
            parseValue(getText(d, IDC_IPT_SCALE), FMT_DOUBLE, sc);
            parseValue(getText(d, IDC_IPT_OFFSET), FMT_DOUBLE, of);
            p.bind.scale = sc;
            p.bind.offset = of;
            if (p.bind.scale == 0.0) p.bind.scale = 1.0;

            const std::string bad = iecBindingCheck(p);
            if (!bad.empty()) { messageError(d, toW(bad).c_str()); return TRUE; }
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default: break;
    }
    return FALSE;
}

bool dlgIecPoint(HWND parent, IecPoint& p, bool isNew) {
    IecPointCtx ctx{&p, isNew};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_IECPOINT), parent,
                           iecPointProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                      МЭК 60870-5: список точек устройства
// ===========================================================================
struct IecPointsCtx {
    IecPointTable* pts;
    uint16_t*      commonAddress;
    SlaveDevice*   dev;
};

static void iecPointsFill(HWND d, IecPointsCtx* ctx, int select) {
    HWND lv = GetDlgItem(d, IDC_IPTS_LIST);
    ListView_DeleteAllItems(lv);
    for (size_t i = 0; i < ctx->pts->size(); ++i) {
        const IecPoint& p = ctx->pts->at(i);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring s = fmt(L"%u", unsigned(p.ioa));
        it.pszText = const_cast<wchar_t*>(s.c_str());
        ListView_InsertItem(lv, &it);

        std::wstring type = toW(iec::typeName(p.type));
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(type.c_str()));
        std::wstring name = toW(p.name);
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(name.c_str()));

        // Короткое имя таблицы: в узкой колонке «Holding Registers (4x)» не
        // помещается, а «4x» понятно любому, кто работает с Modbus.
        const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
        std::wstring bind = L"— своё значение —";
        if (p.bind.enabled) {
            bind = fmt(L"%s %u", shortTable[p.bind.table & 3], unsigned(p.bind.address));
            if (p.bind.scale != 1.0 || p.bind.offset != 0.0)
                bind += fmt(L" ×%g%+g", p.bind.scale, p.bind.offset);
        }
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(bind.c_str()));

        std::wstring flags;
        if (p.spontaneous) flags += L"спорадически";
        if (p.acceptCommands) { if (!flags.empty()) flags += L", "; flags += L"команды"; }
        if (p.group) flags += fmt(L", группа %u", unsigned(p.group));
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(flags.c_str()));
    }
    if (select >= 0 && select < int(ctx->pts->size()))
        ListView_SetItemState(lv, select, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);

    setText(d, IDC_IPTS_NOTE,
            ctx->pts->empty()
                ? L"Точек нет: по 104 это устройство не отдаст ничего. Добавьте хотя бы одну."
                : fmt(L"Точек: %u", unsigned(ctx->pts->size())));
}

static int iecPointsSelected(HWND d) {
    return ListView_GetNextItem(GetDlgItem(d, IDC_IPTS_LIST), -1, LVNI_SELECTED);
}

static INT_PTR CALLBACK iecPointsProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<IecPointsCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<IecPointsCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        setNum(d, IDC_IPTS_CA, *ctx->commonAddress);

        HWND lv = GetDlgItem(d, IDC_IPTS_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"IOA", L"Тип объекта", L"Подпись", L"Привязка", L"Свойства"};
        const int widths[]    = {55, 170, 100, 110, 105};
        for (int i = 0; i < 5; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        iecPointsFill(d, ctx, ctx->pts->empty() ? -1 : 0);
        return TRUE;
    }
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->idFrom == IDC_IPTS_LIST && nm->code == NM_DBLCLK) {
            SendMessageW(d, WM_COMMAND, IDC_IPTS_EDIT, 0);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_IPTS_ADD) {
            IecPoint p;
            // Новая точка получает следующий свободный адрес: подряд идущие
            // адреса — обычный случай, и набирать их руками незачем.
            p.ioa = ctx->pts->empty() ? 1 : ctx->pts->at(ctx->pts->size() - 1).ioa + 1;
            if (dlgIecPoint(d, p, true)) {
                const size_t idx = ctx->pts->set(p);
                iecPointsFill(d, ctx, int(idx));
            }
            return TRUE;
        }
        if (id == IDC_IPTS_EDIT) {
            const int sel = iecPointsSelected(d);
            if (sel < 0) return TRUE;
            IecPoint p = ctx->pts->at(size_t(sel));
            const uint32_t oldIoa = p.ioa;
            if (dlgIecPoint(d, p, false)) {
                if (p.ioa != oldIoa) ctx->pts->remove(oldIoa);
                const size_t idx = ctx->pts->set(p);
                iecPointsFill(d, ctx, int(idx));
            }
            return TRUE;
        }
        if (id == IDC_IPTS_DEL) {
            const int sel = iecPointsSelected(d);
            if (sel < 0) return TRUE;
            const IecPoint& p = ctx->pts->at(size_t(sel));
            if (askYesNo(d, fmt(L"Удалить точку с адресом %u?", unsigned(p.ioa)).c_str())) {
                ctx->pts->remove(p.ioa);
                iecPointsFill(d, ctx, sel > 0 ? sel - 1 : 0);
            }
            return TRUE;
        }
        if (id == IDC_IPTS_FROMBLOCK) {
            // Завести точки на целый блок регистров: руками набивать сотню
            // адресов никто не станет, а блоки в устройстве уже описаны.
            Table t = TBL_HOLDING;
            uint32_t start = 0, count = 8;
            if (!ctx->dev || !dlgBlock(d, *ctx->dev, t, start, count)) return TRUE;
            const bool bits = SlaveDevice::isBitTable(t);
            uint32_t ioa = ctx->pts->empty() ? 1 : ctx->pts->at(ctx->pts->size() - 1).ioa + 1;
            for (uint32_t i = 0; i < count; ++i) {
                IecPoint p;
                p.ioa  = ioa++;
                p.type = bits ? iec::M_SP_NA_1 : iec::M_ME_NB_1;
                p.bind.enabled = true;
                p.bind.table   = t;
                p.bind.address = uint16_t(start + i);
                p.bind.format  = bits ? FMT_UNSIGNED : FMT_SIGNED;
                const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
                p.name = toU8(fmt(L"%s %u", shortTable[t & 3], unsigned(start + i)));
                ctx->pts->set(p);
            }
            iecPointsFill(d, ctx, 0);
            return TRUE;
        }
        if (id == IDOK) {
            const long long ca = getNum(d, IDC_IPTS_CA, 1);
            if (ca < 0 || ca > 65535) {
                messageError(d, L"Общий адрес — от 0 до 65535.");
                return TRUE;
            }
            *ctx->commonAddress = uint16_t(ca);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default: break;
    }
    return FALSE;
}

bool dlgIecPoints(HWND parent, SlaveDevice& dev) {
    // Правим копию: отказ в диалоге не должен оставить половину правок.
    IecPointTable pts;
    uint16_t ca = 1;
    {
        std::lock_guard g(dev.mtx);
        pts = dev.iecPoints;
        ca  = dev.iecCommonAddress;
    }
    IecPointsCtx ctx{&pts, &ca, &dev};
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_IECPOINTS), parent,
                        iecPointsProc, LPARAM(&ctx)) != IDOK)
        return false;
    {
        std::lock_guard g(dev.mtx);
        dev.iecPoints = pts;
        dev.iecCommonAddress = ca;
        ++dev.defineSeq;
    }
    return true;
}

// ===========================================================================
//                         M-Bus: параметры канала
// ===========================================================================
struct MbusParamCtx {
    MbusConfig* cfg;
    Role        role;
};

static INT_PTR CALLBACK mbusParamProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<MbusParamCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<MbusParamCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        setNum(d, IDC_MBP_POLL, ctx->cfg->pollMs);
        setCheck(d, IDC_MBP_INIT, ctx->cfg->initOnStart);
        const bool master = (ctx->role == ROLE_MASTER);
        EnableWindow(GetDlgItem(d, IDC_MBP_POLL), master);
        EnableWindow(GetDlgItem(d, IDC_MBP_INIT), master);
        setText(d, IDC_MBP_NOTE,
                master ? L"Мастер обходит все приборы канала по очереди, затем ждёт эту паузу. "
                         L"Счётчики обновляются редко — чаще раза в несколько секунд незачем."
                       : L"Эмулируемый прибор настраивать здесь нечего: адреса и записи задаются "
                         L"у устройства (Правка → Записи M-Bus…).");
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDOK) {
            const long long ms = getNum(d, IDC_MBP_POLL, 10000);
            if (ms < 100 || ms > 86400000) {
                messageError(d, L"Пауза — от 100 мс до суток.");
                return TRUE;
            }
            ctx->cfg->pollMs = uint32_t(ms);
            ctx->cfg->initOnStart = getCheck(d, IDC_MBP_INIT);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default: break;
    }
    return FALSE;
}

bool dlgMbusParams(HWND parent, MbusConfig& cfg, Role role) {
    MbusParamCtx ctx{&cfg, role};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_MBUSPARAM), parent,
                           mbusParamProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                         M-Bus: одна запись
// ===========================================================================
static const FieldHint kMbusRecHints[] = {
    {IDC_MBRC_VIF, L"Что это за величина и с каким шагом она уходит в линию (поле VIF).\n"
                   L"Значение задаётся в показываемых единицах — кВт·ч, м³, °C, — а шаг\n"
                   L"решает только округление: 123.456 кВт·ч с шагом 1 кВт·ч уйдёт как 123."},
    {IDC_MBRC_DC, L"Как число закодировано на линии (младшие биты DIF): целое, BCD или float.\n"
                  L"BCD — как у большинства счётчиков; для отрицательных — целое."},
    {IDC_MBRC_FN, L"Текущее значение, максимум, минимум или значение при ошибке."},
    {IDC_MBRC_STORAGE, L"Номер хранения: 0 — текущее, 1 и дальше — архивы (например, на\n"
                       L"отчётную дату). Архив с датой — это две записи с одним номером."},
    {IDC_MBRC_TARIFF, L"Тариф: 0 — сумма, 1, 2… — по тарифам."},
    {IDC_MBRC_VALUE, L"Значение в показываемых единицах. У даты — ГГГГ-ММ-ДД или\n"
                     L"ГГГГ-ММ-ДД ЧЧ:ММ; пусто — часы компьютера."},
    {IDC_MBRC_WRITE, L"Разрешить мастеру менять эту запись командой SND_UD (CI 51h)."},
    {IDC_MBRC_BIND, L"Брать значение из таблицы Modbus этого же устройства:\n"
                    L"значение = регистр × множитель + смещение, в показываемых единицах."},
};

struct MbusRecCtx {
    MbusRecord* r;
};

static std::vector<std::pair<std::wstring, int>> mbusDcList() {
    using namespace mbus;
    std::vector<std::pair<std::wstring, int>> v;
    for (int dc : {DC_INT8, DC_INT16, DC_INT24, DC_INT32, DC_INT48, DC_INT64, DC_REAL32,
                   DC_BCD2, DC_BCD4, DC_BCD6, DC_BCD8, DC_BCD12, DC_VARIABLE})
        v.push_back({toW(dataCodeName(uint8_t(dc))), dc});
    return v;
}

// Величины для выбора. Запись, пришедшая от чужого прибора, может быть с VIF,
// которого в списке нет (расширения, VIFE) — тогда первым пунктом идёт «как
// есть», и форма записи сохраняется нетронутой.
static std::vector<std::pair<std::wstring, int>> mbusVifList(const MbusRecord& r, bool& asIs) {
    std::vector<std::pair<std::wstring, int>> v;
    asIs = !r.vife.empty();
    bool found = false;
    for (const auto& c : mbus::vifChoices())
        if (c.vif == r.vif) found = true;
    if (!found) asIs = true;
    if (asIs) {
        mbus::Record w;
        w.vif = r.vif;
        w.vife = r.vife;
        v.push_back({L"Как пришло: " + toW(mbus::recordName(w)), -1});
    }
    for (const auto& c : mbus::vifChoices()) v.push_back({toW(c.label), c.vif});
    return v;
}

static bool isDateVif(int vif) {
    const mbus::VifKind k = mbus::vifInfo(uint8_t(vif < 0 ? 0 : vif)).kind;
    return vif >= 0 && (k == mbus::VK_DATE || k == mbus::VK_DATETIME);
}

static std::wstring mbusValueText(const MbusRecord& r) {
    const mbus::VifInfo vi = mbus::vifInfo(r.vif);
    if (vi.kind == mbus::VK_DATE || vi.kind == mbus::VK_DATETIME) {
        if (r.value <= 0) return L"";
        return toW(mbus::dateTimeText(mbus::dateTimeFromUnix(int64_t(r.value)),
                                      vi.kind == mbus::VK_DATETIME));
    }
    if ((r.dataCode & 0x0F) == mbus::DC_VARIABLE) return toW(r.text);
    return fmt(L"%.10g", r.value);
}

static bool parseDateText(const std::wstring& t, double& out) {
    if (t.empty()) { out = 0; return true; }
    int y = 0, mo = 0, dd = 0, h = 0, mi = 0;
    const int n = swscanf(t.c_str(), L"%d-%d-%d %d:%d", &y, &mo, &dd, &h, &mi);
    if (n != 3 && n != 5) return false;
    if (y < 1981 || y > 2080 || mo < 1 || mo > 12 || dd < 1 || dd > 31 || h < 0 || h > 23 ||
        mi < 0 || mi > 59)
        return false;
    mbus::DateTime dt;
    dt.year = y; dt.month = mo; dt.day = dd; dt.hour = h; dt.minute = mi;
    out = double(mbus::dateTimeToUnix(dt));
    return true;
}

static void mbusRecSync(HWND d, MbusRecCtx* ctx) {
    const bool bind = getCheck(d, IDC_MBRC_BIND);
    for (int id : {IDC_MBRC_TABLE, IDC_MBRC_ADDR, IDC_MBRC_FORMAT, IDC_MBRC_ORDER,
                   IDC_MBRC_SCALE, IDC_MBRC_OFFSET})
        EnableWindow(GetDlgItem(d, id), bind);
    const bool bitTable = bind && (Table(cbSel(d, IDC_MBRC_TABLE)) == TBL_COIL ||
                                   Table(cbSel(d, IDC_MBRC_TABLE)) == TBL_DISCRETE);
    EnableWindow(GetDlgItem(d, IDC_MBRC_FORMAT), bind && !bitTable);
    EnableWindow(GetDlgItem(d, IDC_MBRC_ORDER), bind && !bitTable);
    EnableWindow(GetDlgItem(d, IDC_MBRC_VALUE), !bind);

    int vif = int(cbSelData(d, IDC_MBRC_VIF, 0x03));
    const uint8_t realVif = vif < 0 ? ctx->r->vif : uint8_t(vif);
    const uint8_t dc = uint8_t(cbSelData(d, IDC_MBRC_DC, mbus::DC_INT32));

    std::wstring unit;
    const mbus::VifInfo vi = mbus::vifInfo(realVif);
    if (vi.kind == mbus::VK_DATE)          unit = L"ГГГГ-ММ-ДД, пусто — сегодня";
    else if (vi.kind == mbus::VK_DATETIME) unit = L"ГГГГ-ММ-ДД ЧЧ:ММ, пусто — часы";
    else if (dc == mbus::DC_VARIABLE)      unit = L"строка";
    else if (vi.unit && *vi.unit)          unit = toW(vi.unit) + L", шаг " + toW(mbus::vifResolution(realVif));
    setText(d, IDC_MBRC_UNIT, unit);

    MbusRecord tmp = *ctx->r;
    tmp.vif = realVif;
    tmp.dataCode = dc;
    tmp.bind.enabled = bind;
    const std::string bad = mbusRecordCheck(tmp);
    std::wstring note;
    if (!bad.empty()) note = toW(bad);
    else if (!bind)   note = L"Значение хранится в самой записи";
    else {
        double sc = 1.0, of = 0.0;
        parseValue(getText(d, IDC_MBRC_SCALE), FMT_DOUBLE, sc);
        parseValue(getText(d, IDC_MBRC_OFFSET), FMT_DOUBLE, of);
        note = fmt(L"Значение = регистр × %g + %g", sc, of);
        if (vi.unit && *vi.unit) note += L", " + toW(vi.unit);
    }
    setText(d, IDC_MBRC_NOTE, note);
}

static INT_PTR CALLBACK mbusRecProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<MbusRecCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<MbusRecCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kMbusRecHints);
        const MbusRecord& r = *ctx->r;
        setText(d, IDC_MBRC_NAME, toW(r.name));
        bool asIs = false;
        const auto vifs = mbusVifList(r, asIs);
        cbFillData(d, IDC_MBRC_VIF, vifs, asIs ? -1 : r.vif);
        cbFillData(d, IDC_MBRC_DC, mbusDcList(), r.dataCode);
        cbFillData(d, IDC_MBRC_FN, {{L"текущее", 0}, {L"максимум", 1}, {L"минимум", 2},
                                    {L"при ошибке", 3}}, r.function);
        setNum(d, IDC_MBRC_STORAGE, r.storage);
        setNum(d, IDC_MBRC_TARIFF, r.tariff);
        setNum(d, IDC_MBRC_SUBUNIT, r.subunit);
        setText(d, IDC_MBRC_VALUE, mbusValueText(r));
        setCheck(d, IDC_MBRC_WRITE, r.acceptWrite);
        setCheck(d, IDC_MBRC_BIND, r.bind.enabled);
        cbFill(d, IDC_MBRC_TABLE, tableList(), int(r.bind.table));
        setNum(d, IDC_MBRC_ADDR, r.bind.address);
        cbFill(d, IDC_MBRC_FORMAT, formatList(), int(r.bind.format));
        cbFill(d, IDC_MBRC_ORDER, orderList(), int(r.bind.order));
        setText(d, IDC_MBRC_SCALE, fmt(L"%g", r.bind.scale));
        setText(d, IDC_MBRC_OFFSET, fmt(L"%g", r.bind.offset));
        mbusRecSync(d, ctx);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_MBRC_BIND ||
            (HIWORD(w) == CBN_SELCHANGE && (id == IDC_MBRC_TABLE || id == IDC_MBRC_VIF ||
                                            id == IDC_MBRC_DC || id == IDC_MBRC_FORMAT)) ||
            (HIWORD(w) == EN_CHANGE && (id == IDC_MBRC_SCALE || id == IDC_MBRC_OFFSET))) {
            // Дата кодируется только одним способом — подставляем его сами.
            if (HIWORD(w) == CBN_SELCHANGE && id == IDC_MBRC_VIF) {
                const int vif = int(cbSelData(d, IDC_MBRC_VIF, 0x03));
                if (vif >= 0) {
                    const mbus::VifKind k = mbus::vifInfo(uint8_t(vif)).kind;
                    if (k == mbus::VK_DATE)     cbSelectData(d, IDC_MBRC_DC, mbus::DC_INT16);
                    if (k == mbus::VK_DATETIME) cbSelectData(d, IDC_MBRC_DC, mbus::DC_INT32);
                }
            }
            mbusRecSync(d, ctx);
            return TRUE;
        }
        if (id == IDOK) {
            MbusRecord r = *ctx->r;
            r.name = toU8(getText(d, IDC_MBRC_NAME));
            const int vif = int(cbSelData(d, IDC_MBRC_VIF, 0x03));
            if (vif >= 0) { r.vif = uint8_t(vif); r.vife.clear(); }
            r.dataCode = uint8_t(cbSelData(d, IDC_MBRC_DC, mbus::DC_INT32));
            r.function = uint8_t(cbSelData(d, IDC_MBRC_FN, 0));
            const long long st = getNum(d, IDC_MBRC_STORAGE, 0);
            const long long ta = getNum(d, IDC_MBRC_TARIFF, 0);
            const long long su = getNum(d, IDC_MBRC_SUBUNIT, 0);
            if (st < 0 || ta < 0 || su < 0) { messageError(d, L"Номера не бывают отрицательными."); return TRUE; }
            r.storage = uint32_t(st);
            r.tariff  = uint16_t(ta);
            r.subunit = uint16_t(su);
            r.acceptWrite = getCheck(d, IDC_MBRC_WRITE);
            r.bind.enabled = getCheck(d, IDC_MBRC_BIND);
            r.bind.table = Table(cbSel(d, IDC_MBRC_TABLE));
            r.bind.address = uint16_t(getNum(d, IDC_MBRC_ADDR, 0));
            r.bind.format = Format(cbSel(d, IDC_MBRC_FORMAT));
            r.bind.order = ByteOrder(cbSel(d, IDC_MBRC_ORDER));
            double sc = 1.0, of = 0.0;
            parseValue(getText(d, IDC_MBRC_SCALE), FMT_DOUBLE, sc);
            parseValue(getText(d, IDC_MBRC_OFFSET), FMT_DOUBLE, of);
            r.bind.scale = (sc == 0.0) ? 1.0 : sc;
            r.bind.offset = of;

            const std::wstring vt = getText(d, IDC_MBRC_VALUE);
            if (!r.bind.enabled) {
                if (isDateVif(r.vif)) {
                    if (!parseDateText(vt, r.value)) {
                        messageError(d, L"Дата — ГГГГ-ММ-ДД или ГГГГ-ММ-ДД ЧЧ:ММ; пусто — часы компьютера.");
                        return TRUE;
                    }
                } else if ((r.dataCode & 0x0F) == mbus::DC_VARIABLE) {
                    r.text = toU8(vt);
                } else {
                    double v = 0;
                    if (!vt.empty() && !parseValue(vt, FMT_DOUBLE, v)) {
                        messageError(d, L"Значение — число.");
                        return TRUE;
                    }
                    r.value = v;
                }
            }
            std::string bad = mbusRecordCheck(r);
            if (bad.empty() && !r.bind.enabled) {
                // Проверить, что значение вообще кодируется: 10000 в BCD из
                // четырёх цифр не влезет, и узнать это лучше здесь, а не из
                // монитора.
                SlaveDevice probe;
                mbus::Record wire;
                std::string e;
                if (!mbusToWire(probe, r, wire, e)) bad = e;
            }
            if (!bad.empty()) { messageError(d, toW(bad)); return TRUE; }
            *ctx->r = r;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default: break;
    }
    return FALSE;
}

bool dlgMbusRecord(HWND parent, MbusRecord& r) {
    MbusRecCtx ctx{&r};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_MBUSREC), parent,
                           mbusRecProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                    M-Bus: прибор на шине и его записи
// ===========================================================================
static const FieldHint kMbusRecsHints[] = {
    {IDC_MBR_ID, L"Заводской номер — 8 цифр. Вместе с изготовителем, версией и средой\n"
                 L"это вторичный адрес прибора: по нему мастер находит прибор, даже если\n"
                 L"у нескольких счётчиков одинаковый первичный адрес."},
    {IDC_MBR_MAN, L"Изготовитель — три латинские буквы (KAM, ZRI, SEN…).\n"
                  L"У мастера пусто — любой изготовитель."},
    {IDC_MBR_VER, L"Версия прибора, 0…255. У мастера 255 — любая."},
    {IDC_MBR_STATUS, L"Байт состояния в ответе: бит 2 — батарея разряжена, бит 3 —\n"
                     L"постоянная ошибка, бит 4 — временная. Шестнадцатерично, например 04."},
    {IDC_MBR_SECONDARY, L"Только для мастера: выбирать прибор по вторичному адресу (SND_UD\n"
                        L"с CI 52h на адрес 253), а не обращаться по первичному."},
};

struct MbusRecsCtx {
    MbusRecordTable* recs;
    MbusIdent*       ident;
};

static std::vector<std::pair<std::wstring, int>> mbusMediumList(bool withAny) {
    std::vector<std::pair<std::wstring, int>> v;
    if (withAny) v.push_back({L"любая (FFh)", 0xFF});
    for (int m : {0x00, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C,
                  0x0D, 0x0E, 0x0F, 0x16, 0x17, 0x18, 0x19})
        v.push_back({fmt(L"%02Xh — ", m) + toW(mbus::mediumName(uint8_t(m))), m});
    return v;
}

static void mbusRecsFill(HWND d, MbusRecsCtx* ctx, int select) {
    HWND lv = GetDlgItem(d, IDC_MBR_LIST);
    ListView_DeleteAllItems(lv);
    SlaveDevice probe;
    for (size_t i = 0; i < ctx->recs->size(); ++i) {
        const MbusRecord& r = ctx->recs->at(i);
        mbus::Record w;
        w.vif = r.vif;
        w.vife = r.vife;
        w.dataCode = r.dataCode;
        w.function = r.function;
        w.storage = r.storage;
        w.tariff = r.tariff;
        w.subunit = r.subunit;

        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring s = fmt(L"%u", unsigned(i + 1));
        it.pszText = const_cast<wchar_t*>(s.c_str());
        ListView_InsertItem(lv, &it);

        std::wstring name = toW(r.name.empty() ? mbus::recordName(w) : r.name);
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(name.c_str()));
        std::wstring what = toW(mbus::recordName(w));
        const std::string attrs = mbus::recordAttrs(w);
        if (!attrs.empty()) what += L" [" + toW(attrs) + L"]";
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(what.c_str()));
        std::wstring dc = toW(mbus::dataCodeName(r.dataCode));
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(dc.c_str()));

        const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
        std::wstring val;
        if (r.bind.enabled) {
            val = fmt(L"%s %u", shortTable[r.bind.table & 3], unsigned(r.bind.address));
            if (r.bind.scale != 1.0 || r.bind.offset != 0.0)
                val += fmt(L" ×%g%+g", r.bind.scale, r.bind.offset);
        } else {
            mbus::Record wire;
            std::string e;
            val = mbusToWire(probe, r, wire, e) ? toW(mbus::recordValueText(wire))
                                                 : L"ошибка: " + toW(e);
        }
        if (r.acceptWrite) val += L", запись";
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(val.c_str()));
    }
    if (select >= 0 && select < int(ctx->recs->size()))
        ListView_SetItemState(lv, select, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
    setText(d, IDC_MBR_NOTE,
            ctx->recs->empty()
                ? L"Записей нет: прибор ответит одним заголовком. Добавьте записи или возьмите шаблон."
                : fmt(L"Записей: %u. Порядок в списке — порядок в телеграмме.",
                      unsigned(ctx->recs->size())));
}

static int mbusRecsSelected(HWND d) {
    return ListView_GetNextItem(GetDlgItem(d, IDC_MBR_LIST), -1, LVNI_SELECTED);
}

static INT_PTR CALLBACK mbusRecsProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<MbusRecsCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<MbusRecsCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kMbusRecsHints);
        const MbusIdent& id = *ctx->ident;
        setText(d, IDC_MBR_ID, fmt(L"%08u", unsigned(id.id)));
        setText(d, IDC_MBR_MAN, toW(id.man));
        setNum(d, IDC_MBR_VER, id.version);
        setText(d, IDC_MBR_STATUS, fmt(L"%02X", unsigned(id.status)));
        cbFillData(d, IDC_MBR_MEDIUM, mbusMediumList(true), id.medium);
        setCheck(d, IDC_MBR_SECONDARY, id.secondary);
        SendDlgItemMessageW(d, IDC_MBR_ID, EM_LIMITTEXT, 8, 0);
        SendDlgItemMessageW(d, IDC_MBR_MAN, EM_LIMITTEXT, 3, 0);

        HWND lv = GetDlgItem(d, IDC_MBR_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"№", L"Подпись", L"Величина", L"Кодировка", L"Значение"};
        const int widths[]    = {30, 120, 200, 100, 145};
        for (int i = 0; i < 5; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        mbusRecsFill(d, ctx, ctx->recs->empty() ? -1 : 0);
        return TRUE;
    }
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->idFrom == IDC_MBR_LIST && nm->code == NM_DBLCLK) {
            SendMessageW(d, WM_COMMAND, IDC_MBR_EDIT, 0);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_MBR_ADD) {
            MbusRecord r;
            const int sel = mbusRecsSelected(d);
            if (dlgMbusRecord(d, r)) {
                const size_t at = sel >= 0 ? size_t(sel + 1) : ctx->recs->size();
                ctx->recs->insert(at, r);
                mbusRecsFill(d, ctx, int(at));
            }
            return TRUE;
        }
        if (id == IDC_MBR_EDIT) {
            const int sel = mbusRecsSelected(d);
            if (sel < 0) return TRUE;
            MbusRecord r = ctx->recs->at(size_t(sel));
            if (dlgMbusRecord(d, r)) {
                ctx->recs->at(size_t(sel)) = r;
                mbusRecsFill(d, ctx, sel);
            }
            return TRUE;
        }
        if (id == IDC_MBR_DEL) {
            const int sel = mbusRecsSelected(d);
            if (sel < 0) return TRUE;
            if (askYesNo(d, fmt(L"Удалить запись № %d?", sel + 1))) {
                ctx->recs->remove(size_t(sel));
                mbusRecsFill(d, ctx, sel > 0 ? sel - 1 : 0);
            }
            return TRUE;
        }
        if (id == IDC_MBR_UP || id == IDC_MBR_DOWN) {
            const int sel = mbusRecsSelected(d);
            const int to = sel + (id == IDC_MBR_UP ? -1 : 1);
            if (sel < 0 || to < 0 || to >= int(ctx->recs->size())) return TRUE;
            std::swap(ctx->recs->at(size_t(sel)), ctx->recs->at(size_t(to)));
            mbusRecsFill(d, ctx, to);
            return TRUE;
        }
        if (id == IDC_MBR_TEMPLATE) {
            HMENU pm = CreatePopupMenu();
            const auto& names = mbusTemplateNames();
            for (size_t i = 0; i < names.size(); ++i)
                AppendMenuW(pm, MF_STRING, UINT_PTR(IDC_MBR_TPL_FIRST + int(i)), toW(names[i]).c_str());
            RECT rc;
            GetWindowRect(GetDlgItem(d, IDC_MBR_TEMPLATE), &rc);
            const int cmd = TrackPopupMenu(pm, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_BOTTOMALIGN,
                                           rc.left, rc.top, 0, d, nullptr);
            DestroyMenu(pm);
            if (cmd < IDC_MBR_TPL_FIRST) return TRUE;
            if (!ctx->recs->empty() &&
                !askYesNo(d, L"Шаблон заменит все записи прибора. Продолжить?"))
                return TRUE;
            MbusIdent tmp = *ctx->ident;
            mbusApplyTemplate(cmd - IDC_MBR_TPL_FIRST, tmp, *ctx->recs);
            cbSelectData(d, IDC_MBR_MEDIUM, tmp.medium);
            mbusRecsFill(d, ctx, 0);
            return TRUE;
        }
        if (id == IDOK) {
            MbusIdent& idn = *ctx->ident;
            const long long num = getNum(d, IDC_MBR_ID, 0);
            if (num < 0 || num > 99999999) {
                messageError(d, L"Заводской номер — до восьми цифр.");
                return TRUE;
            }
            const std::string man = toU8(getText(d, IDC_MBR_MAN));
            const bool secondary = getCheck(d, IDC_MBR_SECONDARY);
            if (!man.empty() && !mbus::manValid(man)) {
                messageError(d, L"Изготовитель — три латинские буквы A…Z.");
                return TRUE;
            }
            if (man.empty() && !secondary) {
                messageError(d, L"Изготовитель пустым бывает только у мастера с вторичным адресом "
                                L"(«любой»). Эмулируемому прибору нужны три буквы.");
                return TRUE;
            }
            const long long ver = getNum(d, IDC_MBR_VER, 1);
            if (ver < 0 || ver > 255) { messageError(d, L"Версия — 0…255."); return TRUE; }
            const long long stv = parseNum(L"0x" + getText(d, IDC_MBR_STATUS), -1);
            if (stv < 0 || stv > 255) {
                messageError(d, L"Состояние — байт шестнадцатерично, 00…FF.");
                return TRUE;
            }
            idn.id = uint32_t(num);
            idn.man = man;
            idn.version = uint8_t(ver);
            idn.status = uint8_t(stv);
            idn.medium = uint8_t(cbSelData(d, IDC_MBR_MEDIUM, 0x04));
            idn.secondary = secondary;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default: break;
    }
    return FALSE;
}

bool dlgMbusRecords(HWND parent, SlaveDevice& dev) {
    // Правим копию: отказ в диалоге не должен оставить половину правок.
    MbusRecordTable recs;
    MbusIdent ident;
    {
        std::lock_guard g(dev.mtx);
        recs = dev.mbusRecords;
        ident = dev.mbus;
    }
    MbusRecsCtx ctx{&recs, &ident};
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_MBUSRECS), parent,
                        mbusRecsProc, LPARAM(&ctx)) != IDOK)
        return false;
    {
        std::lock_guard g(dev.mtx);
        dev.mbusRecords = recs;
        dev.mbus.id = ident.id;
        dev.mbus.man = ident.man;
        dev.mbus.version = ident.version;
        dev.mbus.medium = ident.medium;
        dev.mbus.status = ident.status;
        dev.mbus.secondary = ident.secondary;
        ++dev.defineSeq;
    }
    return true;
}


// ===========================================================================
//                       BACnet: параметры канала
// ===========================================================================
static const FieldHint kBacParamHints[] = {
    {IDC_BACP_BCAST, L"Куда слать Who-Is и I-Am. 255.255.255.255 уходит только в одну сеть — ту,\n"
                     L"что Windows считает основной; адрес вида 192.168.1.255 точнее. Для проверки\n"
                     L"на одном компьютере годится 127.0.0.1."},
    {IDC_BACP_BPORT, L"Порт, на который идут широковещательные посылки. Обычно 47808 — весь сегмент\n"
                     L"BACnet/IP сидит на одном порту. Другой нужен, когда прибор и клиент запущены\n"
                     L"на одной машине и портами пришлось разойтись."},
    {IDC_BACP_POLL, L"Как часто опрашивать объекты приборов. При включённой подписке COV изменения\n"
                    L"приходят сами, и опрос можно сделать редким."},
    {IDC_BACP_COV, L"Подписаться на изменения (SubscribeCOV): прибор сам шлёт новое значение, как\n"
                   L"только оно изменилось больше, чем на шаг COV."},
    {IDC_BACP_LIFE, L"На сколько секунд оформляется подписка. Программа продлевает её на середине\n"
                    L"срока, поэтому разрыва не будет."},
    {IDC_BACP_PROCESS, L"Номер процесса подписчика. Нужен, чтобы две программы на одном приборе не\n"
                       L"отменяли подписки друг друга."},
};

struct BacParamCtx {
    LinkConfig* cfg;
    Role role;
};

static void bacParamNote(HWND d, BacParamCtx* ctx) {
    setText(d, IDC_BACP_NOTE,
            ctx->role == ROLE_MASTER
                ? L"Опрос: программа ищет приборы по Who-Is, читает список объектов и опрашивает их."
                : L"Эмуляция: программа отвечает на Who-Is, чтение и запись. Опрос и подписка\n"
                  L"относятся только к роли мастера.");
    const bool master = ctx->role == ROLE_MASTER;
    for (int id : {IDC_BACP_POLL, IDC_BACP_COV, IDC_BACP_LIFE, IDC_BACP_PROCESS})
        EnableWindow(GetDlgItem(d, id), master);
    if (master) {
        const bool cov = getCheck(d, IDC_BACP_COV);
        EnableWindow(GetDlgItem(d, IDC_BACP_LIFE), cov);
        EnableWindow(GetDlgItem(d, IDC_BACP_PROCESS), cov);
    }
}

static INT_PTR CALLBACK bacParamProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<BacParamCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<BacParamCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kBacParamHints);
        const BacnetConfig& c = ctx->cfg->bacnet;
        setText(d, IDC_BACP_BCAST, toW(c.broadcast));
        setNum(d, IDC_BACP_BPORT, c.broadcastPort);
        setNum(d, IDC_BACP_POLL, c.pollMs);
        setCheck(d, IDC_BACP_COV, c.useCov);
        setNum(d, IDC_BACP_LIFE, c.covLifetimeS);
        setNum(d, IDC_BACP_PROCESS, c.covProcessId);
        bacParamNote(d, ctx);
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDC_BACP_COV) { bacParamNote(d, ctx); return TRUE; }
        if (LOWORD(w) == IDOK) {
            const std::wstring bc = getText(d, IDC_BACP_BCAST);
            uint32_t ip = 0;
            if (!parseIpv4(toU8(bc), ip)) {
                messageError(d, L"Широковещательный адрес пишется четырьмя числами: "
                                L"например 192.168.1.255 или 255.255.255.255.");
                return TRUE;
            }
            const long long bport = getNum(d, IDC_BACP_BPORT, bac::DEFAULT_PORT);
            if (bport < 1 || bport > 65535) {
                messageError(d, L"Порт — от 1 до 65535.");
                return TRUE;
            }
            BacnetConfig& c = ctx->cfg->bacnet;
            c.broadcast = toU8(bc);
            c.broadcastPort = uint16_t(bport);
            c.pollMs = uint32_t(getNum(d, IDC_BACP_POLL, 5000));
            if (c.pollMs < 100) c.pollMs = 100;
            c.useCov = getCheck(d, IDC_BACP_COV);
            c.covLifetimeS = uint32_t(getNum(d, IDC_BACP_LIFE, 300));
            if (c.covLifetimeS < 10) c.covLifetimeS = 10;
            c.covProcessId = uint32_t(getNum(d, IDC_BACP_PROCESS, 1));
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgBacnetParams(HWND parent, LinkConfig& cfg, Role role) {
    BacParamCtx ctx{&cfg, role};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_BACPARAM), parent,
                           bacParamProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                         BACnet: прибор (объект Device)
// ===========================================================================
static const FieldHint kBacDevHints[] = {
    {IDC_BAD_INST, L"Номер объекта Device — адрес прибора в сети BACnet, 0…4194302. В одной сети\n"
                   L"он должен быть уникальным: по нему прибор и находят (Who-Is)."},
    {IDC_BAD_VENDOR, L"Название изготовителя, которое прибор сообщает о себе."},
    {IDC_BAD_VENDORID, L"Код изготовителя из реестра BACnet. У своей разработки обычно 0."},
    {IDC_BAD_IP, L"Только для опроса: где искать прибор. Если оставить пустым, программа найдёт его\n"
                 L"сама — спросит Who-Is по номеру и запомнит ответивший адрес."},
    {IDC_BAD_NET, L"Номер сети, если прибор стоит за маршрутизатором BACnet; 0 — прибор в нашей сети."},
    {IDC_BAD_MAC, L"Адрес прибора внутри чужой сети, шестнадцатеричными цифрами (из его I-Am)."},
    {IDC_BAD_READOBJS, L"Перечитать у прибора список объектов при следующем обходе: имена, единицы и\n"
                       L"подписи состояний берутся у него же."},
};

// Шестнадцатеричная цифра: адрес прибора за маршрутизатором задаётся ими.
static int bacHexDigit(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

struct BacDevCtx {
    BacDeviceInfo* info;
    Role role;
};

static INT_PTR CALLBACK bacDevProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<BacDevCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<BacDevCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kBacDevHints);
        const BacDeviceInfo& i = *ctx->info;
        setNum(d, IDC_BAD_INST, i.instance);
        setText(d, IDC_BAD_VENDOR, toW(i.vendorName));
        setNum(d, IDC_BAD_VENDORID, i.vendorId);
        setText(d, IDC_BAD_MODEL, toW(i.modelName));
        setText(d, IDC_BAD_DESCR, toW(i.description));
        setText(d, IDC_BAD_IP, toW(i.ip));
        setNum(d, IDC_BAD_PORT, i.port ? i.port : bac::DEFAULT_PORT);
        setNum(d, IDC_BAD_NET, i.net);
        {
            std::wstring mac;
            for (uint8_t b : i.mac) mac += fmt(L"%02X", unsigned(b));
            setText(d, IDC_BAD_MAC, mac);
        }
        setCheck(d, IDC_BAD_READOBJS, i.readObjects);
        {
            const bool master = ctx->role == ROLE_MASTER;
            for (int id : {IDC_BAD_IP, IDC_BAD_PORT, IDC_BAD_NET, IDC_BAD_MAC, IDC_BAD_READOBJS})
                EnableWindow(GetDlgItem(d, id), master);
            setText(d, IDC_BAD_NOTE,
                    master ? L"Адрес можно не задавать: прибор найдётся по Who-Is и адрес запомнится сам."
                           : L"Эмуляция: адрес прибора — это адрес самого канала, и задавать его здесь не нужно.");
        }
        return TRUE;
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            const long long inst = getNum(d, IDC_BAD_INST, 1);
            if (inst < 0 || inst >= (long long)bac::INSTANCE_MAX) {
                messageError(d, L"Номер прибора — от 0 до 4194302.");
                return TRUE;
            }
            const std::wstring ip = getText(d, IDC_BAD_IP);
            uint32_t tmp = 0;
            if (!ip.empty() && !parseIpv4(toU8(ip), tmp)) {
                messageError(d, L"Адрес прибора пишется четырьмя числами: например 192.168.1.50. "
                                L"Пустое поле означает «найти по Who-Is».");
                return TRUE;
            }
            BacDeviceInfo& i = *ctx->info;
            i.instance   = uint32_t(inst);
            i.vendorName = toU8(getText(d, IDC_BAD_VENDOR));
            i.vendorId   = uint16_t(getNum(d, IDC_BAD_VENDORID, 0));
            i.modelName  = toU8(getText(d, IDC_BAD_MODEL));
            i.description = toU8(getText(d, IDC_BAD_DESCR));
            i.ip         = toU8(ip);
            i.port       = uint16_t(getNum(d, IDC_BAD_PORT, bac::DEFAULT_PORT));
            i.net        = uint16_t(getNum(d, IDC_BAD_NET, 0));
            i.mac.clear();
            {
                const std::wstring hx = getText(d, IDC_BAD_MAC);
                for (size_t k = 0; k + 1 < hx.size() && i.mac.size() < 8; k += 2) {
                    const int a = bacHexDigit(hx[k]), b = bacHexDigit(hx[k + 1]);
                    if (a < 0 || b < 0) break;
                    i.mac.push_back(uint8_t((a << 4) | b));
                }
            }
            i.readObjects = getCheck(d, IDC_BAD_READOBJS);
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgBacDevice(HWND parent, BacDeviceInfo& info, Role role) {
    BacDevCtx ctx{&info, role};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_BACDEV), parent,
                           bacDevProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                            BACnet: один объект
// ===========================================================================
static const FieldHint kBacObjHints[] = {
    {IDC_BAJ_TYPE, L"Тип объекта. Вход (AI, BI, MSI) — то, что прибор измеряет; выход (AO, BO, MSO) —\n"
                   L"то, чем он управляет; значение (AV, BV, MSV) — уставка или расчётная величина."},
    {IDC_BAJ_INST, L"Номер объекта в приборе. Пара «тип + номер» должна быть уникальной."},
    {IDC_BAJ_NAME, L"Имя объекта (objectName). В приборе оно должно быть уникальным — по нему объект\n"
                   L"и узнают в системе диспетчеризации."},
    {IDC_BAJ_UNITS, L"Единицы измерения аналогового объекта: их читает клиент и показывает рядом\n"
                    L"со значением."},
    {IDC_BAJ_COV, L"Насколько должно измениться значение, чтобы уйти уведомление подписчику (COV).\n"
                  L"Ноль — уведомлять о любом изменении."},
    {IDC_BAJ_CMD, L"Командуемый объект: запись идёт в массив приоритетов 1…16, и действует тот,\n"
                  L"кто записал с более высоким приоритетом. У выходов (AO, BO, MSO) так всегда."},
    {IDC_BAJ_WRITE, L"Принимать WriteProperty в present-value. У входов запись возможна только\n"
                    L"при снятом «вне работы» — таково правило стандарта."},
    {IDC_BAJ_OOS, L"Вне работы: объект отвязан от датчика, значение держится своё и правится\n"
                  L"записью. Так проверяют реакцию системы на нужное значение."},
    {IDC_BAJ_STATES, L"Сколько состояний у многопозиционного объекта: значение 1…N."},
    {IDC_BAJ_STATETEXT, L"Подписи состояний через точку с запятой: «Авто;Ручной;Стоп»."},
    {IDC_BAJ_DEFAULT, L"Значение, которое действует, когда все приоритеты отпущены."},
    {IDC_BAJ_BIND, L"Брать значение из таблицы Modbus этого же устройства: одно устройство видно\n"
                   L"сразу по обоим протоколам, и получается шлюз Modbus ↔ BACnet."},
};

struct BacObjCtx {
    BacObject* o;
    bool isNew;
};

static std::vector<std::pair<std::wstring, int>> bacTypeList() {
    std::vector<std::pair<std::wstring, int>> v;
    for (uint16_t t : {bac::OT_ANALOG_INPUT, bac::OT_ANALOG_OUTPUT, bac::OT_ANALOG_VALUE,
                       bac::OT_BINARY_INPUT, bac::OT_BINARY_OUTPUT, bac::OT_BINARY_VALUE,
                       bac::OT_MULTISTATE_INPUT, bac::OT_MULTISTATE_OUTPUT,
                       bac::OT_MULTISTATE_VALUE})
        v.push_back({toW(bacTypeText(t)), int(t)});
    return v;
}

static std::vector<std::pair<std::wstring, int>> bacUnitList() {
    std::vector<std::pair<std::wstring, int>> v;
    for (const bac::UnitInfo& u : bac::unitList())
        v.push_back({fmt(L"%u — ", unsigned(u.id)) + toW(u.text), int(u.id)});
    return v;
}

static void bacObjEnable(HWND d) {
    const uint16_t t = uint16_t(cbSelData(d, IDC_BAJ_TYPE, bac::OT_ANALOG_VALUE));
    const bool analog = bacIsAnalog(t), binary = bacIsBinary(t), multi = bacIsMultistate(t);
    const bool outp = bacIsOutput(t), inp = bacIsInput(t);
    EnableWindow(GetDlgItem(d, IDC_BAJ_UNITS), analog);
    EnableWindow(GetDlgItem(d, IDC_BAJ_COV), analog);
    EnableWindow(GetDlgItem(d, IDC_BAJ_ACTIVE), binary);
    EnableWindow(GetDlgItem(d, IDC_BAJ_INACTIVE), binary);
    EnableWindow(GetDlgItem(d, IDC_BAJ_STATES), multi);
    EnableWindow(GetDlgItem(d, IDC_BAJ_STATETEXT), multi);
    // У выходов массив приоритетов есть всегда, у входов его нет вовсе —
    // выбирать можно только у значений (AV, BV, MSV).
    EnableWindow(GetDlgItem(d, IDC_BAJ_CMD), !outp && !inp);
    if (outp) setCheck(d, IDC_BAJ_CMD, true);
    if (inp)  setCheck(d, IDC_BAJ_CMD, false);
    const bool bind = getCheck(d, IDC_BAJ_BIND);
    for (int id : {IDC_BAJ_TABLE, IDC_BAJ_ADDR, IDC_BAJ_FORMAT, IDC_BAJ_ORDER,
                   IDC_BAJ_SCALE, IDC_BAJ_OFFSET})
        EnableWindow(GetDlgItem(d, id), bind);
    // Своё значение живёт, только пока привязки нет: иначе его берут из таблицы.
    EnableWindow(GetDlgItem(d, IDC_BAJ_VALUE), !bind);
    setText(d, IDC_BAJ_HINT, bind ? L"значение — из таблицы" : L"");
}

static INT_PTR CALLBACK bacObjProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<BacObjCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<BacObjCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kBacObjHints);
        const BacObject& o = *ctx->o;
        cbFillData(d, IDC_BAJ_TYPE, bacTypeList(), int(o.type));
        setNum(d, IDC_BAJ_INST, o.instance);
        setText(d, IDC_BAJ_NAME, toW(o.name));
        setText(d, IDC_BAJ_DESCR, toW(o.description));
        cbFillData(d, IDC_BAJ_UNITS, bacUnitList(), int(o.units));
        setText(d, IDC_BAJ_COV, fmt(L"%g", double(o.covIncrement)));
        setCheck(d, IDC_BAJ_CMD, o.commandable);
        setCheck(d, IDC_BAJ_WRITE, o.acceptWrite);
        setCheck(d, IDC_BAJ_OOS, o.outOfService);
        setText(d, IDC_BAJ_ACTIVE, toW(o.activeText));
        setText(d, IDC_BAJ_INACTIVE, toW(o.inactiveText));
        setNum(d, IDC_BAJ_STATES, o.states);
        {
            std::wstring st;
            for (size_t i = 0; i < o.stateText.size(); ++i) {
                if (i) st += L";";
                st += toW(o.stateText[i]);
            }
            setText(d, IDC_BAJ_STATETEXT, st);
        }
        setText(d, IDC_BAJ_DEFAULT, fmt(L"%g", o.relinquishDefault));
        setText(d, IDC_BAJ_VALUE, fmt(L"%g", o.value));
        setCheck(d, IDC_BAJ_BIND, o.bind.enabled);
        cbFill(d, IDC_BAJ_TABLE, tableList(), int(o.bind.table));
        setNum(d, IDC_BAJ_ADDR, o.bind.address);
        cbFill(d, IDC_BAJ_FORMAT, formatList(), int(o.bind.format));
        cbFill(d, IDC_BAJ_ORDER, orderList(), int(o.bind.order));
        setText(d, IDC_BAJ_SCALE, fmt(L"%g", o.bind.scale));
        setText(d, IDC_BAJ_OFFSET, fmt(L"%g", o.bind.offset));
        bacObjEnable(d);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_BAJ_BIND || (HIWORD(w) == CBN_SELCHANGE && id == IDC_BAJ_TYPE)) {
            bacObjEnable(d);
            return TRUE;
        }
        if (id == IDOK) {
            BacObject o = *ctx->o;
            o.type = uint16_t(cbSelData(d, IDC_BAJ_TYPE, bac::OT_ANALOG_VALUE));
            const long long inst = getNum(d, IDC_BAJ_INST, 0);
            if (inst < 0 || inst >= (long long)bac::INSTANCE_MAX) {
                messageError(d, L"Номер объекта — от 0 до 4194302.");
                return TRUE;
            }
            o.instance = uint32_t(inst);
            o.name = toU8(getText(d, IDC_BAJ_NAME));
            o.description = toU8(getText(d, IDC_BAJ_DESCR));
            o.units = bacIsAnalog(o.type) ? uint16_t(cbSelData(d, IDC_BAJ_UNITS, bac::UNITS_NONE))
                                          : uint16_t(bac::UNITS_NONE);
            o.covIncrement = float(parseNum(getText(d, IDC_BAJ_COV), 0));
            o.commandable = getCheck(d, IDC_BAJ_CMD);
            o.acceptWrite = getCheck(d, IDC_BAJ_WRITE);
            o.outOfService = getCheck(d, IDC_BAJ_OOS);
            o.activeText = toU8(getText(d, IDC_BAJ_ACTIVE));
            o.inactiveText = toU8(getText(d, IDC_BAJ_INACTIVE));
            o.states = uint32_t(getNum(d, IDC_BAJ_STATES, 3));
            o.stateText.clear();
            if (bacIsMultistate(o.type)) {
                const std::wstring st = getText(d, IDC_BAJ_STATETEXT);
                std::wstring cur;
                for (wchar_t ch : st) {
                    if (ch == L';') { o.stateText.push_back(toU8(cur)); cur.clear(); }
                    else cur += ch;
                }
                if (!cur.empty()) o.stateText.push_back(toU8(cur));
            }
            o.relinquishDefault = parseNum(getText(d, IDC_BAJ_DEFAULT), 0);
            o.value = parseNum(getText(d, IDC_BAJ_VALUE), o.relinquishDefault);
            o.bind.enabled = getCheck(d, IDC_BAJ_BIND);
            o.bind.table = Table(cbSel(d, IDC_BAJ_TABLE));
            o.bind.address = uint16_t(getNum(d, IDC_BAJ_ADDR, 0));
            o.bind.format = Format(cbSel(d, IDC_BAJ_FORMAT));
            o.bind.order = ByteOrder(cbSel(d, IDC_BAJ_ORDER));
            o.bind.scale = parseNum(getText(d, IDC_BAJ_SCALE), 1.0);
            o.bind.offset = parseNum(getText(d, IDC_BAJ_OFFSET), 0.0);
            if (o.bind.scale == 0.0) o.bind.scale = 1.0;
            if (o.name.empty()) o.name = toU8(toW(bac::objIdText(bac::objId(o.type, o.instance))));
            *ctx->o = o;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgBacObject(HWND parent, BacObject& o, bool isNew) {
    BacObjCtx ctx{&o, isNew};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_BACOBJ), parent,
                           bacObjProc, LPARAM(&ctx)) == IDOK;
}

// ===========================================================================
//                       BACnet: объекты устройства
// ===========================================================================
struct BacObjsCtx {
    BacObjectTable* objs;
    BacDeviceInfo*  info;
    Role role;
};

static int bacObjsSelected(HWND d) {
    return ListView_GetNextItem(GetDlgItem(d, IDC_BAO_LIST), -1, LVNI_SELECTED);
}

static void bacObjsFill(HWND d, BacObjsCtx* ctx, int select) {
    HWND lv = GetDlgItem(d, IDC_BAO_LIST);
    ListView_DeleteAllItems(lv);
    for (size_t i = 0; i < ctx->objs->size(); ++i) {
        const BacObject& o = ctx->objs->at(i);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring id = toW(bac::objIdText(bac::objId(o.type, o.instance)));
        it.pszText = const_cast<wchar_t*>(id.c_str());
        ListView_InsertItem(lv, &it);
        std::wstring name = toW(o.name);
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(name.c_str()));
        std::wstring units = bacIsAnalog(o.type) ? toW(bacUnitsText(o.units)) : L"";
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(units.c_str()));
        std::wstring kind;
        if (bacIsCommandable(o)) kind = L"командуемый";
        if (o.outOfService) kind += kind.empty() ? L"вне работы" : L", вне работы";
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(kind.c_str()));
        std::wstring bind = o.bind.enabled
                                ? fmt(L"%s %u", toW(tableName(o.bind.table)).c_str(),
                                      unsigned(o.bind.address))
                                : L"своё значение";
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(bind.c_str()));
        std::wstring val = toW(bacValueText(o, o.bind.enabled ? o.value : bacResolved(o)));
        ListView_SetItemText(lv, int(i), 5, const_cast<wchar_t*>(val.c_str()));
    }
    if (select >= 0 && select < int(ctx->objs->size()))
        ListView_SetItemState(lv, select, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
    setText(d, IDC_BAO_NOTE,
            fmt(L"Прибор %u, объектов %u. Имя каждого объекта должно быть уникальным.",
                unsigned(ctx->info->instance), unsigned(ctx->objs->size())));
}

static INT_PTR CALLBACK bacObjsProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<BacObjsCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<BacObjsCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        HWND lv = GetDlgItem(d, IDC_BAO_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"Объект", L"Имя", L"Единицы", L"Свойства", L"Привязка",
                                 L"Значение"};
        const int widths[]    = {60, 120, 60, 80, 90, 80};
        for (int i = 0; i < 6; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        bacObjsFill(d, ctx, ctx->objs->empty() ? -1 : 0);
        return TRUE;
    }
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->idFrom == IDC_BAO_LIST && nm->code == NM_DBLCLK) {
            SendMessageW(d, WM_COMMAND, IDC_BAO_EDIT, 0);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_BAO_DEVICE) {
            dlgBacDevice(d, *ctx->info, ctx->role);
            bacObjsFill(d, ctx, bacObjsSelected(d));
            return TRUE;
        }
        if (id == IDC_BAO_TPL) {
            // Готовые наборы: прибор заводится в два щелчка, а дальше правится.
            HMENU menu = CreatePopupMenu();
            const auto& names = bacTemplateNames();
            for (size_t i = 0; i < names.size(); ++i)
                AppendMenuW(menu, MF_STRING, UINT_PTR(1000 + i), toW(names[i]).c_str());
            RECT rc{};
            GetWindowRect(GetDlgItem(d, IDC_BAO_TPL), &rc);
            const int cmd = int(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTBUTTON,
                                               rc.left, rc.bottom, 0, d, nullptr));
            DestroyMenu(menu);
            if (cmd >= 1000) {
                if (!ctx->objs->empty() &&
                    !askYesNo(d, L"Шаблон заменит список объектов целиком. Продолжить?"))
                    return TRUE;
                bacApplyTemplate(cmd - 1000, *ctx->objs);
                bacObjsFill(d, ctx, ctx->objs->empty() ? -1 : 0);
            }
            return TRUE;
        }
        if (id == IDC_BAO_ADD) {
            BacObject o;
            o.instance = ctx->objs->nextInstance(o.type);
            o.name = toU8(toW(bac::objIdText(bac::objId(o.type, o.instance))));
            const int sel = bacObjsSelected(d);
            if (dlgBacObject(d, o, true)) {
                const std::string err = bacObjectCheck(*ctx->objs, o, -1);
                if (!err.empty()) { messageError(d, toW(err)); return TRUE; }
                const size_t at = sel >= 0 ? size_t(sel + 1) : ctx->objs->size();
                ctx->objs->insert(at, o);
                bacObjsFill(d, ctx, int(at));
            }
            return TRUE;
        }
        if (id == IDC_BAO_EDIT) {
            const int sel = bacObjsSelected(d);
            if (sel < 0) return TRUE;
            BacObject o = ctx->objs->at(size_t(sel));
            if (dlgBacObject(d, o, false)) {
                const std::string err = bacObjectCheck(*ctx->objs, o, sel);
                if (!err.empty()) { messageError(d, toW(err)); return TRUE; }
                ctx->objs->at(size_t(sel)) = o;
                bacObjsFill(d, ctx, sel);
            }
            return TRUE;
        }
        if (id == IDC_BAO_DEL) {
            const int sel = bacObjsSelected(d);
            if (sel < 0) return TRUE;
            const BacObject& o = ctx->objs->at(size_t(sel));
            if (askYesNo(d, L"Удалить объект «" + toW(o.name) + L"»?")) {
                ctx->objs->remove(size_t(sel));
                bacObjsFill(d, ctx, sel > 0 ? sel - 1 : 0);
            }
            return TRUE;
        }
        if (id == IDC_BAO_UP || id == IDC_BAO_DOWN) {
            const int sel = bacObjsSelected(d);
            if (sel < 0) return TRUE;
            const int to = (id == IDC_BAO_UP) ? sel - 1 : sel + 1;
            if (to < 0 || to >= int(ctx->objs->size())) return TRUE;
            std::swap(ctx->objs->all()[size_t(sel)], ctx->objs->all()[size_t(to)]);
            bacObjsFill(d, ctx, to);
            return TRUE;
        }
        if (id == IDOK) { EndDialog(d, IDOK); return TRUE; }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgBacObjects(HWND parent, SlaveDevice& dev, Role role) {
    // Правим копию: отказ в диалоге не должен оставить половину правок.
    BacObjectTable objs;
    BacDeviceInfo info;
    {
        std::lock_guard g(dev.mtx);
        objs = dev.bacObjects;
        info = dev.bacnet;
    }
    BacObjsCtx ctx{&objs, &info, role};
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_BACOBJS), parent,
                        bacObjsProc, LPARAM(&ctx)) != IDOK)
        return false;
    {
        std::lock_guard g(dev.mtx);
        dev.bacObjects = objs;
        dev.bacnet = info;
        ++dev.defineSeq;
    }
    return true;
}


// ===========================================================================
//                    BACnet: поиск приборов (Who-Is)
// ===========================================================================
// Поиск ведёт сессия клиента в своём потоке: шлёт Who-Is и несколько секунд
// слушает ответы I-Am. Диалог только просит начать и показывает ход; найденные
// приборы добавляются устройствами канала вместе со своим адресом, так что
// опрос начинается сразу, без ручной настройки.
struct BacScanCtx {
    int linkId;
    std::vector<BacFound> shown;
};

static constexpr UINT_PTR kBacScanTimer = 3;

static std::wstring bacFoundAddr(const BacFound& f) {
    std::wstring s = fmt(L"%u.%u.%u.%u:%u", unsigned(f.ip >> 24), unsigned((f.ip >> 16) & 0xFF),
                         unsigned((f.ip >> 8) & 0xFF), unsigned(f.ip & 0xFF), unsigned(f.port));
    if (f.net) {
        s += fmt(L", сеть %u, ", unsigned(f.net));
        for (uint8_t b : f.mac) s += fmt(L"%02X", unsigned(b));
    }
    return s;
}

static void bacScanRefresh(HWND d, BacScanCtx* ctx) {
    Engine::BacScanSnapshot s;
    App& a = App::get();
    if (!a.engine || !a.engine->bacScanSnapshot(ctx->linkId, s)) {
        setText(d, IDC_BAS_PROGRESS, L"Канал остановлен");
        EnableWindow(GetDlgItem(d, IDC_BAS_START), FALSE);
        EnableWindow(GetDlgItem(d, IDC_BAS_STOP), FALSE);
        return;
    }
    setText(d, IDC_BAS_PROGRESS, toW(s.progress));
    EnableWindow(GetDlgItem(d, IDC_BAS_START), !s.running);
    EnableWindow(GetDlgItem(d, IDC_BAS_STOP), s.running);
    EnableWindow(GetDlgItem(d, IDC_BAS_LOW), !s.running);
    EnableWindow(GetDlgItem(d, IDC_BAS_HIGH), !s.running);

    HWND lv = GetDlgItem(d, IDC_BAS_LIST);
    for (size_t i = ctx->shown.size(); i < s.found.size(); ++i) {
        const BacFound& f = s.found[i];
        ctx->shown.push_back(f);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring num = fmt(L"%u", unsigned(f.instance));
        it.pszText = const_cast<wchar_t*>(num.c_str());
        ListView_InsertItem(lv, &it);
        ListView_SetCheckState(lv, int(i), TRUE);
        std::wstring addr = bacFoundAddr(f);
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(addr.c_str()));
        std::wstring vendor = fmt(L"%u", unsigned(f.vendor));
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(vendor.c_str()));
        std::wstring apdu = fmt(L"%u", unsigned(f.maxApdu));
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(apdu.c_str()));
        const wchar_t* seg = f.segmentation == 0   ? L"в обе стороны"
                             : f.segmentation == 1 ? L"только передача"
                             : f.segmentation == 2 ? L"только приём" : L"нет";
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(seg));
    }
    EnableWindow(GetDlgItem(d, IDC_BAS_ADD), !ctx->shown.empty() && !s.running);
}

static INT_PTR CALLBACK bacScanProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<BacScanCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    App& a = App::get();
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<BacScanCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        setNum(d, IDC_BAS_LOW, 0);
        setNum(d, IDC_BAS_HIGH, bac::INSTANCE_MAX - 1);
        HWND lv = GetDlgItem(d, IDC_BAS_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"Номер прибора", L"Адрес", L"Изгот.", L"APDU", L"Сегментация"};
        const int widths[]    = {90, 170, 50, 50, 100};
        for (int i = 0; i < 5; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        bacScanRefresh(d, ctx);
        SetTimer(d, kBacScanTimer, 500, nullptr);
        return TRUE;
    }
    case WM_TIMER:
        if (w == kBacScanTimer) bacScanRefresh(d, ctx);
        return TRUE;
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_BAS_START) {
            const long long low = getNum(d, IDC_BAS_LOW, 0);
            const long long high = getNum(d, IDC_BAS_HIGH, bac::INSTANCE_MAX - 1);
            if (low < 0 || high < low || high >= (long long)bac::INSTANCE_MAX) {
                messageError(d, L"Номера приборов — от 0 до 4194302, и «до» не меньше «от».");
                return TRUE;
            }
            std::string err;
            if (!a.engine || !a.engine->bacScanStart(ctx->linkId, uint32_t(low), uint32_t(high), err))
                messageError(d, toW(err));
            bacScanRefresh(d, ctx);
            return TRUE;
        }
        if (id == IDC_BAS_STOP) {
            if (a.engine) a.engine->bacScanCancel(ctx->linkId);
            return TRUE;
        }
        if (id == IDC_BAS_ADD) {
            HWND lv = GetDlgItem(d, IDC_BAS_LIST);
            int added = 0;
            {
                Project::Edit edit(a.proj);
                for (size_t i = 0; i < ctx->shown.size(); ++i) {
                    if (!ListView_GetCheckState(lv, int(i))) continue;
                    const BacFound& f = ctx->shown[i];
                    a.proj.addDefaultDevice(ctx->linkId);
                    SlaveDevice* dev = a.proj.devices.back().get();
                    char nm[64];
                    std::snprintf(nm, sizeof(nm), "Прибор BACnet %u", unsigned(f.instance));
                    dev->name = nm;
                    dev->bacnet.instance = f.instance;
                    char ip[32];
                    std::snprintf(ip, sizeof(ip), "%u.%u.%u.%u", unsigned(f.ip >> 24),
                                  unsigned((f.ip >> 16) & 0xFF), unsigned((f.ip >> 8) & 0xFF),
                                  unsigned(f.ip & 0xFF));
                    dev->bacnet.ip = ip;
                    dev->bacnet.port = f.port;
                    dev->bacnet.net = f.net;
                    dev->bacnet.mac = f.mac;
                    dev->bacnet.vendorId = uint16_t(f.vendor);
                    dev->bacnet.maxApdu = f.maxApdu < 50 ? 50 : f.maxApdu;
                    // Список объектов прибор расскажет сам при первом обходе.
                    dev->bacnet.readObjects = true;
                    ++added;
                }
            }
            if (added) {
                a.proj.dirty = true;
                treeRebuild();
                messageInfo(d, fmt(L"Добавлено приборов: %d. Их объекты появятся после первого "
                                   L"обхода — программа прочитает список у самого прибора.", added));
            }
            return TRUE;
        }
        if (id == IDCANCEL) {
            if (a.engine) a.engine->bacScanCancel(ctx->linkId);
            KillTimer(d, kBacScanTimer);
            EndDialog(d, IDCANCEL);
            return TRUE;
        }
        break;
    }
    case WM_DESTROY:
        KillTimer(d, kBacScanTimer);
        break;
    default:
        break;
    }
    return FALSE;
}

void dlgBacScan(HWND parent, int linkId) {
    BacScanCtx ctx{linkId, {}};
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_BACSCAN), parent,
                    bacScanProc, LPARAM(&ctx));
}

// ===========================================================================
//                            EtherNet/IP
// ===========================================================================
// Строение окон такое же, как у BACnet: параметры канала, прибор, список
// сборок, одна точка, список точек и поиск приборов. Правится копия — отказ в
// диалоге не должен оставить половину правок.

static const FieldHint kEipParamHints[] = {
    {IDC_EIP_POLL, L"Как часто сканер обходит все точки приборов канала."},
    {IDC_EIP_PACK, L"Несколько запросов уходят одним обменом (Multiple_Service_Packet). Не все\n"
                   L"приборы это умеют; при отказе программа сама перейдёт на одиночные запросы."},
    {IDC_EIP_ROUTE, L"Обёртка Unconnected_Send с маршрутом «объединительная плата, слот». Нужна,\n"
                    L"когда за Ethernet-модулем стоит процессор ControlLogix; слот задаётся у прибора."},
    {IDC_EIP_UDPID, L"Адаптер отвечает на ListIdentity ещё и по UDP того же номера порта — так его\n"
                    L"находят сканеры в сети. Если порт уже занят, ответов по UDP просто не будет."},
    {IDC_EIP_INACT, L"Через сколько секунд молчания адаптер закрывает соединение; 0 — не закрывать."},
    {IDC_EIP_BCAST, L"Куда слать ListIdentity при поиске приборов: 255.255.255.255, адрес вида\n"
                    L"192.168.1.255 или адрес одного прибора."},
};

struct EipParamCtx {
    LinkConfig* cfg;
    Role role;
};

static void eipParamEnable(HWND d, EipParamCtx* ctx) {
    const bool master = ctx->role == ROLE_MASTER;
    for (int id : {IDC_EIP_POLL, IDC_EIP_PACK, IDC_EIP_ROUTE, IDC_EIP_BCAST})
        EnableWindow(GetDlgItem(d, id), master);
    EnableWindow(GetDlgItem(d, IDC_EIP_MAXPACK), master && getCheck(d, IDC_EIP_PACK));
    EnableWindow(GetDlgItem(d, IDC_EIP_UDPID), !master);
    setText(d, IDC_EIP_NOTE,
            master ? L"Сканер: подключается к адаптеру и опрашивает его точки."
                   : L"Адаптер: слушает порт 44818 и отвечает на явные запросы.");
}

static INT_PTR CALLBACK eipParamProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<EipParamCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<EipParamCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kEipParamHints);
        const EipConfig& e = ctx->cfg->eip;
        setNum(d, IDC_EIP_POLL, e.pollMs);
        setCheck(d, IDC_EIP_PACK, e.packRequests);
        setNum(d, IDC_EIP_MAXPACK, e.maxPacked);
        setCheck(d, IDC_EIP_ROUTE, e.useRoute);
        setCheck(d, IDC_EIP_UDPID, e.udpIdentity);
        setNum(d, IDC_EIP_INACT, e.inactivityS);
        setText(d, IDC_EIP_BCAST, toW(e.broadcast));
        eipParamEnable(d, ctx);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_EIP_PACK) { eipParamEnable(d, ctx); return TRUE; }
        if (id == IDOK) {
            EipConfig e = ctx->cfg->eip;
            e.pollMs = uint32_t(getNum(d, IDC_EIP_POLL, 1000));
            if (e.pollMs < 50) e.pollMs = 50;
            e.packRequests = getCheck(d, IDC_EIP_PACK);
            e.maxPacked = uint32_t(getNum(d, IDC_EIP_MAXPACK, 8));
            if (e.maxPacked < 1) e.maxPacked = 1;
            if (e.maxPacked > 32) e.maxPacked = 32;
            e.useRoute = getCheck(d, IDC_EIP_ROUTE);
            e.udpIdentity = getCheck(d, IDC_EIP_UDPID);
            const long long inact = getNum(d, IDC_EIP_INACT, 120);
            if (inact < 0 || inact > 65535) {
                messageError(d, L"Тайм-аут сессии — от 0 до 65535 с.");
                return TRUE;
            }
            e.inactivityS = uint16_t(inact);
            e.broadcast = toU8(getText(d, IDC_EIP_BCAST));
            if (e.broadcast.empty()) e.broadcast = "255.255.255.255";
            ctx->cfg->eip = e;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgEipParams(HWND parent, LinkConfig& cfg, Role role) {
    EipParamCtx ctx{&cfg, role};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_EIPPARAM), parent,
                           eipParamProc, LPARAM(&ctx)) == IDOK;
}

// ----------------------------------------------------------- прибор ---------
static const FieldHint kEipDevHints[] = {
    {IDC_EPD_PRODUCT, L"Имя изделия: атрибут 7 объекта Identity и подпись в ответе ListIdentity."},
    {IDC_EPD_VENDOR, L"Код изготовителя из реестра ODVA. У своей разработки обычно 0."},
    {IDC_EPD_DEVTYPE, L"Тип прибора по ODVA; 12 — Communications Adapter."},
    {IDC_EPD_SERIAL, L"Серийный номер (атрибут 6). Можно десятичным числом или с 0x."},
    {IDC_EPD_STATUS, L"Слово состояния прибора (атрибут 5). Смысл отдельных битов в открытых\n"
                     L"источниках не подтверждён, поэтому оно задаётся как есть."},
    {IDC_EPD_HOST, L"Только для опроса: подпись адреса прибора. Соединение открывает сам канал —\n"
                   L"адрес и порт берутся из его настроек."},
    {IDC_EPD_ROUTE, L"Оборачивать запросы в Unconnected_Send с маршрутом «плата, слот». Нужно для\n"
                    L"ControlLogix за Ethernet-модулем; Micro800 маршрута не требует."},
    {IDC_EPD_READTAGS, L"Прочитать у контроллера список тегов и завести для них точки. Берутся только\n"
                       L"одиночные значения простых типов: структуры и массивы пропускаются."},
};

struct EipDevCtx {
    EipDeviceInfo* info;
    Role role;
};

static void eipDevEnable(HWND d, EipDevCtx* ctx) {
    const bool master = ctx->role == ROLE_MASTER;
    for (int id : {IDC_EPD_HOST, IDC_EPD_PORT, IDC_EPD_ROUTE, IDC_EPD_READTAGS})
        EnableWindow(GetDlgItem(d, id), master);
    EnableWindow(GetDlgItem(d, IDC_EPD_SLOT), master && getCheck(d, IDC_EPD_ROUTE));
    setText(d, IDC_EPD_NOTE,
            master ? L"Паспорт прибора программа прочитает сама — поля заполнятся сами."
                   : L"Эмуляция: эти поля прибор и сообщает о себе.");
}

static INT_PTR CALLBACK eipDevProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<EipDevCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<EipDevCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kEipDevHints);
        const EipDeviceInfo& i = *ctx->info;
        setText(d, IDC_EPD_PRODUCT, toW(i.id.product));
        setNum(d, IDC_EPD_VENDOR, i.id.vendor);
        setNum(d, IDC_EPD_DEVTYPE, i.id.deviceType);
        setNum(d, IDC_EPD_CODE, i.id.productCode);
        setNum(d, IDC_EPD_MAJOR, i.id.major);
        setNum(d, IDC_EPD_MINOR, i.id.minor);
        setNum(d, IDC_EPD_SERIAL, i.id.serial);
        setText(d, IDC_EPD_STATUS, fmt(L"%04X", unsigned(i.id.status)));
        setText(d, IDC_EPD_HOST, toW(i.host));
        setNum(d, IDC_EPD_PORT, i.port ? i.port : eip::TCP_PORT);
        setCheck(d, IDC_EPD_ROUTE, i.useRoute);
        setNum(d, IDC_EPD_SLOT, i.slot);
        setCheck(d, IDC_EPD_READTAGS, i.readTags);
        eipDevEnable(d, ctx);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_EPD_ROUTE) { eipDevEnable(d, ctx); return TRUE; }
        if (id == IDOK) {
            EipDeviceInfo i = *ctx->info;
            i.id.product = toU8(getText(d, IDC_EPD_PRODUCT));
            if (i.id.product.size() > 255) i.id.product.resize(255);
            i.id.vendor = uint16_t(getNum(d, IDC_EPD_VENDOR, 0));
            i.id.deviceType = uint16_t(getNum(d, IDC_EPD_DEVTYPE, 0x0C));
            i.id.productCode = uint16_t(getNum(d, IDC_EPD_CODE, 1));
            i.id.major = uint8_t(getNum(d, IDC_EPD_MAJOR, 1));
            i.id.minor = uint8_t(getNum(d, IDC_EPD_MINOR, 0));
            i.id.serial = uint32_t(getNum(d, IDC_EPD_SERIAL, 0));
            {
                const std::wstring st = getText(d, IDC_EPD_STATUS);
                unsigned v = 0;
                if (swscanf(st.c_str(), L"%x", &v) != 1) {
                    messageError(d, L"Слово состояния — шестнадцатеричное число, например 0030.");
                    return TRUE;
                }
                i.id.status = uint16_t(v);
            }
            i.host = toU8(getText(d, IDC_EPD_HOST));
            i.port = uint16_t(getNum(d, IDC_EPD_PORT, eip::TCP_PORT));
            i.useRoute = getCheck(d, IDC_EPD_ROUTE);
            const long long slot = getNum(d, IDC_EPD_SLOT, 0);
            if (slot < 0 || slot > 255) {
                messageError(d, L"Слот — от 0 до 255.");
                return TRUE;
            }
            i.slot = uint8_t(slot);
            i.readTags = getCheck(d, IDC_EPD_READTAGS);
            if (i.id.product.empty()) i.id.product = "MBVSim";
            *ctx->info = i;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgEipDevice(HWND parent, EipDeviceInfo& info, Role role) {
    EipDevCtx ctx{&info, role};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_EIPDEV), parent,
                           eipDevProc, LPARAM(&ctx)) == IDOK;
}

// ----------------------------------------------------------- сборка ---------
struct EipAsmCtx {
    EipAssembly* a;
    bool isNew;
};

static INT_PTR CALLBACK eipAsmProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<EipAsmCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<EipAsmCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        setNum(d, IDC_EPA_INST, ctx->a->instance);
        setNum(d, IDC_EPA_SIZE, ctx->a->size);
        setText(d, IDC_EPA_NAME, toW(ctx->a->name));
        setCheck(d, IDC_EPA_WRITE, ctx->a->writable);
        setText(d, IDC_EPA_NOTE,
                L"Сборка — блок октетов, доступный как атрибут 3 класса 0x04. Точки\n"
                L"указывают смещение внутри него.");
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDOK) {
            EipAssembly a = *ctx->a;
            a.instance = uint16_t(getNum(d, IDC_EPA_INST, 100));
            a.size = uint16_t(getNum(d, IDC_EPA_SIZE, 8));
            a.name = toU8(getText(d, IDC_EPA_NAME));
            a.writable = getCheck(d, IDC_EPA_WRITE);
            *ctx->a = a;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgEipAssembly(HWND parent, EipAssembly& a, bool isNew) {
    EipAsmCtx ctx{&a, isNew};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_EIPASM), parent,
                           eipAsmProc, LPARAM(&ctx)) == IDOK;
}

struct EipAsmsCtx {
    std::vector<EipAssembly>* asms;
    const EipPointTable* pts;
};

static int eipAsmsSelected(HWND d) {
    return ListView_GetNextItem(GetDlgItem(d, IDC_EAS_LIST), -1, LVNI_SELECTED);
}

static void eipAsmsFill(HWND d, EipAsmsCtx* ctx, int select) {
    HWND lv = GetDlgItem(d, IDC_EAS_LIST);
    ListView_DeleteAllItems(lv);
    for (size_t i = 0; i < ctx->asms->size(); ++i) {
        const EipAssembly& a = (*ctx->asms)[i];
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring inst = fmt(L"%u", unsigned(a.instance));
        it.pszText = const_cast<wchar_t*>(inst.c_str());
        ListView_InsertItem(lv, &it);
        std::wstring sz = fmt(L"%u", unsigned(a.size));
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(sz.c_str()));
        std::wstring nm = toW(a.name);
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(nm.c_str()));
        const wchar_t* rw = a.writable ? L"чтение и запись" : L"только чтение";
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(rw));
        size_t used = 0;
        for (size_t k = 0; k < ctx->pts->size(); ++k)
            if (ctx->pts->at(k).kind == EIP_ASSEMBLY && ctx->pts->at(k).asmInstance == a.instance)
                ++used;
        std::wstring u2 = fmt(L"%u", unsigned(used));
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(u2.c_str()));
    }
    if (select >= 0 && select < int(ctx->asms->size()))
        ListView_SetItemState(lv, select, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
    setText(d, IDC_EAS_NOTE, fmt(L"Сборок %u. Удалить можно только ту, на которую не ссылается "
                                 L"ни одна точка.", unsigned(ctx->asms->size())));
}

static INT_PTR CALLBACK eipAsmsProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<EipAsmsCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<EipAsmsCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        HWND lv = GetDlgItem(d, IDC_EAS_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"Экземпляр", L"Окт.", L"Название", L"Доступ", L"Точек"};
        const int widths[]    = {64, 40, 80, 100, 44};
        for (int i = 0; i < 5; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        eipAsmsFill(d, ctx, ctx->asms->empty() ? -1 : 0);
        return TRUE;
    }
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->idFrom == IDC_EAS_LIST && nm->code == NM_DBLCLK) {
            SendMessageW(d, WM_COMMAND, IDC_EAS_EDIT, 0);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_EAS_ADD) {
            EipAssembly a;
            uint16_t next = 100;
            for (const EipAssembly& x : *ctx->asms)
                if (x.instance >= next) next = uint16_t(x.instance + 1);
            a.instance = next;
            if (dlgEipAssembly(d, a, true)) {
                const std::string err = eipAssemblyCheck(*ctx->asms, a, -1);
                if (!err.empty()) { messageError(d, toW(err)); return TRUE; }
                ctx->asms->push_back(a);
                eipAsmsFill(d, ctx, int(ctx->asms->size()) - 1);
            }
            return TRUE;
        }
        if (id == IDC_EAS_EDIT) {
            const int sel = eipAsmsSelected(d);
            if (sel < 0) return TRUE;
            EipAssembly a = (*ctx->asms)[size_t(sel)];
            if (dlgEipAssembly(d, a, false)) {
                const std::string err = eipAssemblyCheck(*ctx->asms, a, sel);
                if (!err.empty()) { messageError(d, toW(err)); return TRUE; }
                (*ctx->asms)[size_t(sel)] = a;
                eipAsmsFill(d, ctx, sel);
            }
            return TRUE;
        }
        if (id == IDC_EAS_DEL) {
            const int sel = eipAsmsSelected(d);
            if (sel < 0) return TRUE;
            const EipAssembly& a = (*ctx->asms)[size_t(sel)];
            for (size_t k = 0; k < ctx->pts->size(); ++k)
                if (ctx->pts->at(k).kind == EIP_ASSEMBLY &&
                    ctx->pts->at(k).asmInstance == a.instance) {
                    messageError(d, fmt(L"На сборку %u ссылается точка «%s» — сначала удалите "
                                        L"её.", unsigned(a.instance),
                                        toW(ctx->pts->at(k).name).c_str()));
                    return TRUE;
                }
            if (askYesNo(d, fmt(L"Удалить сборку %u?", unsigned(a.instance)))) {
                ctx->asms->erase(ctx->asms->begin() + sel);
                eipAsmsFill(d, ctx, sel > 0 ? sel - 1 : 0);
            }
            return TRUE;
        }
        if (id == IDOK) { EndDialog(d, IDOK); return TRUE; }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgEipAssemblies(HWND parent, std::vector<EipAssembly>& asms, const EipPointTable& pts) {
    std::vector<EipAssembly> copy = asms;
    EipAsmsCtx ctx{&copy, &pts};
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_EIPASMS), parent,
                        eipAsmsProc, LPARAM(&ctx)) != IDOK)
        return false;
    asms = copy;
    return true;
}

// ------------------------------------------------------------ точка ---------
static const FieldHint kEipPointHints[] = {
    {IDC_EPT_KIND, L"Чем адресуется значение: атрибутом экземпляра класса CIP, местом внутри\n"
                   L"сборки или именем тега контроллера Logix."},
    {IDC_EPT_NAME, L"Подпись точки. У тега Logix это ещё и его имя в контроллере:\n"
                   L"«Counter», «Program:Main.Tag», «Arr[3]»."},
    {IDC_EPT_CLASS, L"Номер класса шестнадцатеричными цифрами. 64…C7 — классы изготовителя."},
    {IDC_EPT_TYPE, L"Тип данных CIP. Годятся только типы постоянной длины: строки точкой не бывают."},
    {IDC_EPT_BIT, L"Номер бита внутри значения; пусто — всё значение целиком. Несколько битовых\n"
                  L"точек одного адреса складываются в одно слово."},
    {IDC_EPT_WRITE, L"Принимать запись извне: у адаптера — Set_Attribute_Single и Write Tag,\n"
                    L"у сканера — разрешение писать в прибор из окна команды."},
    {IDC_EPT_BIND, L"Значение берётся из таблицы Modbus того же устройства — так получается шлюз."},
};

struct EipPointCtx {
    EipPoint* p;
    const std::vector<EipAssembly>* asms;
    bool isNew;
};

static std::vector<std::pair<std::wstring, int>> eipKindList() {
    return {{L"атрибут CIP", EIP_ATTR}, {L"сборка", EIP_ASSEMBLY}, {L"тег Logix", EIP_TAG}};
}

static std::vector<std::pair<std::wstring, int>> eipTypeCombo() {
    std::vector<std::pair<std::wstring, int>> v;
    for (uint16_t t : eipTypeList())
        v.push_back({fmt(L"%s (0x%02X)", toW(eip::typeName(t)).c_str(), unsigned(t)), int(t)});
    return v;
}

static void eipPointEnable(HWND d, EipPointCtx* ctx) {
    const EipKind k = EipKind(cbSelData(d, IDC_EPT_KIND, EIP_ATTR));
    const bool attr = (k == EIP_ATTR), asmv = (k == EIP_ASSEMBLY);
    for (int id : {IDC_EPT_CLASS, IDC_EPT_INST, IDC_EPT_ATTR, IDC_EPT_CLASSLBL, IDC_EPT_INSTLBL,
                   IDC_EPT_ATTRLBL})
        EnableWindow(GetDlgItem(d, id), attr);
    for (int id : {IDC_EPT_ASMI, IDC_EPT_OFF, IDC_EPT_ASMILBL, IDC_EPT_OFFLBL})
        EnableWindow(GetDlgItem(d, id), asmv);
    const bool bind = getCheck(d, IDC_EPT_BIND);
    for (int id : {IDC_EPT_TABLE, IDC_EPT_ADDR, IDC_EPT_FORMAT, IDC_EPT_ORDER, IDC_EPT_SCALE,
                   IDC_EPT_OFFSET})
        EnableWindow(GetDlgItem(d, id), bind);
    EnableWindow(GetDlgItem(d, IDC_EPT_VALUE), !bind);
    const uint16_t t = uint16_t(cbSelData(d, IDC_EPT_TYPE, eip::T_DINT));
    const int sz = eip::typeSize(t);
    std::wstring hint = fmt(L"%s — %d окт., биты 0…%d", toW(eip::typeName(t)).c_str(), sz,
                            sz > 0 ? sz * 8 - 1 : 0);
    if (bind) hint += L"; значение из таблицы";
    setText(d, IDC_EPT_HINT, hint);
}

static INT_PTR CALLBACK eipPointProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<EipPointCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<EipPointCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        attachHints(d, kEipPointHints);
        const EipPoint& p = *ctx->p;
        cbFillData(d, IDC_EPT_KIND, eipKindList(), int(p.kind));
        setText(d, IDC_EPT_NAME, toW(p.name));
        setText(d, IDC_EPT_CLASS, fmt(L"%02X", unsigned(p.cls)));
        setNum(d, IDC_EPT_INST, p.instance);
        setNum(d, IDC_EPT_ATTR, p.attr);
        {
            std::vector<std::pair<std::wstring, int>> v;
            for (const EipAssembly& a : *ctx->asms) {
                std::wstring s = fmt(L"%u", unsigned(a.instance));
                if (!a.name.empty()) s += L" — " + toW(a.name);
                v.push_back({s, int(a.instance)});
            }
            if (v.empty()) v.push_back({L"— сборок нет —", 0});
            cbFillData(d, IDC_EPT_ASMI, v, int(p.asmInstance));
        }
        setNum(d, IDC_EPT_OFF, p.asmOffset);
        cbFillData(d, IDC_EPT_TYPE, eipTypeCombo(), int(p.type));
        setText(d, IDC_EPT_BIT, p.bit >= 0 ? fmt(L"%d", p.bit) : L"");
        setCheck(d, IDC_EPT_WRITE, p.writable);
        setText(d, IDC_EPT_VALUE, fmt(L"%g", p.value));
        setCheck(d, IDC_EPT_BIND, p.bind.enabled);
        cbFill(d, IDC_EPT_TABLE, tableList(), int(p.bind.table));
        setNum(d, IDC_EPT_ADDR, p.bind.address);
        cbFill(d, IDC_EPT_FORMAT, formatList(), int(p.bind.format));
        cbFill(d, IDC_EPT_ORDER, orderList(), int(p.bind.order));
        setText(d, IDC_EPT_SCALE, fmt(L"%g", p.bind.scale));
        setText(d, IDC_EPT_OFFSET, fmt(L"%g", p.bind.offset));
        eipPointEnable(d, ctx);
        return TRUE;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_EPT_BIND || (HIWORD(w) == CBN_SELCHANGE &&
                                   (id == IDC_EPT_KIND || id == IDC_EPT_TYPE))) {
            eipPointEnable(d, ctx);
            return TRUE;
        }
        if (id == IDOK) {
            EipPoint p = *ctx->p;
            p.kind = EipKind(cbSelData(d, IDC_EPT_KIND, EIP_ATTR));
            p.name = toU8(getText(d, IDC_EPT_NAME));
            {
                unsigned v = 0;
                const std::wstring cs = getText(d, IDC_EPT_CLASS);
                if (p.kind == EIP_ATTR && swscanf(cs.c_str(), L"%x", &v) != 1) {
                    messageError(d, L"Класс — шестнадцатеричное число, например 64.");
                    return TRUE;
                }
                if (p.kind == EIP_ATTR) p.cls = uint16_t(v);
            }
            p.instance = uint32_t(getNum(d, IDC_EPT_INST, 1));
            p.attr = uint16_t(getNum(d, IDC_EPT_ATTR, 1));
            p.asmInstance = uint16_t(cbSelData(d, IDC_EPT_ASMI, 0));
            p.asmOffset = uint16_t(getNum(d, IDC_EPT_OFF, 0));
            p.type = uint16_t(cbSelData(d, IDC_EPT_TYPE, eip::T_DINT));
            {
                const std::wstring bs = getText(d, IDC_EPT_BIT);
                bool empty = true;
                for (wchar_t ch : bs) if (ch != L' ') empty = false;
                p.bit = empty ? -1 : int(parseNum(bs, 0));
            }
            p.writable = getCheck(d, IDC_EPT_WRITE);
            p.value = parseNum(getText(d, IDC_EPT_VALUE), 0.0);
            p.bind.enabled = getCheck(d, IDC_EPT_BIND);
            p.bind.table = Table(cbSel(d, IDC_EPT_TABLE));
            p.bind.address = uint16_t(getNum(d, IDC_EPT_ADDR, 0));
            p.bind.format = Format(cbSel(d, IDC_EPT_FORMAT));
            p.bind.order = ByteOrder(cbSel(d, IDC_EPT_ORDER));
            p.bind.scale = parseNum(getText(d, IDC_EPT_SCALE), 1.0);
            p.bind.offset = parseNum(getText(d, IDC_EPT_OFFSET), 0.0);
            if (p.bind.scale == 0.0) p.bind.scale = 1.0;
            *ctx->p = p;
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgEipPoint(HWND parent, EipPoint& p, const std::vector<EipAssembly>& asms, bool isNew) {
    EipPointCtx ctx{&p, &asms, isNew};
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_EIPPT), parent,
                           eipPointProc, LPARAM(&ctx)) == IDOK;
}

// ------------------------------------------------------- список точек -------
struct EipPtsCtx {
    EipPointTable* pts;
    std::vector<EipAssembly>* asms;
    EipDeviceInfo* info;
    Role role;
};

static int eipPtsSelected(HWND d) {
    return ListView_GetNextItem(GetDlgItem(d, IDC_EPL_LIST), -1, LVNI_SELECTED);
}

static void eipPtsFill(HWND d, EipPtsCtx* ctx, int select) {
    HWND lv = GetDlgItem(d, IDC_EPL_LIST);
    ListView_DeleteAllItems(lv);
    for (size_t i = 0; i < ctx->pts->size(); ++i) {
        const EipPoint& p = ctx->pts->at(i);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring name = toW(p.name);
        it.pszText = const_cast<wchar_t*>(name.c_str());
        ListView_InsertItem(lv, &it);
        std::wstring kind = toW(eipKindName(p.kind));
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(kind.c_str()));
        std::wstring addr = toW(eipPointAddrText(p));
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(addr.c_str()));
        std::wstring type = toW(eip::typeText(p.type));
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(type.c_str()));
        const wchar_t* rw = p.writable ? L"чтение и запись" : L"только чтение";
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(rw));
        const wchar_t* shortTable[] = {L"0x", L"1x", L"3x", L"4x"};
        std::wstring bind = p.bind.enabled
                                ? fmt(L"%s %u", shortTable[p.bind.table & 3],
                                      unsigned(p.bind.address))
                                : L"своё значение";
        ListView_SetItemText(lv, int(i), 5, const_cast<wchar_t*>(bind.c_str()));
    }
    if (select >= 0 && select < int(ctx->pts->size()))
        ListView_SetItemState(lv, select, LVIS_SELECTED | LVIS_FOCUSED,
                              LVIS_SELECTED | LVIS_FOCUSED);
    setText(d, IDC_EPL_NOTE,
            fmt(L"«%s»: точек %u, сборок %u. Имя каждой точки должно быть уникальным; у тега "
                L"Logix имя — это имя тега в контроллере.",
                toW(ctx->info->id.product).c_str(), unsigned(ctx->pts->size()),
                unsigned(ctx->asms->size())));
}

static INT_PTR CALLBACK eipPtsProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<EipPtsCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<EipPtsCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        HWND lv = GetDlgItem(d, IDC_EPL_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"Имя", L"Вид", L"Адрес", L"Тип", L"Доступ", L"Привязка"};
        const int widths[]    = {100, 70, 150, 60, 100, 80};
        for (int i = 0; i < 6; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        eipPtsFill(d, ctx, ctx->pts->empty() ? -1 : 0);
        return TRUE;
    }
    case WM_NOTIFY: {
        auto* nm = reinterpret_cast<NMHDR*>(l);
        if (nm->idFrom == IDC_EPL_LIST && nm->code == NM_DBLCLK) {
            SendMessageW(d, WM_COMMAND, IDC_EPL_EDIT, 0);
            return TRUE;
        }
        break;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_EPL_DEVICE) {
            dlgEipDevice(d, *ctx->info, ctx->role);
            eipPtsFill(d, ctx, eipPtsSelected(d));
            return TRUE;
        }
        if (id == IDC_EPL_ASM) {
            dlgEipAssemblies(d, *ctx->asms, *ctx->pts);
            eipPtsFill(d, ctx, eipPtsSelected(d));
            return TRUE;
        }
        if (id == IDC_EPL_TPL) {
            HMENU menu = CreatePopupMenu();
            const auto& names = eipTemplateNames();
            for (size_t i = 0; i < names.size(); ++i)
                AppendMenuW(menu, MF_STRING, UINT_PTR(1000 + i), toW(names[i]).c_str());
            RECT rc{};
            GetWindowRect(GetDlgItem(d, IDC_EPL_TPL), &rc);
            const int cmd = int(TrackPopupMenu(menu, TPM_RETURNCMD | TPM_LEFTBUTTON,
                                               rc.left, rc.bottom, 0, d, nullptr));
            DestroyMenu(menu);
            if (cmd >= 1000) {
                if ((!ctx->pts->empty() || !ctx->asms->empty()) &&
                    !askYesNo(d, L"Шаблон заменит список точек и сборок целиком. Продолжить?"))
                    return TRUE;
                eipApplyTemplate(cmd - 1000, *ctx->pts, *ctx->asms);
                eipPtsFill(d, ctx, ctx->pts->empty() ? -1 : 0);
            }
            return TRUE;
        }
        if (id == IDC_EPL_ADD) {
            EipPoint p;
            if (!ctx->asms->empty()) p.asmInstance = ctx->asms->front().instance;
            p.name = toU8(fmt(L"Точка %u", unsigned(ctx->pts->size() + 1)));
            const int sel = eipPtsSelected(d);
            if (dlgEipPoint(d, p, *ctx->asms, true)) {
                const std::string err = eipPointCheck(*ctx->pts, *ctx->asms, p, -1);
                if (!err.empty()) { messageError(d, toW(err)); return TRUE; }
                const size_t at = sel >= 0 ? size_t(sel + 1) : ctx->pts->size();
                ctx->pts->insert(at, p);
                eipPtsFill(d, ctx, int(at));
            }
            return TRUE;
        }
        if (id == IDC_EPL_EDIT) {
            const int sel = eipPtsSelected(d);
            if (sel < 0) return TRUE;
            EipPoint p = ctx->pts->at(size_t(sel));
            if (dlgEipPoint(d, p, *ctx->asms, false)) {
                const std::string err = eipPointCheck(*ctx->pts, *ctx->asms, p, sel);
                if (!err.empty()) { messageError(d, toW(err)); return TRUE; }
                ctx->pts->at(size_t(sel)) = p;
                eipPtsFill(d, ctx, sel);
            }
            return TRUE;
        }
        if (id == IDC_EPL_DEL) {
            const int sel = eipPtsSelected(d);
            if (sel < 0) return TRUE;
            const EipPoint& p = ctx->pts->at(size_t(sel));
            if (askYesNo(d, L"Удалить точку «" + toW(p.name) + L"»?")) {
                ctx->pts->remove(size_t(sel));
                eipPtsFill(d, ctx, sel > 0 ? sel - 1 : 0);
            }
            return TRUE;
        }
        if (id == IDC_EPL_UP || id == IDC_EPL_DOWN) {
            const int sel = eipPtsSelected(d);
            if (sel < 0) return TRUE;
            const int to = (id == IDC_EPL_UP) ? sel - 1 : sel + 1;
            if (to < 0 || to >= int(ctx->pts->size())) return TRUE;
            std::swap(ctx->pts->all()[size_t(sel)], ctx->pts->all()[size_t(to)]);
            eipPtsFill(d, ctx, to);
            return TRUE;
        }
        if (id == IDOK) { EndDialog(d, IDOK); return TRUE; }
        if (id == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    }
    default:
        break;
    }
    return FALSE;
}

bool dlgEipPoints(HWND parent, SlaveDevice& dev, Role role) {
    EipPointTable pts;
    std::vector<EipAssembly> asms;
    EipDeviceInfo info;
    {
        std::lock_guard g(dev.mtx);
        pts = dev.eipPoints;
        asms = dev.eipAssemblies;
        info = dev.eipnet;
    }
    EipPtsCtx ctx{&pts, &asms, &info, role};
    if (DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_EIPPTS), parent,
                        eipPtsProc, LPARAM(&ctx)) != IDOK)
        return false;
    {
        std::lock_guard g(dev.mtx);
        dev.eipPoints = pts;
        dev.eipAssemblies = asms;
        dev.eipnet = info;
        ++dev.defineSeq;
    }
    return true;
}

// -------------------------------------------------- поиск приборов ----------
struct EipScanCtx {
    int linkId;
    std::vector<EipFound> shown;
};

static constexpr UINT_PTR kEipScanTimer = 1;

static std::wstring eipFoundAddr(const EipFound& f) {
    return fmt(L"%u.%u.%u.%u:%u", unsigned(f.ip >> 24), unsigned((f.ip >> 16) & 0xFF),
               unsigned((f.ip >> 8) & 0xFF), unsigned(f.ip & 0xFF), unsigned(f.port));
}

static void eipScanRefresh(HWND d, EipScanCtx* ctx) {
    Engine::EipScanSnapshot s;
    App& a = App::get();
    if (!a.engine || !a.engine->eipScanSnapshot(ctx->linkId, s)) {
        setText(d, IDC_EPS_PROGRESS, L"Канал остановлен");
        EnableWindow(GetDlgItem(d, IDC_EPS_START), FALSE);
        EnableWindow(GetDlgItem(d, IDC_EPS_STOP), FALSE);
        return;
    }
    setText(d, IDC_EPS_PROGRESS, toW(s.progress));
    EnableWindow(GetDlgItem(d, IDC_EPS_START), !s.running);
    EnableWindow(GetDlgItem(d, IDC_EPS_STOP), s.running);
    EnableWindow(GetDlgItem(d, IDC_EPS_TARGET), !s.running);

    HWND lv = GetDlgItem(d, IDC_EPS_LIST);
    for (size_t i = ctx->shown.size(); i < s.found.size(); ++i) {
        const EipFound& f = s.found[i];
        ctx->shown.push_back(f);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring prod = toW(f.product);
        it.pszText = const_cast<wchar_t*>(prod.c_str());
        ListView_InsertItem(lv, &it);
        ListView_SetCheckState(lv, int(i), TRUE);
        std::wstring addr = eipFoundAddr(f);
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(addr.c_str()));
        std::wstring vendor = fmt(L"%u", unsigned(f.vendor));
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(vendor.c_str()));
        std::wstring type = fmt(L"%u", unsigned(f.deviceType));
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(type.c_str()));
        std::wstring rev = fmt(L"%u.%u", unsigned(f.major), unsigned(f.minor));
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(rev.c_str()));
        std::wstring ser = fmt(L"%u", unsigned(f.serial));
        ListView_SetItemText(lv, int(i), 5, const_cast<wchar_t*>(ser.c_str()));
    }
    EnableWindow(GetDlgItem(d, IDC_EPS_ADD), !ctx->shown.empty() && !s.running);
}

static INT_PTR CALLBACK eipScanProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<EipScanCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    App& a = App::get();
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<EipScanCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        {
            std::lock_guard g(a.proj.cfgMtx);
            const LinkConfig* lc = a.proj.findLink(ctx->linkId);
            setText(d, IDC_EPS_TARGET, toW(lc ? lc->eip.broadcast : "255.255.255.255"));
        }
        HWND lv = GetDlgItem(d, IDC_EPS_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES |
                                                 LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"Изделие", L"Адрес", L"Изгот.", L"Тип", L"Версия", L"Серийный №"};
        const int widths[]    = {130, 110, 50, 40, 50, 80};
        for (int i = 0; i < 6; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        eipScanRefresh(d, ctx);
        SetTimer(d, kEipScanTimer, 500, nullptr);
        return TRUE;
    }
    case WM_TIMER:
        if (w == kEipScanTimer) eipScanRefresh(d, ctx);
        return TRUE;
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_EPS_START) {
            std::string err;
            if (!a.engine ||
                !a.engine->eipScanStart(ctx->linkId, toU8(getText(d, IDC_EPS_TARGET)), err))
                messageError(d, toW(err));
            eipScanRefresh(d, ctx);
            return TRUE;
        }
        if (id == IDC_EPS_STOP) {
            if (a.engine) a.engine->eipScanCancel(ctx->linkId);
            return TRUE;
        }
        if (id == IDC_EPS_ADD) {
            HWND lv = GetDlgItem(d, IDC_EPS_LIST);
            int added = 0;
            {
                Project::Edit edit(a.proj);
                for (size_t i = 0; i < ctx->shown.size(); ++i) {
                    if (!ListView_GetCheckState(lv, int(i))) continue;
                    const EipFound& f = ctx->shown[i];
                    a.proj.addDefaultDevice(ctx->linkId);
                    SlaveDevice* dev = a.proj.devices.back().get();
                    dev->name = f.product.empty() ? "Прибор EtherNet/IP" : f.product;
                    dev->eipnet.id.product = f.product;
                    dev->eipnet.id.vendor = f.vendor;
                    dev->eipnet.id.deviceType = f.deviceType;
                    dev->eipnet.id.productCode = f.productCode;
                    dev->eipnet.id.major = f.major;
                    dev->eipnet.id.minor = f.minor;
                    dev->eipnet.id.status = f.status;
                    dev->eipnet.id.serial = f.serial;
                    dev->eipnet.id.state = f.state;
                    dev->eipnet.host = toU8(eipFoundAddr(f).substr(
                        0, eipFoundAddr(f).find(L':')));
                    dev->eipnet.port = f.port;
                    ++added;
                }
            }
            if (added) {
                a.proj.dirty = true;
                treeRebuild();
                messageInfo(d, fmt(L"Добавлено приборов: %d. Точки у них нужно задать самому: "
                                   L"списка точек EtherNet/IP по сети не выдаёт. Для контроллера "
                                   L"Logix поставьте у прибора «Прочитать список тегов».", added));
            }
            return TRUE;
        }
        if (id == IDCANCEL) {
            if (a.engine) a.engine->eipScanCancel(ctx->linkId);
            KillTimer(d, kEipScanTimer);
            EndDialog(d, IDCANCEL);
            return TRUE;
        }
        break;
    }
    case WM_DESTROY:
        KillTimer(d, kEipScanTimer);
        break;
    default:
        break;
    }
    return FALSE;
}

void dlgEipScan(HWND parent, int linkId) {
    EipScanCtx ctx{linkId, {}};
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_EIPSCAN), parent,
                    eipScanProc, LPARAM(&ctx));
}

// ===========================================================================
//                    M-Bus: поиск приборов на линии
// ===========================================================================
// Поиск ведёт сессия мастера в своём потоке; диалог только просит начать и
// раз в полсекунды показывает ход. Находки добавляются устройствами канала —
// с вторичным адресом, чтобы их можно было опрашивать, даже если первичные
// адреса у них одинаковые (обычное дело на новой, не настроенной сети).
struct MbusScanCtx {
    int  linkId;
    std::vector<MbusFound> shown;
};

static constexpr UINT_PTR kScanTimer = 1;

static void mbusScanRefresh(HWND d, MbusScanCtx* ctx) {
    Engine::MbusScanSnapshot s;
    App& a = App::get();
    if (!a.engine || !a.engine->mbusScanSnapshot(ctx->linkId, s)) {
        setText(d, IDC_MBS_PROGRESS, L"Канал остановлен");
        EnableWindow(GetDlgItem(d, IDC_MBS_START), FALSE);
        EnableWindow(GetDlgItem(d, IDC_MBS_STOP), FALSE);
        return;
    }
    setText(d, IDC_MBS_PROGRESS, toW(s.progress));
    EnableWindow(GetDlgItem(d, IDC_MBS_START), !s.running);
    EnableWindow(GetDlgItem(d, IDC_MBS_STOP), s.running);
    EnableWindow(GetDlgItem(d, IDC_MBS_SEC), !s.running);
    EnableWindow(GetDlgItem(d, IDC_MBS_PRI), !s.running);

    HWND lv = GetDlgItem(d, IDC_MBS_LIST);
    for (size_t i = ctx->shown.size(); i < s.found.size(); ++i) {
        const MbusFound& f = s.found[i];
        ctx->shown.push_back(f);
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring t = fmt(L"%08u", unsigned(f.id));
        it.pszText = const_cast<wchar_t*>(t.c_str());
        ListView_InsertItem(lv, &it);
        ListView_SetCheckState(lv, int(i), TRUE);
        std::wstring man = toW(mbus::manDecode(f.man));
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(man.c_str()));
        std::wstring ver = fmt(L"%u", unsigned(f.version));
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(ver.c_str()));
        std::wstring med = toW(mbus::mediumName(f.medium));
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(med.c_str()));
        std::wstring pa = fmt(L"%u", unsigned(f.primary));
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(pa.c_str()));
    }
    EnableWindow(GetDlgItem(d, IDC_MBS_ADD), !ctx->shown.empty() && !s.running);
}

static INT_PTR CALLBACK mbusScanProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<MbusScanCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<MbusScanCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        CheckRadioButton(d, IDC_MBS_SEC, IDC_MBS_PRI, IDC_MBS_SEC);
        HWND lv = GetDlgItem(d, IDC_MBS_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"Заводской №", L"Изгот.", L"Версия", L"Среда", L"Адрес"};
        const int widths[]    = {100, 55, 50, 150, 50};
        for (int i = 0; i < 5; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        setText(d, IDC_MBS_NOTE,
                L"Поиск по вторичным адресам находит и приборы с одинаковыми первичными. "
                L"Каждый промах ждёт тайм-аут ответа канала — уменьшите его, если поиск долгий.");
        SetTimer(d, kScanTimer, 500, nullptr);
        mbusScanRefresh(d, ctx);
        return TRUE;
    }
    case WM_TIMER:
        if (w == kScanTimer) mbusScanRefresh(d, ctx);
        return TRUE;
    case WM_COMMAND: {
        const int id = LOWORD(w);
        App& a = App::get();
        if (id == IDC_MBS_START) {
            ListView_DeleteAllItems(GetDlgItem(d, IDC_MBS_LIST));
            ctx->shown.clear();
            const int mode = getCheck(d, IDC_MBS_PRI) ? MBSCAN_PRIMARY : MBSCAN_SECONDARY;
            std::string err;
            if (!a.engine || !a.engine->mbusScanStart(ctx->linkId, mode, err))
                messageError(d, toW(err));
            mbusScanRefresh(d, ctx);
            return TRUE;
        }
        if (id == IDC_MBS_STOP) {
            if (a.engine) a.engine->mbusScanCancel(ctx->linkId);
            return TRUE;
        }
        if (id == IDC_MBS_ADD) {
            HWND lv = GetDlgItem(d, IDC_MBS_LIST);
            int added = 0;
            {
                Project::Edit edit(a.proj);
                for (size_t i = 0; i < ctx->shown.size(); ++i) {
                    if (!ListView_GetCheckState(lv, int(i))) continue;
                    const MbusFound& f = ctx->shown[i];
                    a.proj.addDefaultDevice(ctx->linkId);
                    SlaveDevice* dev = a.proj.devices.back().get();
                    // Номер и так виден в дереве рядом с именем — в имени
                    // полезнее то, что это за прибор.
                    dev->name = std::string(mbus::mediumName(f.medium)) + ", " +
                                mbus::manDecode(f.man);
                    dev->unitId = f.primary;
                    dev->mbus.id = f.id;
                    dev->mbus.man = mbus::manDecode(f.man);
                    if (!mbus::manValid(dev->mbus.man)) dev->mbus.man.clear();
                    dev->mbus.version = f.version;
                    dev->mbus.medium = f.medium;
                    dev->mbus.secondary = true;
                    ++added;
                }
            }
            if (added) {
                a.proj.dirty = true;
                treeRebuild();
                messageInfo(d, fmt(L"Добавлено приборов: %d. Их записи появятся после первого опроса.",
                                   added));
            }
            return TRUE;
        }
        if (id == IDCANCEL) {
            KillTimer(d, kScanTimer);
            EndDialog(d, IDCANCEL);
            return TRUE;
        }
        break;
    }
    default: break;
    }
    return FALSE;
}

void dlgMbusScan(HWND parent, int linkId) {
    MbusScanCtx ctx{linkId, {}};
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_MBUSSCAN), parent, mbusScanProc,
                    LPARAM(&ctx));
}

// ===========================================================================
//                   Команда из окна мастера (МЭК, M-Bus)
// ===========================================================================
// Команда ставится в очередь сессии канала, а итог сессия пишет сама: окно
// раз в треть секунды спрашивает, чем кончилось, и остаётся открытым — чтобы
// послать ещё раз или другое значение, не выбирая точку заново.
struct CmdCtx {
    CmdTarget t;
    int       lastId = 0;
};

static constexpr UINT_PTR kCmdTimer = 2;

// Виды команд M-Bus в списке: данные — наш код вида.
static std::vector<std::pair<std::wstring, int>> mbusCmdList(bool haveRecord) {
    std::vector<std::pair<std::wstring, int>> v;
    if (haveRecord) v.push_back({L"Записать значение в эту запись (SND_UD, CI 51h)", PCMD_MBUS_WRITE});
    v.push_back({L"Сменить первичный адрес прибора", PCMD_MBUS_SET_ADDRESS});
    v.push_back({L"Сброс прибора (SND_NKE)", PCMD_MBUS_RESET});
    v.push_back({L"Сброс прикладного уровня (CI 50h)", PCMD_MBUS_APP_RESET});
    return v;
}

// Виды команд BACnet: запись значения, отпустить приоритет, перечитать объекты.
static std::vector<std::pair<std::wstring, int>> bacCmdList(bool haveObject, bool commandable) {
    std::vector<std::pair<std::wstring, int>> v;
    if (haveObject) {
        v.push_back({L"Записать значение (WriteProperty)", PCMD_BAC_WRITE});
        if (commandable)
            v.push_back({L"Отпустить приоритет (запись NULL)", -PCMD_BAC_WRITE});
    }
    v.push_back({L"Перечитать список объектов прибора", PCMD_BAC_READ_OBJECTS});
    return v;
}

static std::vector<std::pair<std::wstring, int>> eipCmdList(bool havePoint, bool writable) {
    std::vector<std::pair<std::wstring, int>> v;
    if (havePoint) {
        if (writable) v.push_back({L"Записать значение", PCMD_EIP_WRITE});
        v.push_back({L"Прочитать точку сейчас", PCMD_EIP_READ});
    }
    v.push_back({L"Перечитать паспорт прибора", PCMD_EIP_IDENTITY});
    v.push_back({L"Прочитать список тегов контроллера", PCMD_EIP_READ_TAGS});
    return v;
}

static std::vector<std::pair<std::wstring, int>> iecCmdList() {
    using namespace iec;
    std::vector<std::pair<std::wstring, int>> v;
    for (int t : {C_SC_NA_1, C_DC_NA_1, C_RC_NA_1, C_SE_NA_1, C_SE_NB_1, C_SE_NC_1})
        v.push_back({toW(typeName(uint8_t(t))), t});
    return v;
}

static void cmdSync(HWND d, CmdCtx* ctx) {
    const int k = int(cbSelData(d, IDC_CMD_KIND, 0));
    if (ctx->t.protocol == PROTO_BACNET) {
        const bool write = (k == PCMD_BAC_WRITE);
        const bool relinquish = (k == -PCMD_BAC_WRITE);
        EnableWindow(GetDlgItem(d, IDC_CMD_VALUE), write);
        EnableWindow(GetDlgItem(d, IDC_CMD_PRIORITY), write || relinquish);
        std::wstring hint;
        if (write) {
            const uint16_t t = bac::objType(ctx->t.objectId);
            if (bacIsBinary(t))          hint = L"0 или 1";
            else if (bacIsMultistate(t)) hint = fmt(L"состояние 1…%u", unsigned(ctx->t.states));
            else                         hint = L"число";
        }
        setText(d, IDC_CMD_HINT, hint);
        return;
    }
    if (ctx->t.protocol == PROTO_EIP) {
        const bool write = (k == PCMD_EIP_WRITE);
        EnableWindow(GetDlgItem(d, IDC_CMD_VALUE), write);
        setText(d, IDC_CMD_HINT, write ? L"число; у битовой точки 0 или 1" : L"");
        return;
    }
    if (ctx->t.protocol == PROTO_MBUS) {
        std::wstring hint;
        bool needValue = true;
        if (k == PCMD_MBUS_WRITE) {
            const mbus::VifInfo vi = mbus::vifInfo(ctx->t.vif);
            if (vi.kind == mbus::VK_DATE)          hint = L"ГГГГ-ММ-ДД";
            else if (vi.kind == mbus::VK_DATETIME) hint = L"ГГГГ-ММ-ДД ЧЧ:ММ";
            else if (vi.unit && *vi.unit)          hint = toW(vi.unit) + L", шаг " + toW(mbus::vifResolution(ctx->t.vif));
            else                                   hint = L"число";
        } else if (k == PCMD_MBUS_SET_ADDRESS) {
            hint = L"новый адрес, 0…250";
        } else {
            needValue = false;
        }
        EnableWindow(GetDlgItem(d, IDC_CMD_VALUE), needValue);
        setText(d, IDC_CMD_HINT, hint);
        return;
    }
    setText(d, IDC_CMD_HINT, toW(iec::commandValueHint(uint8_t(k))));
}

static void cmdShowStatus(HWND d, CmdCtx* ctx) {
    if (!ctx->lastId) return;
    App& a = App::get();
    ProtoCommand c;
    if (!a.engine || !a.engine->commandStatus(ctx->t.linkId, ctx->lastId, c)) return;
    // Словами, а не значками: шрифт диалога галочек не знает.
    const wchar_t* st = c.state == PCS_OK     ? L"Готово: "
                      : c.state == PCS_FAILED ? L"Не прошла: "
                                              : L"Ждём: ";
    setText(d, IDC_CMD_STATUS, st + toW(c.result));
}

static INT_PTR CALLBACK cmdProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<CmdCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<CmdCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));
        const CmdTarget& t = ctx->t;
        if (t.protocol == PROTO_BACNET) {
            SetWindowTextW(d, L"Запись в объект BACnet");
            std::wstring s2 = toW(t.deviceName);
            if (t.haveObject) s2 += L": " + toW(t.objectText);
            else              s2 += L" — выберите объект в окне данных, чтобы записать в него значение";
            setText(d, IDC_CMD_TARGET, s2);
            cbFillData(d, IDC_CMD_KIND, bacCmdList(t.haveObject, t.commandable),
                       t.haveObject ? PCMD_BAC_WRITE : PCMD_BAC_READ_OBJECTS);
            ShowWindow(GetDlgItem(d, IDC_CMD_SBO), SW_HIDE);
            // Приоритет есть только у BACnet — у остальных поле не нужно.
            setNum(d, IDC_CMD_PRIORITY, t.commandable ? 8 : 0);
        } else if (t.protocol == PROTO_EIP) {
            ShowWindow(GetDlgItem(d, IDC_CMD_PRIORITY), SW_HIDE);
            ShowWindow(GetDlgItem(d, IDC_CMD_PRIORITYLBL), SW_HIDE);
            ShowWindow(GetDlgItem(d, IDC_CMD_SBO), SW_HIDE);
            SetWindowTextW(d, L"Команда прибору EtherNet/IP");
            std::wstring s2 = toW(t.deviceName);
            if (t.havePoint) s2 += L": " + toW(t.pointText);
            else s2 += L" — выберите точку в окне данных, чтобы прочитать или записать её";
            setText(d, IDC_CMD_TARGET, s2);
            cbFillData(d, IDC_CMD_KIND, eipCmdList(t.havePoint, t.pointWritable),
                       t.havePoint ? (t.pointWritable ? PCMD_EIP_WRITE : PCMD_EIP_READ)
                                   : PCMD_EIP_IDENTITY);
        } else if (t.protocol == PROTO_MBUS) {
            ShowWindow(GetDlgItem(d, IDC_CMD_PRIORITY), SW_HIDE);
            ShowWindow(GetDlgItem(d, IDC_CMD_PRIORITYLBL), SW_HIDE);
            SetWindowTextW(d, L"Команда прибору M-Bus");
            std::wstring s = toW(t.deviceName);
            if (t.haveRecord) s += L": запись " + fmt(L"%u", unsigned(t.record + 1)) + L" — " + toW(t.recordText);
            else              s += L" — выберите запись в окне данных, чтобы записать в неё значение";
            setText(d, IDC_CMD_TARGET, s);
            cbFillData(d, IDC_CMD_KIND, mbusCmdList(t.haveRecord),
                       t.haveRecord ? PCMD_MBUS_WRITE : PCMD_MBUS_SET_ADDRESS);
            ShowWindow(GetDlgItem(d, IDC_CMD_SBO), SW_HIDE);
        } else {
            ShowWindow(GetDlgItem(d, IDC_CMD_PRIORITY), SW_HIDE);
            ShowWindow(GetDlgItem(d, IDC_CMD_PRIORITYLBL), SW_HIDE);
            SetWindowTextW(d, L"Команда МЭК 60870-5");
            std::wstring s = fmt(L"Станция %u, IOA %u", unsigned(t.commonAddress), unsigned(t.ioa));
            if (!t.pointName.empty()) s += L" (" + toW(t.pointName) + L")";
            s += L", точка " + toW(iec::typeName(t.pointType));
            setText(d, IDC_CMD_TARGET, s);
            const uint8_t def = iec::commandTypeFor(t.pointType);
            cbFillData(d, IDC_CMD_KIND, iecCmdList(), def ? int(def) : int(iec::C_SC_NA_1));
        }
        cmdSync(d, ctx);
        SetTimer(d, kCmdTimer, 300, nullptr);
        return TRUE;
    }
    case WM_TIMER:
        if (w == kCmdTimer) cmdShowStatus(d, ctx);
        return TRUE;
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (HIWORD(w) == CBN_SELCHANGE && id == IDC_CMD_KIND) { cmdSync(d, ctx); return TRUE; }
        if (id == IDC_CMD_SEND || id == IDOK) {
            const CmdTarget& t = ctx->t;
            ProtoCommand c;
            c.deviceId = t.deviceId;
            const int k = int(cbSelData(d, IDC_CMD_KIND, 0));
            const std::wstring vt = getText(d, IDC_CMD_VALUE);
            if (t.protocol == PROTO_BACNET) {
                if (k == PCMD_BAC_READ_OBJECTS) {
                    c.kind = PCMD_BAC_READ_OBJECTS;
                } else {
                    c.kind = PCMD_BAC_WRITE;
                    c.objectId = t.objectId;
                    c.relinquish = (k == -PCMD_BAC_WRITE);
                    const long long pr = getNum(d, IDC_CMD_PRIORITY, 0);
                    if (pr < 0 || pr > 16) {
                        messageError(d, L"Приоритет — от 1 до 16; 0 означает «без приоритета» "
                                        L"(для BACnet это то же, что 16).");
                        return TRUE;
                    }
                    c.priority = uint8_t(pr);
                    if (!c.relinquish) {
                        if (!parseValue(vt, FMT_DOUBLE, c.value)) {
                            messageError(d, L"Значение — число.");
                            return TRUE;
                        }
                        const uint16_t ot = bac::objType(t.objectId);
                        if (bacIsBinary(ot) && c.value != 0 && c.value != 1) {
                            messageError(d, L"У двоичного объекта значение 0 или 1.");
                            return TRUE;
                        }
                        if (bacIsMultistate(ot) &&
                            (c.value < 1 || c.value > double(t.states) ||
                             c.value != std::floor(c.value))) {
                            messageError(d, fmt(L"У многопозиционного объекта состояние 1…%u.",
                                                unsigned(t.states)));
                            return TRUE;
                        }
                    }
                }
            } else if (t.protocol == PROTO_EIP) {
                c.kind = k;
                c.record = t.point;
                if (k == PCMD_EIP_WRITE) {
                    if (!parseValue(vt, FMT_DOUBLE, c.value)) {
                        messageError(d, L"Значение — число.");
                        return TRUE;
                    }
                }
            } else if (t.protocol == PROTO_MBUS) {
                c.kind = k;
                c.record = t.record;
                if (k == PCMD_MBUS_WRITE) {
                    const mbus::VifKind vk = mbus::vifInfo(t.vif).kind;
                    if (vk == mbus::VK_DATE || vk == mbus::VK_DATETIME) {
                        if (!parseDateText(vt, c.value) || vt.empty()) {
                            messageError(d, L"Дата — ГГГГ-ММ-ДД или ГГГГ-ММ-ДД ЧЧ:ММ.");
                            return TRUE;
                        }
                    } else if (!parseValue(vt, FMT_DOUBLE, c.value)) {
                        messageError(d, L"Значение — число в показываемых единицах.");
                        return TRUE;
                    }
                } else if (k == PCMD_MBUS_SET_ADDRESS) {
                    const long long na = parseNum(vt, -1);
                    if (na < 0 || na > 250) { messageError(d, L"Первичный адрес — от 0 до 250."); return TRUE; }
                    c.newAddress = uint8_t(na);
                }
            } else {
                c.kind = PCMD_IEC_COMMAND;
                c.commonAddress = t.commonAddress;
                c.ioa = t.ioa;
                c.type = uint8_t(k);
                c.selectFirst = getCheck(d, IDC_CMD_SBO);
                std::string err;
                if (!iec::commandValueParse(c.type, toU8(vt), c.intValue, c.floatValue, err)) {
                    messageError(d, toW(err));
                    return TRUE;
                }
            }
            std::string err;
            App& a = App::get();
            const int qid = a.engine ? a.engine->queueCommand(t.linkId, c, err) : 0;
            if (!qid) { messageError(d, toW(err)); return TRUE; }
            ctx->lastId = qid;
            setText(d, IDC_CMD_STATUS, L"Ждём: в очереди");
            return TRUE;
        }
        if (id == IDCANCEL) {
            KillTimer(d, kCmdTimer);
            EndDialog(d, IDCANCEL);
            return TRUE;
        }
        break;
    }
    default: break;
    }
    return FALSE;
}

void dlgCommand(HWND parent, const CmdTarget& t) {
    CmdCtx ctx{t, 0};
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_CMD), parent, cmdProc, LPARAM(&ctx));
}

// ===========================================================================
// Имя проекта видно в дереве и в заголовке окна, поэтому переименование живёт
// здесь же, рядом со сведениями о файле и составе.
static INT_PTR CALLBACK projectProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* p = reinterpret_cast<Project*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    switch (m) {
    case WM_INITDIALOG: {
        p = reinterpret_cast<Project*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(p));
        std::lock_guard g(p->cfgMtx);
        setText(d, IDC_PRJ_TITLE, toW(p->title));
        setText(d, IDC_PRJ_FILE, p->fileName.empty() ? L"(проект ещё не сохранён)"
                                                     : toW(p->fileName));
        setText(d, IDC_PRJ_STATS,
                fmt(L"каналов %u, устройств %u, опросов %u, записей %u",
                    unsigned(p->links.size()), unsigned(p->devices.size()),
                    unsigned(p->polls.size()), unsigned(p->writes.size())));
        SendMessageW(GetDlgItem(d, IDC_PRJ_TITLE), EM_SETSEL, 0, -1);
        SetFocus(GetDlgItem(d, IDC_PRJ_TITLE));
        return FALSE;          // фокус расставили сами
    }
    case WM_COMMAND:
        if (LOWORD(w) == IDOK) {
            std::wstring t = getText(d, IDC_PRJ_TITLE);
            while (!t.empty() && iswspace(t.front())) t.erase(t.begin());
            while (!t.empty() && iswspace(t.back())) t.pop_back();
            if (t.empty()) {
                messageError(d, L"Название проекта не может быть пустым.");
                return TRUE;
            }
            {
                Project::Edit edit(*p);
                p->title = toU8(t);
                p->dirty = true;
            }
            EndDialog(d, IDOK);
            return TRUE;
        }
        if (LOWORD(w) == IDCANCEL) { EndDialog(d, IDCANCEL); return TRUE; }
        break;
    default:
        break;
    }
    return FALSE;
}

bool dlgProject(HWND parent, Project& p) {
    return DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_PROJECT), parent,
                           projectProc, LPARAM(&p)) == IDOK;
}

// ===========================================================================
static INT_PTR CALLBACK aboutProc(HWND d, UINT m, WPARAM w, LPARAM) {
    if (m == WM_COMMAND && (LOWORD(w) == IDOK || LOWORD(w) == IDCANCEL)) {
        EndDialog(d, IDOK);
        return TRUE;
    }
    return (m == WM_INITDIALOG) ? TRUE : FALSE;
}

// ===========================================================================
//                    Modbus Plus: поиск узлов
// ===========================================================================
// Поиск ведёт MbPlusScanner в своём потоке; диалог раз в полсекунды берёт
// снимок и дописывает находки и журнал. Имя узла берётся из проекта: если у
// канала-мастера такой же адаптер и маршрут или у слейва виртуальной сети такой
// же адрес узла, показываются имена канала и его устройств. Своих имён у узлов
// Modbus Plus нет — в сети ходят только адреса.
struct MbpScanCtx {
    int    linkId = 0;
    MbPlusScanner scanner;
    size_t shown = 0;     // находок уже в списке
    size_t logged = 0;    // строк журнала уже показано
};

static constexpr UINT_PTR kMbpScanTimer = 1;

static bool mbpRouteEquals(const uint8_t cfgRoute[5], const std::vector<uint8_t>& route) {
    for (size_t k = 0; k < 5; ++k) {
        const uint8_t want = k < route.size() ? route[k] : 0;
        if (cfgRoute[k] != want) return false;
    }
    return true;
}

static std::wstring mbpNameFor(int adapter, const std::vector<uint8_t>& route) {
    App& a = App::get();
    std::wstring names;
    auto addName = [&](const std::string& n) {
        if (n.empty()) return;
        const std::wstring w = toW(n);
        if (names.find(w) != std::wstring::npos) return;
        if (!names.empty()) names += L", ";
        names += w;
    };
    std::lock_guard g(a.proj.cfgMtx);
    for (const LinkConfig& l : a.proj.links) {
        if (l.kind != LINK_MBPLUS) continue;
        const bool virt = mbPlusIsVirtual(l.mbplus);
        if (virt != (adapter < 0)) continue;
        if (!virt && l.mbplus.adapter != adapter) continue;
        bool match = false;
        if (l.role == ROLE_MASTER) {
            match = mbpRouteEquals(l.mbplus.route, route);
        } else if (virt && !route.empty()) {
            // Слейв виртуальной сети: его адрес и путь — это «узел.путь» мастера;
            // маршрут из одного числа значит путь 1.
            const uint8_t path = route.size() >= 2 ? route[1] : 1;
            match = l.mbplus.virtualNode == route[0] && l.mbplus.slavePath == path &&
                    route.size() <= 2;
        }
        if (!match) continue;
        addName(l.name);
        for (const auto& d : a.proj.devices)
            if (d->linkId == l.id) addName(d->name);
    }
    return names;
}

static void mbpScanRefresh(HWND d, MbpScanCtx* ctx) {
    MbPlusScanner::Snapshot s;
    ctx->scanner.snapshot(s);
    setText(d, IDC_MPS_PROGRESS, toW(s.progress));
    EnableWindow(GetDlgItem(d, IDC_MPS_START), !s.running);
    EnableWindow(GetDlgItem(d, IDC_MPS_STOP), s.running);
    static const int inputs[] = {IDC_MPS_ADAPTER, IDC_MPS_VIA, IDC_MPS_FROM, IDC_MPS_TO,
                                 IDC_MPS_FC, IDC_MPS_ADDR, IDC_MPS_TIMEOUT, IDC_MPS_DISCOVER};
    for (int id : inputs) EnableWindow(GetDlgItem(d, id), !s.running);

    const int adapter = cbSelData(d, IDC_MPS_ADAPTER, 0);
    HWND lv = GetDlgItem(d, IDC_MPS_LIST);
    for (size_t i = ctx->shown; i < s.found.size(); ++i) {
        const MbPlusFound& f = s.found[i];
        LVITEMW it{};
        it.mask = LVIF_TEXT;
        it.iItem = int(i);
        std::wstring route = toW(mbPlusRouteString(f.route));
        it.pszText = const_cast<wchar_t*>(route.c_str());
        ListView_InsertItem(lv, &it);
        std::wstring answer = toW(f.answer);
        ListView_SetItemText(lv, int(i), 2, const_cast<wchar_t*>(answer.c_str()));
        std::wstring ms = fmt(L"%u", unsigned(f.ms));
        ListView_SetItemText(lv, int(i), 3, const_cast<wchar_t*>(ms.c_str()));
        std::wstring name = mbpNameFor(adapter, f.route);
        ListView_SetItemText(lv, int(i), 4, const_cast<wchar_t*>(name.c_str()));
        ctx->shown = i + 1;
    }
    // Кем узел оказался, выясняется позже — когда за ним поискали. Поэтому
    // колонки «что» и «за ним» обновляются у всех строк.
    for (size_t i = 0; i < s.found.size() && i < ctx->shown; ++i) {
        const MbPlusFound& f = s.found[i];
        const wchar_t* kind = f.kind == MbPlusFound::BRIDGE ? L"мост"
                            : f.kind == MbPlusFound::HOSTPATHS ? L"хост-адаптер (пути 1…8)"
                                                                : L"узел";
        ListView_SetItemText(lv, int(i), 1, const_cast<wchar_t*>(kind));
        std::wstring behind;
        for (int n : f.behind) behind += (behind.empty() ? L"" : L", ") + fmt(L"%d", n);
        ListView_SetItemText(lv, int(i), 5, const_cast<wchar_t*>(behind.c_str()));
    }

    if (s.log.size() > ctx->logged) {
        HWND ed = GetDlgItem(d, IDC_MPS_LOG);
        std::wstring add;
        for (size_t i = ctx->logged; i < s.log.size(); ++i) add += toW(s.log[i]) + L"\r\n";
        ctx->logged = s.log.size();
        const int len = GetWindowTextLengthW(ed);
        SendMessageW(ed, EM_SETSEL, WPARAM(len), LPARAM(len));
        SendMessageW(ed, EM_REPLACESEL, FALSE, LPARAM(add.c_str()));
    }
}

static INT_PTR CALLBACK mbpScanProc(HWND d, UINT m, WPARAM w, LPARAM l) {
    auto* ctx = reinterpret_cast<MbpScanCtx*>(GetWindowLongPtrW(d, GWLP_USERDATA));
    App& a = App::get();
    switch (m) {
    case WM_INITDIALOG: {
        ctx = reinterpret_cast<MbpScanCtx*>(l);
        SetWindowLongPtrW(d, GWLP_USERDATA, LONG_PTR(ctx));

        int adapter = 0;
        uint8_t unitId = 1;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const LinkConfig* lc = a.proj.findLink(ctx->linkId);
            if (lc && lc->kind == LINK_MBPLUS) {
                adapter = mbPlusIsVirtual(lc->mbplus) ? kMbPlusVirtualAdapter : lc->mbplus.adapter;
                unitId = lc->mbplus.unitId;
            }
        }
        std::vector<std::pair<std::wstring, int>> adapters;
        adapters.push_back({L"Виртуальная сеть", kMbPlusVirtualAdapter});
        for (int i = 0; i < 8; ++i) adapters.push_back({fmt(L"Устройство MBX %d", i), i});
        cbFillData(d, IDC_MPS_ADAPTER, adapters, adapter);
        (void)unitId;

        std::vector<std::pair<std::wstring, int>> fcs = {
            {L"03 — регистры хранения", FC_READ_HOLDING},
            {L"04 — регистры ввода", FC_READ_INPUT},
            {L"01 — катушки", FC_READ_COILS},
            {L"02 — дискретные входы", FC_READ_DISCRETE_INPUTS},
            {L"08 — возврат данных запроса", FC_DIAGNOSTICS},
        };
        cbFillData(d, IDC_MPS_FC, fcs, FC_READ_HOLDING);
        setNum(d, IDC_MPS_FROM, 1);
        setNum(d, IDC_MPS_TO, 64);
        setNum(d, IDC_MPS_ADDR, 0);
        setNum(d, IDC_MPS_TIMEOUT, 1000);

        HWND lv = GetDlgItem(d, IDC_MPS_LIST);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        themeExplorer(lv);
        const wchar_t* cols[] = {L"Маршрут", L"Что", L"Ответ", L"мс", L"Имя в проекте", L"За ним"};
        const int widths[]    = {70, 110, 200, 40, 160, 150};
        for (int i = 0; i < 6; ++i) {
            LVCOLUMNW c{};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = const_cast<wchar_t*>(cols[i]);
            c.cx = widths[i];
            ListView_InsertColumn(lv, i, &c);
        }
        applyFont(GetDlgItem(d, IDC_MPS_LOG));
        mbpScanRefresh(d, ctx);
        SetTimer(d, kMbpScanTimer, 500, nullptr);
        return TRUE;
    }
    case WM_TIMER:
        if (w == kMbpScanTimer && ctx) mbpScanRefresh(d, ctx);
        return TRUE;
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == IDC_MPS_START && ctx) {
            MbPlusScanOptions o;
            o.base.adapter = cbSelData(d, IDC_MPS_ADAPTER, 0);
            {
                // Виртуальная сеть и подпись — как у канала проекта, если он есть.
                std::lock_guard g(a.proj.cfgMtx);
                const LinkConfig* lc = a.proj.findLink(ctx->linkId);
                if (lc && lc->kind == LINK_MBPLUS) {
                    o.base.netHost = lc->mbplus.netHost;
                    o.base.netPort = lc->mbplus.netPort;
                    o.base.unitId  = lc->mbplus.unitId;
                    o.base.programPath = lc->mbplus.programPath;
                }
            }
            // Маршрут до моста: «8» или «8.3» — до четырёх переходов.
            std::wstring via = getText(d, IDC_MPS_VIA);
            std::wstring cur;
            auto flush = [&]() -> bool {
                if (cur.empty()) return true;
                const long long v = parseNum(cur, -1);
                cur.clear();
                if (v < 1 || v > 64) return false;
                o.via.push_back(uint8_t(v));
                return true;
            };
            bool viaOk = true;
            for (wchar_t c : via) {
                if (c == L'.' || c == L' ' || c == L',') { if (!flush()) viaOk = false; }
                else cur += c;
            }
            if (!flush()) viaOk = false;
            if (!viaOk) {
                messageError(d, L"Маршрут до моста — адреса узлов 1…64 через точку, например 8.3.");
                return TRUE;
            }
            o.from = int(getNum(d, IDC_MPS_FROM, 1));
            o.to   = int(getNum(d, IDC_MPS_TO, 64));
            o.fc   = uint8_t(cbSelData(d, IDC_MPS_FC, FC_READ_HOLDING));
            o.addr = uint16_t(getNum(d, IDC_MPS_ADDR, 0));
            o.count = 1;
            o.timeoutMs = int(getNum(d, IDC_MPS_TIMEOUT, 1000));
            if (o.timeoutMs < 50) o.timeoutMs = 50;
            o.discover = getCheck(d, IDC_MPS_DISCOVER);

            ListView_DeleteAllItems(GetDlgItem(d, IDC_MPS_LIST));
            setText(d, IDC_MPS_LOG, L"");
            ctx->shown = 0;
            ctx->logged = 0;
            std::string err;
            if (!ctx->scanner.start(o, err)) messageError(d, toW(err));
            else logAdd(fmt(L"Поиск узлов Modbus Plus: адреса %d…%d%s%s", o.from, o.to,
                            o.via.empty() ? L"" : L", за мостом ",
                            o.via.empty() ? L"" : toW(mbPlusRouteString(o.via)).c_str()));
            mbpScanRefresh(d, ctx);
            return TRUE;
        }
        if (id == IDC_MPS_STOP && ctx) {
            ctx->scanner.cancel();
            return TRUE;
        }
        if (id == IDCANCEL) {
            if (ctx) {
                ctx->scanner.cancel();
                MbPlusScanner::Snapshot s;
                ctx->scanner.snapshot(s);
                if (!s.found.empty()) {
                    std::wstring line = L"Поиск узлов Modbus Plus: нашлось ";
                    for (size_t i = 0; i < s.found.size(); ++i) {
                        const MbPlusFound& f = s.found[i];
                        if (i) line += L", ";
                        line += (f.kind == MbPlusFound::BRIDGE ? L"мост " : L"узел ") +
                                toW(mbPlusRouteString(f.route));
                        const std::wstring name = mbpNameFor(cbSelData(d, IDC_MPS_ADAPTER, 0),
                                                             f.route);
                        if (!name.empty()) line += L" (" + name + L")";
                    }
                    logAdd(line);
                }
            }
            KillTimer(d, kMbpScanTimer);
            EndDialog(d, IDCANCEL);
            return TRUE;
        }
        break;
    }
    case WM_DESTROY:
        KillTimer(d, kMbpScanTimer);
        break;
    default:
        break;
    }
    return FALSE;
}

void dlgMbpScan(HWND parent, int linkId) {
    MbpScanCtx ctx;
    ctx.linkId = linkId;
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_MBPSCAN), parent, mbpScanProc,
                    LPARAM(&ctx));
    // Деструктор сканера дождётся потока: самое большее — один тайм-аут пробы.
}

void dlgAbout(HWND parent) {
    DialogBoxParamW(App::get().hInst, MAKEINTRESOURCEW(IDD_ABOUT), parent, aboutProc, 0);
}

}  // namespace ui
