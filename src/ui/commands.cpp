// Команды меню и панели инструментов: работа с проектом, объектами и обменом.
#include "../config/project_io.h"
#include "dock.h"
#include "resource.h"
#include "ui.h"

#include <algorithm>

#include <commdlg.h>
#include <shellapi.h>

#include <cstdio>

namespace ui {

extern DockHost g_dock;
extern int g_panelMon;

// ------------------------------------------------------- Диалоги файлов ----
static bool chooseFile(HWND parent, bool save, const wchar_t* filter, const wchar_t* defExt,
                       std::wstring& path) {
    wchar_t buf[MAX_PATH] = {0};
    if (!path.empty()) wcsncpy(buf, path.c_str(), MAX_PATH - 1);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = parent;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = defExt;
    ofn.Flags = OFN_EXPLORER | OFN_PATHMUSTEXIST | (save ? OFN_OVERWRITEPROMPT : OFN_FILEMUSTEXIST);
    const BOOL ok = save ? GetSaveFileNameW(&ofn) : GetOpenFileNameW(&ofn);
    if (!ok) return false;
    path = buf;
    return true;
}

// -------------------------------------------------------- Проект по умолчанию
void projectDefaults() {
    App& a = App::get();
    Project::Edit edit(a.proj);
    a.proj.clear();
    a.proj.title = "Новый проект";

    // Канал 1: TCP-сервер, эмуляция устройства — самый частый сценарий.
    a.proj.addDefaultLink();
    LinkConfig& l = a.proj.links.back();
    l.name = "Modbus TCP (сервер)";
    l.kind = LINK_TCP_SERVER;
    l.mode = MODE_TCP;
    l.role = ROLE_SLAVE;
    l.net.host = "0.0.0.0";
    l.net.port = 502;

    a.proj.addDefaultDevice(l.id);
    SlaveDevice* d = a.proj.devices.back().get();
    d->name = "Устройство 1";
    // Один лист с десятком регистров хранения: есть что показать и с чего
    // начать, а лишние таблицы, которых у прибора может не быть, пользователь
    // заведёт сам — «Правка → Листы устройства…».
    CellMeta m;
    for (int i = 0; i < 10; ++i) {
        d->defineValue(TBL_HOLDING, uint32_t(i), m);
        d->holding.set(uint16_t(i), uint16_t(i));
    }

    a.proj.dirty = false;
}

bool projectLoad(const std::wstring& path, std::wstring& errOut) {
    App& a = App::get();
    if (a.engine) a.engine->stopAll();
    std::string err;
    if (!loadProjectFile(a.proj, toU8(path), err)) {
        errOut = toW(err);
        return false;
    }
    // Автозапуск отмеченных каналов.
    std::vector<int> ids;
    {
        std::lock_guard g(a.proj.cfgMtx);
        for (const auto& l : a.proj.links)
            if (l.enabled && l.autoStart) ids.push_back(l.id);
    }
    for (int id : ids) {
        std::string e;
        if (a.engine && !a.engine->startLink(id, e))
            logAdd(L"Автозапуск канала не удался: " + toW(e));
    }
    logAdd(L"Проект загружен: " + path);
    return true;
}

// ================================================================ Файл ======
void cmdNewProject() {
    App& a = App::get();
    if (a.proj.dirty && !askYesNo(a.hMain, L"Текущий проект изменён. Создать новый без сохранения?"))
        return;
    if (a.engine) a.engine->stopAll();
    projectDefaults();
    treeRebuild();
    gridRefresh(true);
    propsRefresh();
    logAdd(L"Создан новый проект");
}

void cmdOpenProject() {
    App& a = App::get();
    if (a.proj.dirty && !askYesNo(a.hMain, L"Текущий проект изменён. Открыть другой без сохранения?"))
        return;
    std::wstring path;
    if (!chooseFile(a.hMain, false,
                    L"Проект MBVSim (*.mbv)\0*.mbv\0Все файлы\0*.*\0", L"mbv", path))
        return;
    std::wstring err;
    if (!projectLoad(path, err)) { messageError(a.hMain, err); return; }
    treeRebuild();
    gridRefresh(true);
    propsRefresh();
}

bool cmdSaveProject(bool saveAs) {
    App& a = App::get();
    std::wstring path = toW(a.proj.fileName);
    if (saveAs || path.empty()) {
        if (!chooseFile(a.hMain, true,
                        L"Проект MBVSim (*.mbv)\0*.mbv\0Все файлы\0*.*\0", L"mbv", path))
            return false;
    }
    std::string err;
    if (!saveProjectFile(a.proj, toU8(path), err)) {
        messageError(a.hMain, toW(err));
        return false;
    }
    a.proj.fileName = toU8(path);
    a.proj.dirty = false;
    logAdd(L"Проект сохранён: " + path);
    return true;
}

void cmdImportModbusFile() {
    App& a = App::get();
    std::wstring path;
    if (!chooseFile(a.hMain, false,
                    L"Файлы Modbus Poll / Modbus Slave (*.mbp;*.mbs)\0*.mbp;*.mbs\0"
                    L"Текстовые выгрузки (*.csv;*.txt)\0*.csv;*.txt\0Все файлы\0*.*\0",
                    L"mbp", path))
        return;
    ImportReport rep;
    std::string err;
    Project::Edit edit(a.proj);
    if (!importModbusToolFile(a.proj, toU8(path), rep, err)) {
        messageError(a.hMain, toW(err));
        return;
    }
    a.proj.dirty = true;
    edit.lk.unlock();
    treeRebuild();
    gridRefresh(true);
    const std::wstring msg = fmt(L"Импортировано: каналов %d, устройств %d, опросов %d, блоков %d.\n\n%s",
                                 rep.links, rep.devices, rep.polls, rep.blocks, toW(rep.note).c_str());
    messageInfo(a.hMain, msg);
    logAdd(L"Импорт из " + path);
}

void cmdExportCsv() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) {
        messageInfo(a.hMain, L"Выберите устройство в дереве проекта.");
        return;
    }
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    std::wstring path = toW(d->name) + L".csv";
    if (!chooseFile(a.hMain, true, L"CSV (*.csv)\0*.csv\0Все файлы\0*.*\0", L"csv", path)) return;
    std::string err;
    if (!exportDeviceCsv(*d, toU8(path), err)) { messageError(a.hMain, toW(err)); return; }
    logAdd(L"Регистры выгружены в " + path);
}

