// Общие объявления интерфейса: состояние приложения, вспомогательные функции
// и точки входа отдельных панелей.
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#  define WIN32_LEAN_AND_MEAN
#endif
#ifndef UNICODE
#  define UNICODE
#endif
#ifndef _UNICODE
#  define _UNICODE
#endif

#include <windows.h>
#include <commctrl.h>

#include "../core/engine.h"
#include "../core/project.h"
#include "theme.h"

#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ui {

using namespace mb;

// ---------------------------------------------------------- Преобразования --
std::wstring toW(const std::string& s);
std::string  toU8(const std::wstring& s);
std::wstring fmt(const wchar_t* f, ...);

// -------------------------------------------------------- Состояние выбора --
enum SelKind {
    SEL_NONE = 0, SEL_ROOT, SEL_LINK, SEL_DEVICE, SEL_TABLE, SEL_POLL, SEL_WRITE,
    // Точки МЭК 60870-5 устройства. Отдельный вид выбора, а не пятая таблица:
    // у точек своя адресация (IOA), свои типы, качество и метки времени, и
    // втискивать их в таблицу регистров значило бы врать о том, что это одно и
    // то же.
    SEL_IECPOINTS,
    SEL_MBUSRECORDS,
    // Объекты BACnet устройства — тоже свой вид выбора: у них свой адрес
    // (тип и номер), свои единицы и массив приоритетов.
    SEL_BACOBJECTS,
    // Точки EtherNet/IP устройства: атрибуты CIP, места в сборках и теги
    // Logix. Адресация у каждого вида своя, и к таблице регистров она не
    // сводится — поэтому свой вид выбора.
    SEL_EIPPOINTS,
};

struct Selection {
    SelKind kind = SEL_NONE;
    int     linkId = 0;
    int     deviceId = 0;
    int     pollId = 0;
    int     writeId = 0;
    Table   table = TBL_HOLDING;
};

// ----------------------------------------------------------------- App ------
struct App {
    HINSTANCE hInst = nullptr;
    HWND      hMain = nullptr;
    HWND      hStatus = nullptr;
    HWND      hRebar = nullptr;
    HWND      hToolbar = nullptr;
    HFONT     hFont = nullptr;
    HFONT     hFontMono = nullptr;

    Project                 proj;
    std::unique_ptr<Engine> engine;
    Selection               sel;

    // Настройки отображения
    bool      showDecode   = true;    // расшифровка кадров в мониторе
    bool      autoScrollMon = true;
    bool      plcAddresses = false;   // адреса с единицы (40001) вместо 0
    bool      showQuality  = true;    // колонка «Качество»
    int       themeMode    = 0;       // 0 — как в системе, 1 — светлая, 2 — тёмная
    bool      showTime     = true;    // колонка «Время»
    Format    gridFormat   = FMT_UNSIGNED;
    ByteOrder gridOrder    = BO_BIG;
    UINT      refreshMs    = 200;

    std::wstring iniPath;   // файл настроек рядом с exe

    static App& get();
};

// ------------------------------------------------------------- Утилиты ------
void   setStatusText(int part, const std::wstring& s);
void   messageError(HWND parent, const std::wstring& text);
void   messageInfo(HWND parent, const std::wstring& text);
bool   askYesNo(HWND parent, const std::wstring& text);
// Шрифты, DPI, палитра, значки и рисование — src/ui/theme.h.

// ------------------------------------------------------------ Оформление ----
// Перечитать тему (светлая/тёмная/контрастная), пересоздать значки и
// перерисовать всё окно MBVSim. Зовётся при WM_SETTINGCHANGE / WM_THEMECHANGED и
// из «Вид → Тема». Сама палитра — theme.h.
void paletteReload();

// Адрес для отображения с учётом режима «PLC Addresses (Base 1)».
std::wstring formatAddress(Table t, uint32_t addr, bool plcBase1);
// Значение регистра(ов) в выбранном формате.
std::wstring formatValue(const uint16_t* regs, int count, Format f, ByteOrder o);
// Разбор введённого пользователем значения.
bool parseValue(const std::wstring& s, Format f, double& out);

// ------------------------------------------------------------- Панели -------
// Каждая панель — обычное дочернее окно. Функции создают его и возвращают HWND.
HWND createTreePanel(HWND parent);
HWND createGridPanel(HWND parent);
HWND createMonitorPanel(HWND parent);
HWND createEventsPanel(HWND parent);
HWND createLogPanel(HWND parent);
HWND createPropsPanel(HWND parent);

