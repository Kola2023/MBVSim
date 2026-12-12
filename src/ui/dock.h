// Простой менеджер докируемых панелей на чистом Win32.
// Четыре зоны (слева, справа, снизу, центр), в каждой — вкладки; между зонами
// перетаскиваемые разделители. Панель переносится между зонами мышью за
// вкладку или через контекстное меню, скрывается и восстанавливается.
// Каждая зона — «карточка» (surface, рамка stroke, скругление 8) на фоне
// chrome; полоса вкладок — внутри карточки, сверху. Вкладки рисуются своими
// руками: активная — полужирная с пилюлей-индикатором accent под текстом,
// как у вкладок Windows 11. Верх карточки рисует окно вкладок, боковые рамки
// и нижнюю полосу со скруглёнными углами — сам док (design-spec-v2 §4.4).
#pragma once

#include "ui.h"

namespace ui {

enum DockZone : int {
    DZ_LEFT   = 0,
    DZ_CENTER = 1,
    DZ_RIGHT  = 2,
    DZ_BOTTOM = 3,
    DZ_ZONES  = 4,
    DZ_HIDDEN = 4,
};

const wchar_t* dockZoneName(DockZone z);

struct DockPanel {
    int          id      = 0;
    std::wstring title;
    HWND         content = nullptr;
    DockZone     zone    = DZ_CENTER;
    DockZone     defaultZone = DZ_CENTER;   // куда вернуть при сбросе раскладки
    bool         visible = true;
};

class DockHost {
public:
    bool create(HWND parent, HINSTANCE inst);
    HWND hwnd() const { return hwnd_; }

    int  addPanel(const wchar_t* title, HWND content, DockZone z);
    void moveTo(int panelId, DockZone z);
    void setVisible(int panelId, bool on);
    bool isVisible(int panelId) const;
    void activate(int panelId);
    int  activePanel(DockZone z) const;

    const std::vector<DockPanel>& panels() const { return panels_; }
    DockPanel* find(int id);

    void relayout();
    std::string saveLayout() const;
    void        loadLayout(const std::string& s);
    void        resetLayout();

private:
    // Одна вкладка полосы заголовков зоны.
    struct Tab {
        int  id = 0;
        RECT rc{};          // в координатах полосы
    };
    struct Zone {
        HWND             tabs   = nullptr;   // полоса заголовков (своё окно)
        std::vector<int> ids;
        int              active = -1;
        std::vector<Tab> items;              // видимые вкладки слева направо
        int              hot    = -1;        // вкладка под курсором (индекс в items)
        bool             tracking = false;   // ждём WM_MOUSELEAVE
        RECT             card{};             // вся карточка зоны (в координатах дока)
        bool             used = false;
    };

    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK tabsProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT proc(HWND h, UINT m, WPARAM w, LPARAM l);
    LRESULT tabsMsg(DockZone z, HWND h, UINT m, WPARAM w, LPARAM l);

    void rebuildTabs(DockZone z);
    void paintTabs(DockZone z, HDC dc, const RECT& rc);
    int  tabAt(DockZone z, POINT pt) const;   // индекс в items или -1
    void syncVisibility();
    RECT workRect() const;                    // клиентская область без полей
    void zoneSizes(int& lw, int& rw, int& bh) const;
    DockZone zoneAtPoint(POINT ptClient) const;
    void drawHint(const RECT* r);
    int  splitterHit(POINT p) const;   // 0 — нет, 1 — левый, 2 — правый, 3 — нижний
    bool splitterRect(int s, RECT& out) const;   // зазор разделителя s
    void invalidateSplitter(int s);
    void paintHost(HDC dc, const RECT& clip);   // фон, низ карточек, линия разделителя
    void showPanelMenu(int panelId, POINT screenPt);

    HWND      hwnd_ = nullptr;
    HINSTANCE inst_ = nullptr;
    std::vector<DockPanel> panels_;
    Zone      zones_[DZ_ZONES];

    int leftW_ = 260, rightW_ = 280, bottomH_ = 220;
    int nextId_ = 1;

    int  dragSplitter_ = 0;
    POINT dragStart_{};
    int   dragStartSize_ = 0;

    bool  tabDragging_ = false;
    int   tabDragPanel_ = -1;
    POINT tabDragStart_{};
    RECT  hintRect_{};
    bool  hintShown_ = false;
};

}  // namespace ui