void cmdImportCsv() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) {
        messageInfo(a.hMain, L"Выберите устройство в дереве проекта.");
        return;
    }
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    std::wstring path;
    if (!chooseFile(a.hMain, false, L"CSV (*.csv)\0*.csv\0Все файлы\0*.*\0", L"csv", path)) return;
    std::string err;
    int n = 0;
    if (!importDeviceCsv(*d, toU8(path), err, n)) { messageError(a.hMain, toW(err)); return; }
    a.proj.dirty = true;
    treeRebuild();
    gridRefresh(true);
    messageInfo(a.hMain, fmt(L"Загружено значений: %d", n));
}

void cmdExportTraffic() {
    App& a = App::get();
    std::wstring path = L"traffic.txt";
    if (!chooseFile(a.hMain, true, L"Текстовый файл (*.txt)\0*.txt\0Все файлы\0*.*\0", L"txt", path))
        return;
    std::string err;
    if (!exportTrafficText(a.proj.traffic, toU8(path), a.showDecode, err)) {
        messageError(a.hMain, toW(err));
        return;
    }
    logAdd(L"Журнал обмена выгружен в " + path);
}

// ============================================================== Объекты =====
void cmdAddLink() {
    App& a = App::get();
    LinkConfig cfg;
    cfg.name = "Канал";
    if (!dlgLink(a.hMain, cfg, true)) return;
    {
        Project::Edit edit(a.proj);
        cfg.id = a.proj.nextLinkId();
        a.proj.links.push_back(cfg);
        a.proj.dirty = true;
    }
    treeRebuild();
    logAdd(L"Добавлен канал: " + toW(cfg.name));
}

void cmdAddDevice() {
    App& a = App::get();
    int linkId = a.sel.linkId;
    {
        std::lock_guard g(a.proj.cfgMtx);
        LinkConfig* lc = a.proj.findLink(linkId);
        // У МЭК и M-Bus устройства есть и у мастера: картина станции, опрашиваемый прибор.
        if (!lc || (lc->role != ROLE_SLAVE && lc->protocol == PROTO_MODBUS)) {
            lc = nullptr;
            for (auto& l : a.proj.links) if (l.role == ROLE_SLAVE) { lc = &l; break; }
            if (!lc) {
                messageInfo(a.hMain, L"Сначала создайте канал с ролью slave.");
                return;
            }
            linkId = lc->id;
        }
    }
    SlaveDevice tmp;
    tmp.linkId = linkId;
    {
        std::lock_guard g(a.proj.cfgMtx);
        uint8_t u = 1;
        for (; u < 247; ++u) {
            bool busy = false;
            for (auto& e : a.proj.devices)
                if (e->unitId == u && (e->linkId == linkId || e->linkId < 0)) { busy = true; break; }
            if (!busy) break;
        }
        tmp.unitId = u;
        char b[48];
        std::snprintf(b, sizeof(b), "Устройство %u", unsigned(u));
        tmp.name = b;
    }
    if (!dlgDevice(a.hMain, tmp, a.proj, true)) return;
    {
        Project::Edit edit(a.proj);
        auto d = std::make_unique<SlaveDevice>();
        d->id = a.proj.nextDeviceId();
        d->name = tmp.name;
        d->unitId = tmp.unitId;
        d->linkId = tmp.linkId;
        d->enabled = tmp.enabled;
        d->strictAddress = tmp.strictAddress;
        d->allowBroadcast = tmp.allowBroadcast;
        d->exceptionStatus = tmp.exceptionStatus;
        d->serverIdString = tmp.serverIdString;
        d->runIndicator = tmp.runIndicator;
        d->deviceIdent = tmp.deviceIdent;
        d->defineBlock(TBL_HOLDING, 0, 10);
        a.proj.devices.push_back(std::move(d));
        a.proj.dirty = true;
    }
    treeRebuild();
    logAdd(L"Добавлено устройство: " + toW(tmp.name));
}

void cmdAddPoll() {
    App& a = App::get();
    PollDef p;
    {
        std::lock_guard g(a.proj.cfgMtx);
        LinkConfig* lc = a.proj.findLink(a.sel.linkId);
        if (!lc || lc->role != ROLE_MASTER) {
            lc = nullptr;
            for (auto& l : a.proj.links) if (l.role == ROLE_MASTER) { lc = &l; break; }
        }
        if (!lc) {
            messageInfo(a.hMain, L"Сначала создайте канал с ролью master.");
            return;
        }
        p.linkId = lc->id;
        char b[48];
        std::snprintf(b, sizeof(b), "Опрос %u", unsigned(a.proj.polls.size() + 1));
        p.name = b;
    }
    p.format = a.gridFormat;
    p.order = a.gridOrder;
    if (!dlgPoll(a.hMain, p, a.proj, true)) return;
    {
        Project::Edit edit(a.proj);
        p.id = a.proj.nextPollId();
        a.proj.polls.push_back(p);
        a.proj.pollStates.push_back(std::make_shared<PollState>());
        a.proj.dirty = true;
    }
    if (a.engine) a.engine->refreshConfig(p.linkId);
    treeRebuild();
    logAdd(L"Добавлен опрос: " + toW(p.name));
}