void treeRebuild();
void treeSelect(const Selection& s);
void gridRefresh(bool structureChanged);
void gridEditCancel();       // закрыть правку значения в ячейке
void gridEditSelected();     // открыть правку значения в текущей строке
int  gridFocusedIndex();     // номер точки/записи в текущей строке, -1 — нет
// Адреса выделенных строк окна данных (или текущей, если выделения нет).
std::vector<uint32_t> gridSelectedAddresses();
Table gridTable();           // таблица, которую показывает окно данных
bool gridHasFocus();         // работает ли пользователь сейчас в окне данных
void gridEditAddress();      // правка адреса в ячейке
void gridEditComment();      // правка комментария в ячейке
// Разложение слова на биты: строка значения раскрывается на шестнадцать строк.
bool gridCanToggleBits();
bool gridBitsExpanded();
void gridToggleBits();
// Тип или порядок байт: применить к выделенным значениям листа или опроса
// (то же, что выбор в списках над таблицей). Зовётся и из меню «Вид».
void gridSetFormat(Format f);
void gridSetOrder(ByteOrder o);
// Окно данных показывает регистры со словами: лист 3x/4x или опрос 03/04.
bool gridShowsRegisters();
// Свойства значения и «Биты слова» для строки окна опроса (F4 и F3).
void gridPollRegisterProps();
void gridPollWordBits();
// То же для определения записи: значения лежат в проекте, а не в приборе.
void gridWriteRegisterProps();
void gridWriteWordBits();
void monitorRefresh();
void eventsRefresh();
void propsRefresh();
void logAdd(const std::wstring& s);
void monitorClear();        // очистить журнал обмена и окно монитора
void panelsTick();          // периодическое обновление по таймеру
// Клавиши главного цикла сообщений, которые панели обрабатывают сами: Enter в
// дереве (свойства узла) и в таблице данных (правка значения). true — клавиша
// обработана, дальше её передавать не нужно.
bool panelsPreTranslate(const MSG& msg);
// Del как команда «Удалить» имеет смысл только в дереве проекта и в таблице
// данных; в поле ввода и в списках это обычная клавиша.
bool panelsWantDelete();
void panelsThemeChanged();  // тема сменилась: перекрасить списки, дерево, значки

// ------------------------------------------------------------- Диалоги -----
bool dlgLink(HWND parent, LinkConfig& cfg, bool isNew);
bool dlgDevice(HWND parent, SlaveDevice& dev, Project& proj, bool isNew);
bool dlgBlock(HWND parent, SlaveDevice& dev, Table& table, uint32_t& start, uint32_t& count);
// Свойства одного значения. addr — адрес, его можно изменить. false — отмена.
bool dlgRegister(HWND parent, SlaveDevice& dev, Table table, uint32_t& addr);
// Листы устройства: какие таблицы заведены.
bool dlgSheets(HWND parent, SlaveDevice& dev);
// Биты слова: разложение регистра (или каждого слова многорегистрового
// значения) на шестнадцать признаков с записью обратно. addr — начало
// значения. true — что-то записали.
bool dlgWordBits(HWND parent, SlaveDevice& dev, Table table, uint32_t addr);
// То же для значения, прочитанного мастером из чужого прибора. words — span
// слов значения (на входе — последние прочитанные, на выходе — что набрано).
// apply вызывается на «Применить» и «ОК» с новыми словами и должен отправить
// их в прибор; пустой apply — окно только для просмотра (входные регистры).
// true — запись отправлялась.
bool dlgWordBitsRemote(HWND parent, Table table, uint32_t addr, int span, uint16_t* words,
                       const std::wstring& comment,
                       const std::function<bool(const uint16_t* words, int span)>& apply,
                       const wchar_t* applyLabel = nullptr);
// Свойства значения окна опроса: тип, порядок байт и комментарий. Адрес
// показан, но не правится — он принадлежит диапазону опроса.
bool dlgPollRegister(HWND parent, Table table, uint32_t addr, Format& format, ByteOrder& order,
                     std::string& comment, const wchar_t* caption = nullptr);
bool dlgPoll(HWND parent, PollDef& p, Project& proj, bool isNew);
bool dlgWriteDef(HWND parent, WriteDef& w, Project& proj, bool isNew);
bool dlgWrite(HWND parent, App& app, const PollDef& p, uint16_t address, int count);
// Диалог закона симуляции: сохранить, удалить или отменить.
enum SimResult { SIM_CANCEL = 0, SIM_SAVE, SIM_REMOVE };
SimResult dlgSim(HWND parent, SimEntry& s, bool canRemove);
bool dlgFault(HWND parent, FaultConfig& f);
bool dlgSetValue(HWND parent, const std::wstring& caption, Format f, ByteOrder o,
                 double& value);