void cmdAddWriteDef() {
    App& a = App::get();
    WriteDef wd;
    {
        std::lock_guard g(a.proj.cfgMtx);
        LinkConfig* lc = a.proj.findLink(a.sel.linkId);
        if (!lc || lc->role != ROLE_MASTER) {
            lc = nullptr;
            for (auto& l : a.proj.links) if (l.role == ROLE_MASTER) { lc = &l; break; }
        }
        if (!lc) {
            messageInfo(a.hMain, L"Сначала создайте канал с ролью master.");
            return;
        }
        wd.linkId = lc->id;
        char b[48];
        std::snprintf(b, sizeof(b), "Запись %u", unsigned(a.proj.writes.size() + 1));
        wd.name = b;
    }
    wd.format = a.gridFormat;
    wd.order = a.gridOrder;
    wd.normalize();
    if (!dlgWriteDef(a.hMain, wd, a.proj, true)) return;
    {
        Project::Edit edit(a.proj);
        wd.id = a.proj.nextWriteId();
        a.proj.writes.push_back(wd);
        a.proj.writeStates.push_back(std::make_shared<WriteState>());
        a.proj.dirty = true;
    }
    if (a.engine) a.engine->refreshConfig(wd.linkId);
    a.sel.kind = SEL_WRITE;
    a.sel.linkId = wd.linkId;
    a.sel.writeId = wd.id;
    treeRebuild();
    gridRefresh(true);
    logAdd(L"Добавлено определение записи: " + toW(wd.name));
}

void cmdSendWriteDef() {
    App& a = App::get();
    if (a.sel.kind != SEL_WRITE) return;
    std::wstring name;
    int linkId = 0;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.writeIndexById(a.sel.writeId);
        if (idx < 0) return;
        name = toW(a.proj.writes[size_t(idx)].name);
        linkId = a.proj.writes[size_t(idx)].linkId;
    }
    if (!a.engine || !a.engine->triggerWrite(a.sel.writeId)) {
        messageError(a.hMain, L"Канал не запущен — отправить запись нельзя.");
        return;
    }
    (void)linkId;
    logAdd(L"Отправлено определение записи: " + name);
}

void cmdAddBlock() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) return;
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    Table t = (a.sel.kind == SEL_TABLE) ? a.sel.table : TBL_HOLDING;
    uint32_t start = 0, count = 10;
    if (!dlgBlock(a.hMain, *d, t, start, count)) return;
    a.proj.dirty = true;
    treeRebuild();
    gridRefresh(true);
    logAdd(fmt(L"Добавлен блок %s: адрес %u, количество %u", toW(tableName(t)).c_str(), start, count));
}

void cmdSheets() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) return;
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    if (!dlgSheets(a.hMain, *d)) return;
    a.proj.dirty = true;
    // Лист, на котором стояли, мог исчезнуть — возвращаемся к устройству.
    {
        std::lock_guard g(a.proj.cfgMtx);
        std::lock_guard dg(d->mtx);
        if (a.sel.kind == SEL_TABLE && !d->sheetExists(a.sel.table)) a.sel.kind = SEL_DEVICE;
    }
    treeRebuild();
    gridRefresh(true);
    logAdd(L"Состав листов устройства изменён");
}

// Свойства регистра: адрес, тип, порядок байт, комментарий.
void cmdRegisterProps() {
    App& a = App::get();
    // В окне опроса — то же окно, но свойства принадлежат определению опроса.
    if (a.sel.kind == SEL_POLL)  { gridPollRegisterProps(); return; }
    // В определении записи — тоже: свойства принадлежат определению.
    if (a.sel.kind == SEL_WRITE) { gridWriteRegisterProps(); return; }
    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE) return;
    const std::vector<uint32_t> sel = gridSelectedAddresses();
    if (sel.empty()) {
        messageInfo(a.hMain, L"Выберите регистр в окне данных.");
        return;
    }
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    const Table t = gridTable();
    uint32_t addr = sel.front();
    const uint32_t was = addr;
    if (!dlgRegister(a.hMain, *d, t, addr)) return;
    a.proj.dirty = true;
    treeRebuild();
    gridRefresh(true);
    if (addr != was)
        logAdd(fmt(L"Регистр %s перенесён на адрес %s", formatAddress(t, was, a.plcAddresses).c_str(),
                   formatAddress(t, addr, a.plcAddresses).c_str()));
    else
        logAdd(fmt(L"Изменены свойства регистра %s", formatAddress(t, addr, a.plcAddresses).c_str()));
}

// Биты слова: разложить выбранный регистр на шестнадцать признаков.
void cmdWordBits() {
    App& a = App::get();
    // В окне опроса биты пишутся в прибор, а не в таблицу программы.
    if (a.sel.kind == SEL_POLL)  { gridPollWordBits(); return; }
    // В определении записи биты меняют значение, которое будет отправлено.
    if (a.sel.kind == SEL_WRITE) { gridWriteWordBits(); return; }
    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE) return;
    const Table t = gridTable();
    if (SlaveDevice::isBitTable(t)) {
        messageInfo(a.hMain, L"Биты слова есть только у регистров: в таблицах 0x и 1x "
                             L"и так один бит на адрес.");
        return;
    }
    const std::vector<uint32_t> sel = gridSelectedAddresses();
    if (sel.empty()) {
        messageInfo(a.hMain, L"Выберите регистр в окне данных.");
        return;
    }
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    const uint32_t addr = sel.front();
    if (!dlgWordBits(a.hMain, *d, t, addr)) return;
    a.proj.dirty = true;
    gridRefresh(false);
    logAdd(fmt(L"Записаны биты регистра %s", formatAddress(t, addr, a.plcAddresses).c_str()));
}

// Удалить выбранные регистры — по одному или сколько выделено.
void cmdDeleteRegisters() {
    App& a = App::get();
    if (a.sel.kind != SEL_TABLE && a.sel.kind != SEL_DEVICE) return;
    const std::vector<uint32_t> sel = gridSelectedAddresses();
    if (sel.empty()) return;
    const Table t = gridTable();
    const std::wstring what =
        sel.size() == 1 ? fmt(L"Удалить регистр %s?", formatAddress(t, sel.front(), a.plcAddresses).c_str())
                        : fmt(L"Удалить выбранные регистры (%u)?", unsigned(sel.size()));
    if (!askYesNo(a.hMain, what)) return;
    {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        std::lock_guard dg(d->mtx);
        for (uint32_t addr : sel) d->removeValue(t, addr);
    }
    a.proj.dirty = true;
    treeRebuild();
    gridRefresh(true);
    logAdd(fmt(L"Удалено регистров: %u (%s)", unsigned(sel.size()), toW(tableName(t)).c_str()));
}

void cmdEditSelected() {
    App& a = App::get();
    switch (a.sel.kind) {
    case SEL_IECPOINTS:
        // Двойной щелчок по узлу точек открывает их список — то же, что
        // «Правка → Точки МЭК».
        cmdEditIecPoints();
        return;
    case SEL_MBUSRECORDS:
        cmdEditMbusRecords();
        return;
    case SEL_BACOBJECTS:
        cmdEditBacObjects();
        return;
    case SEL_EIPPOINTS:
        cmdEditEipPoints();
        return;
    case SEL_ROOT: {
        // Узел проекта: раньше двойной щелчок по нему не делал ничего.
        const std::string before = a.proj.title;
        if (!dlgProject(a.hMain, a.proj)) return;
        treeRebuild();
        propsRefresh();
        updateTitle();
        if (a.proj.title != before)
            logAdd(fmt(L"Проект переименован: %s", toW(a.proj.title).c_str()));
        break;
    }
    case SEL_LINK: {
        LinkConfig copy;
        {
            std::lock_guard g(a.proj.cfgMtx);
            LinkConfig* lc = a.proj.findLink(a.sel.linkId);
            if (!lc) return;
            copy = *lc;
        }
        const bool wasRunning = a.engine && a.engine->linkRunning(copy.id);
        if (!dlgLink(a.hMain, copy, false)) return;
        if (wasRunning) a.engine->stopLink(copy.id);
        {
            Project::Edit edit(a.proj);
            LinkConfig* lc = a.proj.findLink(copy.id);
            if (lc) *lc = copy;
            a.proj.dirty = true;
        }
        if (wasRunning) {
            std::string err;
            if (!a.engine->startLink(copy.id, err)) messageError(a.hMain, toW(err));
        }
        treeRebuild();
        break;
    }
    case SEL_DEVICE:
    case SEL_TABLE: {
        SlaveDevice* d = nullptr;
        {
            std::lock_guard g(a.proj.cfgMtx);
            d = a.proj.findDevice(a.sel.deviceId);
        }
        if (!d) return;
        if (!dlgDevice(a.hMain, *d, a.proj, false)) return;
        a.proj.dirty = true;
        treeRebuild();
        break;
    }
    case SEL_POLL: {
        PollDef copy;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.pollIndexById(a.sel.pollId);
            if (idx < 0) return;
            copy = a.proj.polls[size_t(idx)];
        }
        if (!dlgPoll(a.hMain, copy, a.proj, false)) return;
        // Адрес или количество могли измениться: вид значений, оказавшихся вне
        // диапазона, больше ни к чему не относится.
        copy.pruneCells();
        {
            Project::Edit edit(a.proj);
            const int idx = a.proj.pollIndexById(copy.id);
            if (idx >= 0) a.proj.polls[size_t(idx)] = copy;
            a.proj.dirty = true;
        }
        treeRebuild();
        gridRefresh(true);
        break;
    }
    case SEL_WRITE: {
        WriteDef copy;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.writeIndexById(a.sel.writeId);
            if (idx < 0) return;
            copy = a.proj.writes[size_t(idx)];
        }
        if (!dlgWriteDef(a.hMain, copy, a.proj, false)) return;
        {
            Project::Edit edit(a.proj);
            const int idx = a.proj.writeIndexById(copy.id);
            if (idx >= 0) a.proj.writes[size_t(idx)] = copy;
            a.proj.dirty = true;
        }
        treeRebuild();
        gridRefresh(true);
        break;
    }
    default:
        break;
    }
}

void cmdDeleteSelected() {
    App& a = App::get();
    // Del в окне данных удаляет регистры, а не узел дерева: клавиша одна, а
    // «выбранное» у дерева и у таблицы разное.
    if (gridHasFocus() && (a.sel.kind == SEL_TABLE || a.sel.kind == SEL_DEVICE)) {
        cmdDeleteRegisters();
        return;
    }
    switch (a.sel.kind) {
    case SEL_LINK: {
        std::wstring name;
        {
            std::lock_guard g(a.proj.cfgMtx);
            LinkConfig* lc = a.proj.findLink(a.sel.linkId);
            if (!lc) return;
            name = toW(lc->name);
        }
        if (!askYesNo(a.hMain, L"Удалить канал «" + name + L"» вместе со связанными опросами?"))
            return;
        if (a.engine) a.engine->stopLink(a.sel.linkId);
        {
            Project::Edit edit(a.proj);
            a.proj.removeLink(a.sel.linkId);
        }
        a.sel = Selection{};
        break;
    }
    case SEL_TABLE: {
        // На узле листа Del удаляет лист, а не всё устройство: иначе добраться
        // до удаления одной таблицы было бы нечем.
        std::wstring name;
        uint32_t n = 0;
        {
            std::lock_guard g(a.proj.cfgMtx);
            SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
            if (!d) return;
            name = toW(d->name);
            std::lock_guard dg(d->mtx);
            n = d->definedCount(a.sel.table);
        }
        const std::wstring tn = toW(tableName(a.sel.table));
        if (!askYesNo(a.hMain, n ? fmt(L"Удалить лист «%s» устройства «%s» вместе с регистрами (%u)?",
                                       tn.c_str(), name.c_str(), unsigned(n))
                                 : fmt(L"Удалить пустой лист «%s» устройства «%s»?",
                                       tn.c_str(), name.c_str())))
            return;
        {
            Project::Edit edit(a.proj);
            std::lock_guard g(a.proj.cfgMtx);
            SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
            if (!d) return;
            std::lock_guard dg(d->mtx);
            d->sheetRemove(a.sel.table);
        }
        logAdd(fmt(L"Удалён лист «%s» устройства «%s»", tn.c_str(), name.c_str()));
        a.sel.kind = SEL_DEVICE;
        break;
    }
    case SEL_DEVICE: {
        std::wstring name;
        {
            std::lock_guard g(a.proj.cfgMtx);
            SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
            if (!d) return;
            name = toW(d->name);
        }
        if (!askYesNo(a.hMain, L"Удалить устройство «" + name + L"»?")) return;
        {
            Project::Edit edit(a.proj);
            a.proj.removeDevice(a.sel.deviceId);
        }
        a.sel = Selection{};
        break;
    }
    case SEL_POLL: {
        std::wstring name;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.pollIndexById(a.sel.pollId);
            if (idx < 0) return;
            name = toW(a.proj.polls[size_t(idx)].name);
        }
        if (!askYesNo(a.hMain, L"Удалить опрос «" + name + L"»?")) return;
        {
            Project::Edit edit(a.proj);
            a.proj.removePoll(a.sel.pollId);
        }
        a.sel = Selection{};
        break;
    }
    case SEL_WRITE: {
        std::wstring name;
        {
            std::lock_guard g(a.proj.cfgMtx);
            const int idx = a.proj.writeIndexById(a.sel.writeId);
            if (idx < 0) return;
            name = toW(a.proj.writes[size_t(idx)].name);
        }
        if (!askYesNo(a.hMain, L"Удалить определение записи «" + name + L"»?")) return;
        {
            Project::Edit edit(a.proj);
            a.proj.removeWrite(a.sel.writeId);
        }
        a.sel = Selection{};
        break;
    }
    default:
        return;
    }
    treeRebuild();
    gridRefresh(true);
    propsRefresh();
}