bool dlgIec104(HWND parent, IecConfig& cfg, Role role, ProtoKind proto);
bool dlgIecPoint(HWND parent, IecPoint& p, bool isNew);
bool dlgIecPoints(HWND parent, SlaveDevice& dev);
bool dlgMbusParams(HWND parent, MbusConfig& cfg, Role role);
bool dlgMbusRecord(HWND parent, MbusRecord& r);
bool dlgMbusRecords(HWND parent, SlaveDevice& dev);
void dlgMbusScan(HWND parent, int linkId);
// BACnet: параметры канала, прибор (объект Device), объект, список объектов,
// поиск приборов по Who-Is.
bool dlgBacnetParams(HWND parent, LinkConfig& cfg, Role role);
bool dlgBacDevice(HWND parent, BacDeviceInfo& info, Role role);
bool dlgBacObject(HWND parent, BacObject& o, bool isNew);
bool dlgBacObjects(HWND parent, SlaveDevice& dev, Role role);
void dlgBacScan(HWND parent, int linkId);
// EtherNet/IP: параметры канала, прибор (Identity и адрес), сборка, список
// сборок, точка, список точек, поиск приборов по ListIdentity.
bool dlgEipParams(HWND parent, LinkConfig& cfg, Role role);
bool dlgEipDevice(HWND parent, EipDeviceInfo& info, Role role);
bool dlgEipAssembly(HWND parent, EipAssembly& a, bool isNew);
bool dlgEipAssemblies(HWND parent, std::vector<EipAssembly>& asms, const EipPointTable& pts);
bool dlgEipPoint(HWND parent, EipPoint& p, const std::vector<EipAssembly>& asms, bool isNew);
bool dlgEipPoints(HWND parent, SlaveDevice& dev, Role role);
void dlgEipScan(HWND parent, int linkId);
void dlgMbpScan(HWND parent, int linkId);   // поиск узлов Modbus Plus
// Собрать список COM-портов в фоне (диалог канала берёт его из кэша).
void portsRefreshAsync();

// Куда и чем командовать из окна мастера.
struct CmdTarget {
    int         linkId   = 0;
    int         deviceId = 0;
    ProtoKind   protocol = PROTO_MODBUS;
    std::string deviceName;
    // МЭК: точка, в которую идёт команда
    uint16_t    commonAddress = 1;
    uint32_t    ioa       = 0;
    uint8_t     pointType = 0;
    std::string pointName;
    // M-Bus: запись (если выбрана) и прибор
    bool        haveRecord = false;
    size_t      record     = 0;
    uint8_t     vif        = 0;
    uint8_t     dataCode   = 0;
    std::string recordText;
    uint8_t     unitId     = 0;
    // BACnet: объект, в который идёт запись, и что он собой представляет.
    bool        haveObject = false;
    uint32_t    objectId   = 0;
    std::string objectText;
    bool        commandable = false;
    uint32_t    states     = 0;
    // EtherNet/IP: точка, в которую идёт запись (её номер в списке устройства).
    bool        havePoint  = false;
    size_t      point      = 0;
    std::string pointText;
    bool        pointWritable = false;
};
void dlgCommand(HWND parent, const CmdTarget& t);
bool dlgProject(HWND parent, Project& p);
void dlgAbout(HWND parent);

// --------------------------------------------------------- Команды меню -----
void cmdNewProject();
void cmdOpenProject();
bool cmdSaveProject(bool saveAs);
void cmdAddLink();
void cmdAddDevice();
void cmdAddPoll();
void cmdAddWriteDef();
void cmdSendWriteDef();
void cmdEditSelected();
void cmdDeleteSelected();
void cmdStartSelected();
void cmdStopSelected();
void cmdStartAll();
void cmdStopAll();
void cmdResetCounters();
void cmdInterrogate();
void cmdExportCsv();
void cmdImportCsv();
void cmdExportTraffic();
void cmdImportModbusFile();
void cmdAddBlock();
void cmdSheets();            // какие листы есть у устройства
void cmdDeleteRegisters();   // удалить выбранные регистры
void cmdRegisterProps();     // свойства регистра: адрес, тип, порядок, комментарий
void cmdWordBits();          // биты слова: разложить регистр на биты и записать
void cmdEditSim();
void cmdEditIecPoints();
void cmdEditMbusRecords();
void cmdEditBacObjects();
void cmdBacScan();
void cmdEditEipPoints();
void cmdEipScan();
void cmdMbpScan();
void cmdMbusScan();
bool cmdCanSendCommand();    // выбран мастер МЭК или M-Bus, которому можно командовать
void cmdSendCommand();
void cmdEditFault();
void cmdWriteDialog();
void cmdFillBlock();
void cmdClearDeviceData();
void cmdShowManual();
void cmdQuickStart();
void updateMenuState();
void updateTitle();      // заголовок окна: название проекта, файл, признак правок

// --------------------------------------------------------------- Проект ----
void projectDefaults();
bool projectLoad(const std::wstring& path, std::wstring& err);

}  // namespace ui