// Список точек МЭК 60870-5 у выбранного устройства.
void cmdEditIecPoints() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE &&
        a.sel.kind != SEL_IECPOINTS) return;
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;

    size_t before = 0;
    {
        std::lock_guard g(d->mtx);
        before = d->iecPoints.size();
    }
    if (!dlgIecPoints(a.hMain, *d)) return;

    size_t after = 0;
    uint16_t ca = 1;
    {
        Project::Edit edit(a.proj);
        std::lock_guard g(d->mtx);
        after = d->iecPoints.size();
        ca = d->iecCommonAddress;
        a.proj.dirty = true;
    }
    treeRebuild();
    gridRefresh(true);
    logAdd(fmt(L"Точки МЭК устройства «%s»: было %u, стало %u, общий адрес %u",
               toW(d->name).c_str(), unsigned(before), unsigned(after), unsigned(ca)));
}

// Записи M-Bus выбранного устройства и его вторичный адрес.
void cmdEditMbusRecords() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE &&
        a.sel.kind != SEL_MBUSRECORDS) return;
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    if (!dlgMbusRecords(a.hMain, *d)) return;
    size_t n = 0;
    uint32_t id = 0;
    {
        Project::Edit edit(a.proj);
        std::lock_guard g(d->mtx);
        n = d->mbusRecords.size();
        id = d->mbus.id;
        a.proj.dirty = true;
    }
    treeRebuild();
    gridRefresh(true);
    logAdd(fmt(L"Записи M-Bus устройства «%s»: %u, заводской № %08u", toW(d->name).c_str(),
               unsigned(n), unsigned(id)));
}

// Объекты BACnet выбранного устройства.
void cmdEditBacObjects() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE &&
        a.sel.kind != SEL_BACOBJECTS) return;
    SlaveDevice* d = nullptr;
    Role role = ROLE_SLAVE;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            const LinkConfig* lc = a.proj.findLink(d->linkId);
            if (lc) role = lc->role;
        }
    }
    if (!d) return;
    if (!dlgBacObjects(a.hMain, *d, role)) return;
    size_t n = 0;
    uint32_t inst = 0;
    {
        Project::Edit edit(a.proj);
        std::lock_guard g(d->mtx);
        n = d->bacObjects.size();
        inst = d->bacnet.instance;
        a.proj.dirty = true;
    }
    treeRebuild();
    gridRefresh(true);
    logAdd(fmt(L"Объекты BACnet устройства «%s»: %u, прибор %u", toW(d->name).c_str(),
               unsigned(n), unsigned(inst)));
}

// Точки EtherNet/IP выбранного устройства.
void cmdEditEipPoints() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE &&
        a.sel.kind != SEL_EIPPOINTS) return;
    SlaveDevice* d = nullptr;
    Role role = ROLE_SLAVE;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
        if (d) {
            const LinkConfig* lc = a.proj.findLink(d->linkId);
            if (lc) role = lc->role;
        }
    }
    if (!d) return;
    if (!dlgEipPoints(a.hMain, *d, role)) return;
    size_t n = 0, na = 0;
    {
        Project::Edit edit(a.proj);
        std::lock_guard g(d->mtx);
        n = d->eipPoints.size();
        na = d->eipAssemblies.size();
        a.proj.dirty = true;
    }
    treeRebuild();
    gridRefresh(true);
    logAdd(fmt(L"Точки EtherNet/IP устройства «%s»: %u, сборок %u", toW(d->name).c_str(),
               unsigned(n), unsigned(na)));
}

// Поиск приборов EtherNet/IP (ListIdentity) на выбранном канале сканера.
void cmdEipScan() {
    App& a = App::get();
    int linkId = a.sel.linkId;
    bool ok = false;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const LinkConfig* lc = a.proj.findLink(linkId);
        if (!lc || lc->protocol != PROTO_EIP || lc->role != ROLE_MASTER) {
            lc = nullptr;
            for (const auto& l : a.proj.links)
                if (l.protocol == PROTO_EIP && l.role == ROLE_MASTER) { lc = &l; break; }
        }
        if (lc) { linkId = lc->id; ok = true; }
    }
    if (!ok) {
        messageInfo(a.hMain, L"Искать приборы может канал EtherNet/IP в роли мастера. "
                             L"Создайте такой канал и запустите его.");
        return;
    }
    if (!a.engine || !a.engine->linkRunning(linkId)) {
        messageInfo(a.hMain, L"Канал EtherNet/IP не запущен — запустите его (F5) и повторите.");
        return;
    }
    dlgEipScan(a.hMain, linkId);
}

// Поиск узлов Modbus Plus. Канал для этого не нужен — поиск сам открывает путь
// на каждую пробу; выбранный канал Modbus Plus лишь подсказывает адаптер и
// виртуальную сеть.
void cmdMbpScan() {
    App& a = App::get();
    int linkId = a.sel.linkId;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const LinkConfig* lc = a.proj.findLink(linkId);
        if (!lc || lc->kind != LINK_MBPLUS) {
            linkId = 0;
            for (const auto& l : a.proj.links)
                if (l.kind == LINK_MBPLUS) { linkId = l.id; break; }
        }
    }
    dlgMbpScan(a.hMain, linkId);
}

// Поиск приборов BACnet (Who-Is) на выбранном канале клиента.
void cmdBacScan() {
    App& a = App::get();
    int linkId = a.sel.linkId;
    bool ok = false;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const LinkConfig* lc = a.proj.findLink(linkId);
        if (!lc || lc->protocol != PROTO_BACNET || lc->role != ROLE_MASTER) {
            lc = nullptr;
            for (const auto& l : a.proj.links)
                if (l.protocol == PROTO_BACNET && l.role == ROLE_MASTER) { lc = &l; break; }
        }
        if (lc) { linkId = lc->id; ok = true; }
    }
    if (!ok) {
        messageInfo(a.hMain, L"Искать приборы может канал BACnet/IP в роли мастера. "
                             L"Создайте такой канал и запустите его.");
        return;
    }
    if (!a.engine || !a.engine->linkRunning(linkId)) {
        messageInfo(a.hMain, L"Канал BACnet не запущен — запустите его (F5) и повторите.");
        return;
    }
    dlgBacScan(a.hMain, linkId);
}

// Поиск приборов M-Bus на выбранном канале мастера.
void cmdMbusScan() {
    App& a = App::get();
    int linkId = a.sel.linkId;
    bool ok = false;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const LinkConfig* lc = a.proj.findLink(linkId);
        if (!lc || lc->protocol != PROTO_MBUS || lc->role != ROLE_MASTER) {
            lc = nullptr;
            for (const auto& l : a.proj.links)
                if (l.protocol == PROTO_MBUS && l.role == ROLE_MASTER) { lc = &l; break; }
        }
        if (lc) { linkId = lc->id; ok = true; }
    }
    if (!ok) {
        messageInfo(a.hMain, L"Искать приборы может канал M-Bus в роли мастера. "
                             L"Создайте такой канал и запустите его.");
        return;
    }
    if (!a.engine || !a.engine->linkRunning(linkId)) {
        messageInfo(a.hMain, L"Канал мастера M-Bus не запущен — запустите его (F5) и повторите.");
        return;
    }
    dlgMbusScan(a.hMain, linkId);
}

// Можно ли командовать выбранным: мастер МЭК или M-Bus и его устройство.
bool cmdCanSendCommand() {
    App& a = App::get();
    if (a.sel.kind != SEL_IECPOINTS && a.sel.kind != SEL_MBUSRECORDS &&
        a.sel.kind != SEL_BACOBJECTS && a.sel.kind != SEL_EIPPOINTS &&
        a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) return false;
    std::lock_guard g(a.proj.cfgMtx);
    SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
    if (!d) return false;
    const LinkConfig* lc = a.proj.findLink(d->linkId);
    if (!lc || lc->role != ROLE_MASTER || lc->protocol == PROTO_MODBUS) return false;
    // У МЭК команда идёт в точку — нужен узел точек; у M-Bus годится и сам
    // прибор; у BACnet запись идёт в объект, но «перечитать объекты» можно и
    // без выбранного объекта, поэтому узел объектов тоже подходит.
    if (lc->protocol == PROTO_BACNET) return a.sel.kind == SEL_BACOBJECTS;
    // У EtherNet/IP запись идёт в точку, но паспорт и список тегов можно
    // прочитать и без выбранной точки — узел точек тоже подходит.
    if (lc->protocol == PROTO_EIP) return a.sel.kind == SEL_EIPPOINTS;
    if (lc->protocol != PROTO_MBUS && a.sel.kind != SEL_IECPOINTS) return false;
    return true;
}

// Команда из окна мастера: в выбранную точку МЭК или прибору M-Bus.
void cmdSendCommand() {
    App& a = App::get();
    if (!cmdCanSendCommand()) return;
    CmdTarget t;
    const int idx = gridFocusedIndex();
    {
        std::lock_guard g(a.proj.cfgMtx);
        SlaveDevice* d = a.proj.findDevice(a.sel.deviceId);
        if (!d) return;
        const LinkConfig* lc = a.proj.findLink(d->linkId);
        if (!lc) return;
        t.linkId = lc->id;
        t.deviceId = d->id;
        t.protocol = lc->protocol;
        t.deviceName = d->name;
        t.commonAddress = lc->iec.commonAddress;
        std::lock_guard dg(d->mtx);
        t.unitId = d->unitId;
        if (t.protocol == PROTO_BACNET) {
            if (a.sel.kind == SEL_BACOBJECTS && idx >= 0 && size_t(idx) < d->bacObjects.size()) {
                const BacObject& o = d->bacObjects.at(size_t(idx));
                t.haveObject = true;
                t.objectId = bac::objId(o.type, o.instance);
                t.commandable = bacIsCommandable(o);
                t.states = o.states;
                t.objectText = bac::objIdText(t.objectId);
                if (!o.name.empty()) t.objectText += " — " + o.name;
            }
        } else if (t.protocol == PROTO_EIP) {
            if (a.sel.kind == SEL_EIPPOINTS && idx >= 0 && size_t(idx) < d->eipPoints.size()) {
                const EipPoint& p = d->eipPoints.at(size_t(idx));
                t.havePoint = true;
                t.point = size_t(idx);
                t.pointWritable = p.writable;
                t.pointText = p.name + " — " + eipPointAddrText(p);
            }
        } else if (t.protocol == PROTO_MBUS) {
            if (a.sel.kind == SEL_MBUSRECORDS && idx >= 0 && size_t(idx) < d->mbusRecords.size()) {
                const MbusRecord& r = d->mbusRecords.at(size_t(idx));
                t.haveRecord = true;
                t.record = size_t(idx);
                t.vif = r.vif;
                t.dataCode = r.dataCode;
                mbus::Record shape;
                shape.vif = r.vif; shape.vife = r.vife; shape.dataCode = r.dataCode;
                shape.function = r.function; shape.storage = r.storage;
                shape.tariff = r.tariff; shape.subunit = r.subunit;
                t.recordText = mbus::recordName(shape);
                const std::string at = mbus::recordAttrs(shape);
                if (!at.empty()) t.recordText += " [" + at + "]";
                if (!r.name.empty()) t.recordText = r.name + " — " + t.recordText;
            }
        } else {
            if (idx < 0 || size_t(idx) >= d->iecPoints.size()) {
                messageInfo(a.hMain, L"Выберите в окне данных точку, в которую послать команду.");
                return;
            }
            const IecPoint& p = d->iecPoints.at(size_t(idx));
            t.ioa = p.ioa;
            t.pointType = p.type;
            t.pointName = p.name;
        }
    }
    if (!a.engine || !a.engine->linkRunning(t.linkId)) {
        messageInfo(a.hMain, L"Канал мастера не запущен — запустите его (F5) и повторите.");
        return;
    }
    dlgCommand(a.hMain, t);
}

void cmdEditSim() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) return;
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;

    SimEntry s;
    s.table = (a.sel.kind == SEL_TABLE) ? a.sel.table : TBL_HOLDING;
    s.format = a.gridFormat;
    s.order = a.gridOrder;
    // Новый закон приходит в диалог уже с осмысленными числами, а не с
    // диапазоном 0…65535 и шагом 1 на все случаи жизни.
    simFillDefaults(s);
    // Если на выбранной таблице симуляция уже задана, правим её.
    int existing = -1;
    {
        std::lock_guard g(d->mtx);
        for (size_t i = 0; i < d->sims.size(); ++i)
            if (d->sims[i].table == s.table) { existing = int(i); s = d->sims[i]; break; }
    }
    const SimResult res = dlgSim(a.hMain, s, existing >= 0);
    if (res == SIM_CANCEL) return;

    if (res == SIM_REMOVE) {
        if (existing < 0) return;
        {
            Project::Edit edit(a.proj);
            std::lock_guard g(d->mtx);
            d->sims.erase(d->sims.begin() + existing);
            a.proj.dirty = true;
        }
        treeRebuild();
        gridRefresh(true);
        logAdd(fmt(L"Симуляция снята с %s", toW(tableName(s.table)).c_str()));
        return;
    }

    {
        Project::Edit edit(a.proj);
        std::lock_guard g(d->mtx);
        if (existing >= 0) d->sims[size_t(existing)] = s;
        else d->sims.push_back(s);
        // Убеждаемся, что затронутые адреса объявлены.
        const int rn = SlaveDevice::isBitTable(s.table) ? 1 : formatRegCount(s.format);
        d->defineBlock(s.table, s.address, uint32_t(s.count) * uint32_t(rn));
        a.proj.dirty = true;
    }
    treeRebuild();
    gridRefresh(true);
    logAdd(fmt(L"Симуляция: %s на %s, период %u мс%s", toW(simKindName(s.kind)).c_str(),
               toW(tableName(s.table)).c_str(), s.periodMs,
               (a.engine && a.engine->simulationEnabled())
                   ? L"" : L" (общая симуляция сейчас остановлена)"));
}

void cmdEditFault() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) return;
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    FaultConfig f;
    bool forced = false, had = false;
    {
        std::lock_guard g(d->mtx);
        f = d->fault;
        forced = d->listenOnlyForced;
    }
    // Listen Only, в который устройство перевёл мастер (FC08/04), показываем
    // той же галочкой: снять её — единственный способ вернуть устройство к
    // жизни из интерфейса, не перезапуская канал.
    had = f.listenOnly;
    if (forced) f.listenOnly = true;
    if (!dlgFault(a.hMain, f)) return;
    const bool keepForced = forced && f.listenOnly;
    if (forced && !had) f.listenOnly = false;     // в настройки инжектора режим мастера не переезжает
    {
        std::lock_guard g(d->mtx);
        d->fault = f;
        d->listenOnlyForced = keepForced;
    }
    a.proj.dirty = true;
    propsRefresh();
    logAdd(f.enabled ? L"Инжектор отказов включён" : L"Инжектор отказов выключен");
}

void cmdWriteDialog() {
    App& a = App::get();
    if (a.sel.kind != SEL_POLL) {
        messageInfo(a.hMain, L"Выберите определение опроса на канале master.");
        return;
    }
    PollDef p;
    {
        std::lock_guard g(a.proj.cfgMtx);
        const int idx = a.proj.pollIndexById(a.sel.pollId);
        if (idx < 0) return;
        p = a.proj.polls[size_t(idx)];
    }
    dlgWrite(a.hMain, a, p, p.address, 1);
}

void cmdFillBlock() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) return;
    cmdAddBlock();
}

void cmdClearDeviceData() {
    App& a = App::get();
    if (a.sel.kind != SEL_DEVICE && a.sel.kind != SEL_TABLE) return;
    if (!askYesNo(a.hMain, L"Удалить все объявленные регистры и значения этого устройства?")) return;
    SlaveDevice* d = nullptr;
    {
        std::lock_guard g(a.proj.cfgMtx);
        d = a.proj.findDevice(a.sel.deviceId);
    }
    if (!d) return;
    {
        std::lock_guard g(d->mtx);
        d->clearAll();
        d->sims.clear();
    }
    a.proj.dirty = true;
    treeRebuild();
    gridRefresh(true);
}

// =============================================================== Обмен ======
void cmdStartSelected() {
    App& a = App::get();
    if (a.sel.linkId <= 0 || !a.engine) return;
    std::string err;
    if (!a.engine->startLink(a.sel.linkId, err)) {
        messageError(a.hMain, toW(err));
        logAdd(L"Ошибка запуска канала: " + toW(err));
    } else {
        logAdd(L"Канал запущен");
    }
    treeRebuild();
    updateMenuState();
}

void cmdStopSelected() {
    App& a = App::get();
    if (a.sel.linkId <= 0 || !a.engine) return;
    a.engine->stopLink(a.sel.linkId);
    logAdd(L"Канал остановлен");
    treeRebuild();
    updateMenuState();
}

void cmdStartAll() {
    App& a = App::get();
    if (!a.engine) return;
    std::vector<int> ids;
    {
        std::lock_guard g(a.proj.cfgMtx);
        for (const auto& l : a.proj.links) if (l.enabled) ids.push_back(l.id);
    }
    int ok = 0;
    std::wstring errors;
    for (int id : ids) {
        std::string err;
        if (a.engine->startLink(id, err)) ++ok;
        else errors += toW(err) + L"\n";
    }
    logAdd(fmt(L"Запущено каналов: %d из %u", ok, unsigned(ids.size())));
    if (!errors.empty()) messageError(a.hMain, L"Не удалось запустить:\n" + errors);
    treeRebuild();
    updateMenuState();
}

void cmdStopAll() {
    App& a = App::get();
    if (!a.engine) return;
    a.engine->stopAll();
    logAdd(L"Все каналы остановлены");
    treeRebuild();
    updateMenuState();
}

void cmdResetCounters() {
    App& a = App::get();
    std::lock_guard g(a.proj.cfgMtx);
    for (const auto& l : a.proj.links) a.proj.statsFor(l.id).reset();
    for (auto& d : a.proj.devices) {
        std::lock_guard dg(d->mtx);
        d->counters.clear();
        d->rxFrames = d->txFrames = d->errFrames = d->excFrames = 0;
    }
    for (auto& ps : a.proj.pollStates) ps->resetStats();
    logAdd(L"Счётчики сброшены");
}

// Общий опрос: выполнить прямо сейчас все однократные определения, а
// циклические — не дожидаясь их периода. Нужен, когда неясно, актуальны ли
// данные на экране: один щелчок — и весь срез состояния перечитан заново.
// В 104 и DNP3 это штатная команда, здесь она делает то же самое.
void cmdInterrogate() {
    App& a = App::get();
    if (!a.engine) return;

    std::vector<int> links;
    int n = 0;
    {
        std::lock_guard g(a.proj.cfgMtx);
        for (size_t i = 0; i < a.proj.polls.size() && i < a.proj.pollStates.size(); ++i) {
            const PollDef& p = a.proj.polls[i];
            if (!p.enabled || p.mode == XM_SPONTANEOUS) continue;
            if (!a.engine->linkRunning(p.linkId)) continue;
            a.proj.pollStates[i]->trigger.store(true);
            ++n;
            if (std::find(links.begin(), links.end(), p.linkId) == links.end())
                links.push_back(p.linkId);
        }
    }
    for (int id : links) a.engine->pokeLink(id);

    if (!n) {
        logAdd(L"Общий опрос: нечего выполнять — нет включённых опросов на запущенных каналах");
        setStatusText(0, L"Общий опрос: нечего выполнять");
        return;
    }
    logAdd(fmt(L"Общий опрос: поставлено определений — %d", n));
    setStatusText(0, fmt(L"Общий опрос: %d определений", n));
}

// =============================================================== Справка ====
// Руководство лежит рядом с exe, чтобы открывалось в любом браузере и было
// доступно без программы. Ищем его в нескольких привычных местах.
//
// Порядок важен: сначала копия рядом с exe (так руководство едет вместе с
// программой на флешке), затем исходное дерево. Вариант `MBVSim\docs` добавлен
// затем, чтобы при сборке «exe рядом с папкой исходников» не приходилось
// держать вторую копию файла: две копии расходятся, и открывается всегда
// старая — ошибка незаметная и обидная.
void cmdShowManual() {
    App& a = App::get();
    wchar_t exe[MAX_PATH] = {0};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring dir = exe;
    const size_t cut = dir.find_last_of(L"\\/");
    dir = (cut == std::wstring::npos) ? L"." : dir.substr(0, cut);

    const wchar_t* where[] = {
        L"\\Руководство.html",
        L"\\docs\\Руководство.html",
        L"\\MBVSim\\docs\\Руководство.html",
        L"\\..\\docs\\Руководство.html",
    };
    for (const wchar_t* rel : where) {
        const std::wstring path = dir + rel;
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            ShellExecuteW(a.hMain, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return;
        }
    }
    messageInfo(a.hMain,
                L"Файл руководства «Руководство.html» не найден рядом с программой.\n"
                L"Он лежит в папке docs каталога MBVSim — положите папку MBVSim рядом "
                L"с MBVSim.exe либо скопируйте сам файл к программе.");
}

void cmdQuickStart() {
    messageInfo(App::get().hMain,
        L"С чего начать\n"
        L"\n"
        L"Эмулировать прибор (slave):\n"
        L"1. «Канал» — выберите COM-порт или TCP-сервер, роль slave.\n"
        L"2. «Устройство» — задайте Unit ID.\n"
        L"3. «Блок» — объявите нужные адреса, например 4x с 0, 20 штук.\n"
        L"4. «Запустить». Значения правятся в таблице: F2 или двойной щелчок.\n"
        L"\n"
        L"Опрашивать чужой прибор (master):\n"
        L"1. «Канал» — тот же порт или TCP-клиент, роль master.\n"
        L"2. «Опрос» — функция, адрес, количество, период.\n"
        L"3. «Запустить». Прочитанное появится в таблице.\n"
        L"\n"
        L"Писать в чужой прибор:\n"
        L"«Запись» — определение записи. Значения правятся в таблице так же,\n"
        L"отправка — F9 либо автоматически по периоду.\n"
        L"\n"
        L"Подробности и картинки — «Справка» → «Руководство» (F1).");
}

}  // namespace ui
