// HandHeightKey Companion - settings and live view for the HandHeightKey OpenXR layer.
// Talks to the layer through named shared memory (hhk_shared.h); settings live in
// %LOCALAPPDATA%\HandHeightKey\HandHeightKey.ini.
//
// Plain Win32. Everything except text fields and drop-downs is drawn by the app itself with
// GDI+ (anti-aliased, part of every Windows version): cards, section headers, field frames,
// pills, toggle switches, buttons and the live view. Per-monitor DPI aware (v2).

#include "hhk_shared.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>

#include <cmath>
#include <deque>
#include <map>
#include <string>
#include <tuple>
#include <vector>

#include <objidl.h>  // GDI+ needs it; WIN32_LEAN_AND_MEAN leaves it out
namespace Gdiplus {
using std::max;
using std::min;
}  // namespace Gdiplus
#include <gdiplus.h>

#ifdef _MSC_VER
#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "comdlg32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#endif

#include "hhk_version.h"
#define HHK_WIDEN2(x) L##x
#define HHK_WIDEN(x) HHK_WIDEN2(x)
#define HHK_VERSION_W HHK_WIDEN(HHK_VERSION)

namespace {
namespace gp = Gdiplus;

// ------------------------------------------------------------------ ids, colours, state

enum : int {
    ID_HHK_ENABLED = 100, ID_HHK_KEY, ID_HHK_MODE_TAP, ID_HHK_MODE_HOLD, ID_HHK_TAPLOWER, ID_HHK_CAPTURE, ID_HHK_HYST,
    ID_HHK_REFBTN, ID_HHK_LEARN, ID_HHK_SETREF, ID_HHK_CLEARREF,
    ID_HHK_AXIS0, ID_HHK_AXIS1, ID_HHK_THR0, ID_HHK_THR1,
    ID_HHK_MINABOVE, ID_HHK_TAPMS, ID_HHK_JOINT, ID_HHK_RELLOSS, ID_HHK_LOGH,
    ID_HHK_RUN, ID_HHK_RUNPATH, ID_HHK_BROWSE, ID_HHK_RUNARGS, ID_HHK_RUNON, ID_HHK_RUNSKIP,
    ID_HHK_ADV, ID_HHK_INFO, ID_HHK_INFO_FOLDER, ID_HHK_INFO_CLOSE, ID_HHK_FGONLY,
};
const int kAxisId[2] = {ID_HHK_AXIS0, ID_HHK_AXIS1};
const int kThrId[2] = {ID_HHK_THR0, ID_HHK_THR1};

constexpr UINT_PTR kTickTimer = 1;    // status polling + animation (30 fps)
constexpr UINT_PTR kCommitTimer = 2;  // debounce for typed values
constexpr int kDesignW = 900;         // client width in 96-dpi units
const wchar_t kTitle[] = L"HandHeightKey Companion";

// palette (matches the icon: blue / red)
const COLORREF kBg = RGB(243, 244, 246), kCard = RGB(255, 255, 255), kLine = RGB(230, 231, 234);
const COLORREF kInk = RGB(27, 27, 31), kInk2 = RGB(91, 94, 102), kInk3 = RGB(139, 142, 150);
const COLORREF kBlue = RGB(37, 99, 235), kBlueHot = RGB(29, 78, 216), kBlueDown = RGB(30, 64, 175);
const COLORREF kRed = RGB(220, 47, 47), kRedSoft = RGB(253, 236, 236), kOrange = RGB(217, 119, 6);
const COLORREF kGreen = RGB(21, 128, 61), kGreenSoft = RGB(231, 246, 236), kGreenDot = RGB(34, 160, 75);
const COLORREF kAmber = RGB(146, 64, 14), kAmberSoft = RGB(254, 243, 199);
const COLORREF kField = RGB(251, 251, 252), kFieldDis = RGB(245, 246, 247), kFieldLine = RGB(216, 218, 222);
const COLORREF kNeutralSoft = RGB(236, 238, 241);

HINSTANCE g_inst;
HWND g_wnd;
HWND g_tip = nullptr;
int g_dpi = 96;
double g_zoom = 1.0;  // < 1 only if the window would not fit on the screen
std::string g_iniPath;
hhk::Config g_lastApplied{};
bool g_commitPending = false;
bool g_loading = false;

HANDLE g_map = nullptr;
hhk::Shared* g_shm = nullptr;
hhk::LayerStatus g_status{};
bool g_connected = false;

ULONGLONG g_captureEnd = 0, g_setRefEnd = 0, g_learnEnd = 0;
bool g_learnKeys[256];
std::vector<std::pair<UINT, DWORD>> g_learnJoys;
ULONGLONG g_refFileReadAt = 0;
hhk::ReferencePoint g_refFromFile;

// state of the self-drawn controls
std::map<int, bool> g_tog;
int g_mode = hhk::ModeTap;
bool g_advOpen = false;
HWND g_hot = nullptr;  // owner-drawn control under the mouse
int g_focusField = 0;  // edit with the keyboard focus (blue underline)

// fonts
std::wstring g_face = L"Segoe UI", g_faceDisplay = L"Segoe UI";
HFONT g_fBody, g_fBodyMed, g_fSmall, g_fSection, g_fTitle, g_fValue, g_fBadge, g_fHeading, g_fMono;
int g_fontPxH = 16;
HBRUSH g_brField, g_brFieldDis, g_brCard;
HICON g_headerIcon = nullptr;

// info bar
enum class Msg { Info, Ok, Err, Busy };
std::wstring g_msg;
Msg g_msgKind = Msg::Info;
ULONGLONG g_msgAt = 0;
std::wstring g_msgTime;

// live view animation
float g_disp[2] = {0, 0};
bool g_dispValid[2] = {false, false};
std::deque<std::pair<ULONGLONG, float>> g_hist[2];
uint32_t g_prevKeyEvents = 0, g_prevPid = 0;
ULONGLONG g_pulseAt = 0;

std::wstring g_headerText, g_refText;  // to detect changes

// ------------------------------------------------------------------ small helpers

double Kf() { return g_dpi / 96.0 * g_zoom; }
int S(double v) { return (int)std::lround(v * Kf()); }
float F(double v) { return (float)(v * Kf()); }

struct DR {  // rectangle in design units (96 dpi, zoom 1)
    int x = 0, y = 0, w = 0, h = 0;
};
RECT Px(const DR& d) { return RECT{S(d.x), S(d.y), S(d.x + d.w), S(d.y + d.h)}; }
gp::RectF Rf(const DR& d) { return gp::RectF(F(d.x), F(d.y), F(d.w), F(d.h)); }
gp::Color GC(COLORREF c, BYTE a = 255) { return gp::Color(a, GetRValue(c), GetGValue(c), GetBValue(c)); }

std::wstring Wd(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}
std::wstring Fw(const wchar_t* f, double v) {
    wchar_t b[64];
    swprintf(b, 64, f, v);
    return b;
}
std::string Fmt(const char* f, double v) {
    char b[64];
    snprintf(b, sizeof(b), f, v);
    return b;
}

HWND Ctl(int id) { return GetDlgItem(g_wnd, id); }
std::string GetText(int id) {
    char buf[300] = {};
    GetWindowTextA(Ctl(id), buf, sizeof(buf));
    return buf;
}
void SetText(int id, const std::string& s) { SetWindowTextA(Ctl(id), s.c_str()); }
void SetTextW(int id, const std::wstring& s) { SetWindowTextW(Ctl(id), s.c_str()); }
int Sel(int id) { return (int)SendMessageA(Ctl(id), CB_GETCURSEL, 0, 0); }
void SetSel(int id, int i) { SendMessageA(Ctl(id), CB_SETCURSEL, i, 0); }
bool Tog(int id) { return g_tog[id]; }
void SetTog(int id, bool on) {
    g_tog[id] = on;
    if (HWND h = Ctl(id)) InvalidateRect(h, nullptr, FALSE);
}

std::wstring TimeNow() {
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t b[16];
    swprintf(b, 16, L"%02d:%02d:%02d", t.wHour, t.wMinute, t.wSecond);
    return b;
}

// ------------------------------------------------------------------ layout model (design units)

enum class Kind { Edit, Combo, Btn, Accent, Ghost, Toggle, Seg, Expander };
enum Icon { IcoNone, IcoLearn, IcoRefresh, IcoCapture, IcoKeyboard, IcoTarget, IcoArrows, IcoSliders, IcoInfo, IcoFolder };

struct CtlDef {
    int id;
    Kind kind;
    Icon icon;
};
std::vector<CtlDef> g_ctls;
Kind KindOf(int id) {
    if (id == ID_HHK_INFO_FOLDER) return Kind::Btn;  // buttons of the info window
    if (id == ID_HHK_INFO_CLOSE) return Kind::Accent;
    for (auto& c : g_ctls)
        if (c.id == id) return c.kind;
    return Kind::Btn;
}
Icon IconOf(int id) {
    if (id == ID_HHK_INFO_FOLDER) return IcoFolder;
    for (auto& c : g_ctls)
        if (c.id == id) return c.icon;
    return IcoNone;
}

struct LabelItem {
    DR r;
    std::wstring text;
    const char* tip;
};
struct FieldItem {
    DR r;
    int id;
    std::wstring unit;
};
struct SectionItem {
    int y;
    std::wstring title;
    Icon icon;
    bool divider;
};
struct Placement {
    int id;
    DR r;
};

std::vector<LabelItem> g_labels;
std::vector<FieldItem> g_fields;
std::vector<SectionItem> g_sections;
std::vector<int> g_dividers;  // y of extra divider lines in the left card
std::vector<Placement> g_places;
std::vector<std::pair<DR, std::wstring>> g_hints;
DR g_header, g_leftCard, g_liveCard, g_info, g_refPill;
int g_designH = 700;
int g_labelTools = 0;

void Layout() {
    g_labels.clear();
    g_fields.clear();
    g_sections.clear();
    g_dividers.clear();
    g_places.clear();
    g_hints.clear();

    const int pad = 20, hdrH = 68, rowH = 32;
    const int lx = pad, lw = 564, rx = lx + lw + 16, rw = kDesignW - pad - rx;
    const int labelX = lx + 16, ctlX = lx + 152;
    g_header = {0, 0, kDesignW, hdrH};
    g_places.push_back({ID_HHK_INFO, {kDesignW - pad - 74, 19, 74, 30}});
    int y = hdrH;
    const int cardTop = y;
    bool first = true;

    auto section = [&](const wchar_t* t, Icon icon) {
        y += 12;
        g_sections.push_back({y, t, icon, !first});
        first = false;
        y += 24;
    };
    auto endSection = [&] { y += 8; };
    auto row = [&](const wchar_t* label, const char* tip) {
        int ry = y;
        if (label) g_labels.push_back({{labelX, ry, 132, rowH}, label, tip});
        y += rowH;
        return ry;
    };
    auto put = [&](int id, int x, int ry, int w, int h) { g_places.push_back({id, {x, ry + (rowH - h) / 2, w, h}}); };
    auto field = [&](int id, int x, int ry, int w, const wchar_t* unit) {
        DR fr{x, ry + 1, w, 30};
        g_fields.push_back({fr, id, unit});
        g_places.push_back({id, fr});
    };

    static const char* tipKey =
        "Key or key combination to send, joined with +.\n"
        "Examples: F1, SPACE, LCTRL+F2, LSHIFT+LALT+K, NUMPAD5, 0x4B (virtual-key code).\n"
        "May be left empty if an app is started instead.";
    static const char* tipRun =
        "In addition to the key, start a program, open a shortcut, document or website.\n"
        "The key is sent first, then the app is started (a newly started app usually takes the focus).";
    static const char* tipPath =
        "Program (.exe), shortcut (.lnk), batch file (.bat/.cmd), any document, or a URL like https://...\n"
        "A bare program name such as notepad works too. Shortcuts keep their own arguments and start folder.";
    static const char* tipArgs =
        "Optional command-line arguments for the program.\n"
        "Put file names with spaces in quotes, e.g.  \"C:\\My Files\\notes.txt\"";
    static const char* tipRunOn =
        "raise: when the hand goes beyond the red line.\n"
        "lower: when it comes back past the orange line.\n"
        "both: on raise and on lower.";
    static const char* tipRefBtn =
        "All thresholds are measured from a reference point. To set it, hold both hands in their rest\n"
        "position (e.g. on throttle and stick) and press this key, key combination or joystick button.\n"
        "Hold it for more than 1 second to ALSO send the key once.\n"
        "Works no matter which window has the focus. Assign it with \"Learn...\".";
    static const char* tipStatus =
        "Whether a reference point is saved, and when it was set.\n"
        "Nothing triggers until one is set.";
    static const char* tipAxis =
        "What this hand does:\n"
        "off: not used\n"
        "up: height above the reference point\n"
        "forward / back: horizontal distance forward or backward of it - in the direction you looked\n"
        "when the reference point was set.\n"
        "The key fires as soon as ONE active hand goes beyond its threshold.";
    static const char* tipHyst =
        "How far a hand has to come back from its threshold to count as lowered (orange line).\n"
        "Prevents repeated triggering when the hand hovers at the line. 0.10 = 10 cm.";
    static const char* tipMode =
        "Tap: short key press when the hand goes beyond its threshold.\n"
        "Hold: key is held down while the hand stays there and released when it comes back.";
    static const char* tipLower = "Tap mode only: send the key a second time when the hand comes back past the orange line.";
    static const char* tipEnabled =
        "Master switch. When off, no keys are sent, but the hand values are still shown.\n"
        "If the game was started while this was off, restart the game once after switching it on.";
    static const char* tipFg =
        "On: the key is only sent - and the app only started - while the game window has the focus.\n"
        "While you are in another window (e.g. after Alt+Tab) gestures are held back, so keys never\n"
        "reach the wrong program. The header shows when that happens.";
    static const char* tipMin =
        "A hand must stay beyond its threshold this long before the key is sent.\n"
        "Filters out accidental quick movements. 0 = trigger instantly.";
    static const char* tipTap = "How long the key is held down for a tap.\nSome games only register presses of about 50-100 ms or longer.";
    static const char* tipJoint =
        "Which point of the hand is measured: palm centre, wrist, or the index / middle fingertip.\n"
        "Fingertips trigger earlier when you stretch your arm.";
    static const char* tipLoss =
        "If a hand loses tracking while it is beyond its threshold (e.g. it leaves the camera view):\n"
        "on = counts as lowered, off = the current state is kept until tracking returns.";
    static const char* tipLog =
        "Write both hand values once per second to %LOCALAPPDATA%\\HandHeightKey\\log.txt.\n"
        "Not needed when using this app - the live view shows the same.";

    // ---- Action
    section(L"ACTION", IcoKeyboard);
    int r = row(L"Key / combo", tipKey);
    field(ID_HHK_KEY, ctlX, r, 200, L"");
    r = row(L"Start an app", tipRun);
    put(ID_HHK_RUN, ctlX, r, 340, 24);
    if (Tog(ID_HHK_RUN)) {
        r = row(L"App / file", tipPath);
        field(ID_HHK_RUNPATH, ctlX, r, 306, L"");
        put(ID_HHK_BROWSE, ctlX + 312, r, 36, 30);
        r = row(L"Arguments", tipArgs);
        field(ID_HHK_RUNARGS, ctlX, r, 348, L"");
        r = row(L"Start when", tipRunOn);
        put(ID_HHK_RUNON, ctlX, r, 110, 30);
        put(ID_HHK_RUNSKIP, ctlX + 124, r, 224, 24);
    }
    endSection();

    // ---- Reference point
    section(L"REFERENCE POINT", IcoTarget);
    r = row(L"Button", tipRefBtn);
    field(ID_HHK_REFBTN, ctlX, r, 200, L"");
    put(ID_HHK_LEARN, ctlX + 208, r, 104, 30);
    r = row(L"Status", tipStatus);
    g_refPill = {ctlX, r + 1, 176, 30};
    put(ID_HHK_SETREF, ctlX + 184, r, 112, 30);
    put(ID_HHK_CLEARREF, ctlX + 302, r, 62, 30);
    g_hints.push_back({{ctlX, y, 390, 18}, L"Hold the button 1 s to also send the key once."});
    y += 18;
    endSection();

    // ---- Hands
    section(L"HANDS", IcoArrows);
    for (int h = 0; h < 2; ++h) {
        r = row(h ? L"Right hand" : L"Left hand", tipAxis);
        put(kAxisId[h], ctlX, r, 120, 30);
        field(kThrId[h], ctlX + 128, r, 96, L"m");
    }
    r = row(L"Hysteresis", tipHyst);
    field(ID_HHK_HYST, ctlX, r, 120, L"m");
    put(ID_HHK_CAPTURE, ctlX + 128, r, 150, 30);
    endSection();

    // ---- Behaviour
    section(L"BEHAVIOUR", IcoSliders);
    r = row(L"Mode", tipMode);
    put(ID_HHK_MODE_TAP, ctlX, r, 70, 30);
    put(ID_HHK_MODE_HOLD, ctlX + 70, r, 70, 30);
    r = row(L"Also on lowering", tipLower);
    put(ID_HHK_TAPLOWER, ctlX, r, 380, 24);
    r = row(L"Enabled", tipEnabled);
    put(ID_HHK_ENABLED, ctlX, r, 380, 24);
    r = row(L"Game focus", tipFg);
    put(ID_HHK_FGONLY, ctlX, r, 380, 24);
    endSection();

    // ---- Advanced (folded)
    g_dividers.push_back(y);
    g_places.push_back({ID_HHK_ADV, {lx + 6, y + 4, lw - 12, 36}});
    y += 44;
    if (g_advOpen) {
        y += 2;
        r = row(L"Min. time above", tipMin);
        field(ID_HHK_MINABOVE, ctlX, r, 96, L"ms");
        g_labels.push_back({{ctlX + 118, r, 96, rowH}, L"Tap duration", tipTap});
        field(ID_HHK_TAPMS, ctlX + 210, r, 96, L"ms");
        r = row(L"Measured joint", tipJoint);
        put(ID_HHK_JOINT, ctlX, r, 140, 30);
        r = row(L"Tracking loss", tipLoss);
        put(ID_HHK_RELLOSS, ctlX, r, 380, 24);
        r = row(L"Logging", tipLog);
        put(ID_HHK_LOGH, ctlX, r, 380, 24);
        y += 8;
    } else {
        y += 4;
    }

    int cardH = std::max(y - cardTop, 520);
    g_leftCard = {lx, cardTop, lw, cardH};
    g_liveCard = {rx, cardTop, rw, cardH};
    y = cardTop + cardH + 12;
    g_info = {pad, y, kDesignW - 2 * pad, 34};
    g_designH = y + 34 + 16;
}

// ------------------------------------------------------------------ fonts, brushes, DPI

bool FontExists(const wchar_t* face) {
    LOGFONTW lf{};
    lf.lfCharSet = DEFAULT_CHARSET;
    wcsncpy(lf.lfFaceName, face, LF_FACESIZE - 1);
    bool found = false;
    HDC dc = GetDC(nullptr);
    EnumFontFamiliesExW(
        dc, &lf, [](const LOGFONTW*, const TEXTMETRICW*, DWORD, LPARAM p) -> int { *(bool*)p = true; return 0; },
        (LPARAM)&found, 0);
    ReleaseDC(nullptr, dc);
    return found;
}

HFONT MakeFont(double pt, int weight, const std::wstring& face) {
    return CreateFontW(-(int)std::lround(pt * g_dpi / 72.0 * g_zoom), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH,
                       face.c_str());
}

void CreateFonts() {
    for (HFONT f : {g_fBody, g_fBodyMed, g_fSmall, g_fSection, g_fTitle, g_fValue, g_fBadge, g_fHeading, g_fMono})
        if (f) DeleteObject(f);
    g_fBody = MakeFont(10, FW_NORMAL, g_face);
    g_fBodyMed = MakeFont(10, FW_SEMIBOLD, g_face);
    g_fSmall = MakeFont(9, FW_NORMAL, g_face);
    g_fSection = MakeFont(8, FW_SEMIBOLD, g_face);
    g_fBadge = MakeFont(8.5, FW_SEMIBOLD, g_face);
    g_fHeading = MakeFont(11.5, FW_SEMIBOLD, g_faceDisplay);
    g_fMono = MakeFont(9, FW_NORMAL, L"Consolas");
    g_fTitle = MakeFont(14, FW_SEMIBOLD, g_faceDisplay);
    g_fValue = MakeFont(20, FW_SEMIBOLD, g_faceDisplay);
    HDC dc = GetDC(nullptr);
    HGDIOBJ o = SelectObject(dc, g_fBody);
    TEXTMETRICW tm;
    GetTextMetricsW(dc, &tm);
    g_fontPxH = tm.tmHeight;
    SelectObject(dc, o);
    ReleaseDC(nullptr, dc);

    if (g_headerIcon) DestroyIcon(g_headerIcon);
    g_headerIcon = nullptr;
    using LoadIconScaleFn = HRESULT(WINAPI*)(HINSTANCE, PCWSTR, int, int, HICON*);
    auto fn = reinterpret_cast<LoadIconScaleFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("comctl32.dll"), "LoadIconWithScaleDown")));
    int sz = S(40);
    if (!fn || FAILED(fn(g_inst, MAKEINTRESOURCEW(1), sz, sz, &g_headerIcon)))
        g_headerIcon = (HICON)LoadImageA(g_inst, MAKEINTRESOURCEA(1), IMAGE_ICON, sz, sz, LR_DEFAULTCOLOR);
}

void ApplyFonts() {
    for (auto& c : g_ctls) {
        HWND h = Ctl(c.id);
        if (!h) continue;
        SendMessageW(h, WM_SETFONT, (WPARAM)g_fBody, FALSE);
        if (c.kind == Kind::Combo) {
            SendMessageW(h, CB_SETITEMHEIGHT, (WPARAM)-1, S(20));
            SendMessageW(h, CB_SETITEMHEIGHT, 0, S(22));
        }
    }
    SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, S(420));
}

int DpiOf(HWND hw) {
    using Fn = UINT(WINAPI*)(HWND);
    static auto fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("user32.dll"), "GetDpiForWindow")));
    if (fn && hw) return (int)fn(hw);
    HDC dc = GetDC(nullptr);
    int d = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    return d;
}

void AdjustRect(RECT* r, DWORD style, DWORD ex) {
    using Fn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static auto fn = reinterpret_cast<Fn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("user32.dll"), "AdjustWindowRectExForDpi")));
    if (fn) fn(r, style, FALSE, ex, (UINT)g_dpi);
    else AdjustWindowRectEx(r, style, FALSE, ex);
}

// Title bar in the app's background colour, rounded corners (Windows 11; ignored elsewhere).
void StyleTitleBar(HWND wnd, COLORREF caption) {
    using Fn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    HMODULE dwm = LoadLibraryA("dwmapi.dll");
    if (!dwm) return;
    if (auto fn = reinterpret_cast<Fn>(reinterpret_cast<void*>(GetProcAddress(dwm, "DwmSetWindowAttribute")))) {
        fn(wnd, 35 /*DWMWA_CAPTION_COLOR*/, &caption, sizeof(caption));
        int round = 2; /*DWMWCP_ROUND*/
        fn(wnd, 33 /*DWMWA_WINDOW_CORNER_PREFERENCE*/, &round, sizeof(round));
    }
}

// ------------------------------------------------------------------ tooltips

void Tip(const char* text, HWND hw) {
    TOOLINFOA ti{};
    ti.cbSize = sizeof(ti);
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = g_wnd;
    ti.uId = (UINT_PTR)hw;
    ti.lpszText = const_cast<char*>(text);
    SendMessageA(g_tip, TTM_ADDTOOLA, 0, (LPARAM)&ti);
}

// Labels are painted, not windows: they get rectangle tools, renewed on every layout.
void UpdateLabelTips() {
    for (int i = 0; i < g_labelTools; ++i) {
        TOOLINFOA ti{};
        ti.cbSize = sizeof(ti);
        ti.hwnd = g_wnd;
        ti.uId = 5000 + i;
        SendMessageA(g_tip, TTM_DELTOOLA, 0, (LPARAM)&ti);
    }
    g_labelTools = 0;
    for (auto& l : g_labels) {
        if (!l.tip) continue;
        TOOLINFOA ti{};
        ti.cbSize = sizeof(ti);
        ti.uFlags = TTF_SUBCLASS;
        ti.hwnd = g_wnd;
        ti.uId = 5000 + g_labelTools++;
        ti.rect = Px(l.r);
        ti.lpszText = const_cast<char*>(l.tip);
        SendMessageA(g_tip, TTM_ADDTOOLA, 0, (LPARAM)&ti);
    }
}

// ------------------------------------------------------------------ placing child windows

void Place() {
    for (auto& c : g_ctls) {
        HWND h = Ctl(c.id);
        const Placement* p = nullptr;
        for (auto& q : g_places)
            if (q.id == c.id) p = &q;
        if (!p) {
            ShowWindow(h, SW_HIDE);
            continue;
        }
        RECT r = Px(p->r);
        int w = r.right - r.left, hh = r.bottom - r.top;
        if (c.kind == Kind::Edit) {
            int unitW = 0;
            for (auto& f : g_fields)
                if (f.id == c.id && !f.unit.empty()) unitW = S(26);
            int eh = g_fontPxH + S(2);
            SetWindowPos(h, nullptr, r.left + S(10), r.top + (hh - eh) / 2, w - S(20) - unitW, eh, SWP_NOZORDER | SWP_NOACTIVATE);
        } else if (c.kind == Kind::Combo) {
            SetWindowPos(h, nullptr, r.left, r.top, w, S(240), SWP_NOZORDER | SWP_NOACTIVATE);
            RECT wr;
            GetWindowRect(h, &wr);
            int ch = wr.bottom - wr.top;
            SetWindowPos(h, nullptr, r.left, r.top + (hh - ch) / 2, w, S(240), SWP_NOZORDER | SWP_NOACTIVATE);
        } else {
            SetWindowPos(h, nullptr, r.left, r.top, w, hh, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        ShowWindow(h, SW_SHOWNA);
    }
    UpdateLabelTips();
}

// Sizes the window to the layout. If it would not fit on the screen, everything is scaled down
// a little (not below 75 %) instead of running off the bottom.
void FitWindow(bool center, const RECT* suggested = nullptr) {
    HMONITOR mon = MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    RECT work = mi.rcWork;
    DWORD style = (DWORD)GetWindowLongPtrW(g_wnd, GWL_STYLE), ex = (DWORD)GetWindowLongPtrW(g_wnd, GWL_EXSTYLE);
    RECT frame{0, 0, 0, 0};
    AdjustRect(&frame, style, ex);
    double avail = (work.bottom - work.top) - (frame.bottom - frame.top) - 8;
    double need = g_designH * g_dpi / 96.0;
    double zoom = std::clamp(avail / need, 0.75, 1.0);
    if (std::fabs(zoom - g_zoom) > 0.002) {
        g_zoom = zoom;
        CreateFonts();
        ApplyFonts();
    }
    Place();
    RECT r{0, 0, S(kDesignW), S(g_designH)};
    AdjustRect(&r, style, ex);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    RECT wr;
    GetWindowRect(g_wnd, &wr);
    int x = suggested ? suggested->left : wr.left, y = suggested ? suggested->top : wr.top;
    if (center) {
        x = work.left + ((work.right - work.left) - ww) / 2;
        y = work.top + ((work.bottom - work.top) - wh) / 2;
    }
    if (y + wh > work.bottom) y = std::max<int>(work.top, work.bottom - wh);
    if (x + ww > work.right) x = std::max<int>(work.left, work.right - ww);
    SetWindowPos(g_wnd, nullptr, x, y, ww, wh, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void Relayout() {
    Layout();
    FitWindow(false);
}

// ------------------------------------------------------------------ drawing primitives

gp::Graphics* g_g = nullptr;  // current GDI+ target (flushed before GDI text)

void RoundPath(gp::GraphicsPath& p, gp::RectF r, float rad) {
    float d = std::min({rad * 2, r.Width, r.Height});
    if (d <= 0.5f) {
        p.AddRectangle(r);
        return;
    }
    p.AddArc(r.X, r.Y, d, d, 180, 90);
    p.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    p.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    p.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    p.CloseFigure();
}
void FillRound(gp::Graphics& g, gp::RectF r, float rad, const gp::Brush& b) {
    gp::GraphicsPath p;
    RoundPath(p, r, rad);
    g.FillPath(&b, &p);
}
void FillRound(gp::Graphics& g, gp::RectF r, float rad, gp::Color c) {
    gp::SolidBrush b(c);
    FillRound(g, r, rad, b);
}
void StrokeRound(gp::Graphics& g, gp::RectF r, float rad, gp::Color c, float width) {
    float i = width / 2;
    gp::RectF q(r.X + i, r.Y + i, r.Width - width, r.Height - width);
    gp::GraphicsPath p;
    RoundPath(p, q, std::max(0.0f, rad - i));
    gp::Pen pen(c, width);
    g.DrawPath(&pen, &p);
}
void Circle(gp::Graphics& g, float cx, float cy, float r, gp::Color c) {
    gp::SolidBrush b(c);
    g.FillEllipse(&b, cx - r, cy - r, 2 * r, 2 * r);
}

void Text(HDC dc, const std::wstring& t, RECT r, HFONT f, COLORREF c, UINT fmt) {
    if (g_g) g_g->Flush(gp::FlushIntentionSync);
    HGDIOBJ o = SelectObject(dc, f);
    SetTextColor(dc, c);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, t.c_str(), -1, &r, fmt | DT_NOPREFIX);
    SelectObject(dc, o);
}
int TextWidth(HDC dc, const std::wstring& t, HFONT f) {
    HGDIOBJ o = SelectObject(dc, f);
    SIZE s{};
    GetTextExtentPoint32W(dc, t.c_str(), (int)t.size(), &s);
    SelectObject(dc, o);
    return s.cx;
}

// Line icons on a 16 x 16 grid (like the mockup's SVGs).
void DrawGlyph(gp::Graphics& g, Icon icon, float x, float y, float size, gp::Color c) {
    float k = size / 16.0f;
    auto P = [&](float px, float py) { return gp::PointF(x + px * k, y + py * k); };
    gp::Pen pen(c, std::max(1.0f, 1.6f * k));
    pen.SetLineCap(gp::LineCapRound, gp::LineCapRound, gp::DashCapRound);
    pen.SetLineJoin(gp::LineJoinRound);
    auto line = [&](float a, float b, float cc, float d) { g.DrawLine(&pen, P(a, b), P(cc, d)); };
    auto ring = [&](float cx, float cy, float r) { g.DrawEllipse(&pen, x + (cx - r) * k, y + (cy - r) * k, 2 * r * k, 2 * r * k); };
    auto dot = [&](float cx, float cy, float r) { Circle(g, x + cx * k, y + cy * k, r * k, c); };
    switch (icon) {
    case IcoKeyboard: {
        gp::GraphicsPath p;
        RoundPath(p, gp::RectF(x + 1.5f * k, y + 4 * k, 13 * k, 8.5f * k), 1.5f * k);
        g.DrawPath(&pen, &p);
        for (float dx : {4.0f, 6.5f, 9.0f, 11.5f}) dot(dx, 7, 0.8f);
        line(5, 10, 11, 10);
        break;
    }
    case IcoTarget:
        ring(8, 8, 5.5f);
        dot(8, 8, 1.7f);
        line(8, 0.8f, 8, 2.8f);
        line(8, 13.2f, 8, 15.2f);
        line(0.8f, 8, 2.8f, 8);
        line(13.2f, 8, 15.2f, 8);
        break;
    case IcoArrows:
        line(5, 14, 5, 4);
        line(2.5f, 6.5f, 5, 4);
        line(5, 4, 7.5f, 6.5f);
        line(11, 2, 11, 12);
        line(8.5f, 9.5f, 11, 12);
        line(11, 12, 13.5f, 9.5f);
        break;
    case IcoSliders:
        line(2, 4.5f, 9, 4.5f);
        line(12, 4.5f, 14, 4.5f);
        line(2, 11.5f, 4, 11.5f);
        line(7, 11.5f, 14, 11.5f);
        ring(10.5f, 4.5f, 1.6f);
        ring(5.5f, 11.5f, 1.6f);
        break;
    case IcoLearn:
        ring(8, 8, 5.5f);
        dot(8, 8, 2.4f);
        break;
    case IcoRefresh:
        g.DrawArc(&pen, x + 2.5f * k, y + 2.5f * k, 11 * k, 11 * k, 300, 280);
        line(13.2f, 2.6f, 13.3f, 5.8f);
        line(13.3f, 5.8f, 10.1f, 5.9f);
        break;
    case IcoInfo:
        ring(8, 8, 6.2f);
        line(8, 7.2f, 8, 11);
        dot(8, 4.9f, 0.95f);
        break;
    case IcoFolder: {
        gp::GraphicsPath p;
        p.AddLine(P(1.8f, 4), P(6, 4));
        p.AddLine(P(6, 4), P(7.5f, 5.6f));
        p.AddLine(P(7.5f, 5.6f), P(14.2f, 5.6f));
        p.AddLine(P(14.2f, 5.6f), P(14.2f, 12.6f));
        p.AddLine(P(14.2f, 12.6f), P(1.8f, 12.6f));
        p.CloseFigure();
        g.DrawPath(&pen, &p);
        break;
    }
    case IcoCapture:
        ring(8, 8, 6);
        dot(8, 8, 3);
        break;
    default:
        break;
    }
}

// ------------------------------------------------------------------ status texts

std::wstring FileTimeText(uint64_t t) {
    FILETIME ft{(DWORD)t, (DWORD)(t >> 32)}, local;
    SYSTEMTIME st, now;
    if (!t || !FileTimeToLocalFileTime(&ft, &local) || !FileTimeToSystemTime(&local, &st)) return L"";
    GetLocalTime(&now);
    // whole days between the two local dates
    auto dayNumber = [](SYSTEMTIME d) {
        d.wHour = d.wMinute = d.wSecond = d.wMilliseconds = 0;
        d.wDayOfWeek = 0;
        FILETIME f;
        SystemTimeToFileTime(&d, &f);
        return (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) / (24ull * 3600 * 10000000);
    };
    uint64_t days = dayNumber(now) - dayNumber(st);
    wchar_t b[48];
    if (days == 0) swprintf(b, 48, L"today, %02d:%02d", st.wHour, st.wMinute);
    else if (days == 1) swprintf(b, 48, L"yesterday, %02d:%02d", st.wHour, st.wMinute);
    else swprintf(b, 48, L"%02d.%02d., %02d:%02d", st.wDay, st.wMonth, st.wHour, st.wMinute);
    return b;
}

enum class RefState { None, Set, Partial, OtherSpace };
RefState RefInfo(std::wstring& text) {
    bool set[2];
    uint64_t time;
    bool other;
    if (g_connected) {
        set[0] = g_status.refSet[0];
        set[1] = g_status.refSet[1];
        time = g_status.refTime;
        other = g_status.refOtherSpace;
    } else {
        set[0] = g_refFromFile.set[0];
        set[1] = g_refFromFile.set[1];
        time = g_refFromFile.space >= 0 ? g_refFromFile.time : 0;
        other = false;
    }
    if (other) {
        text = L"!  Set again (other space)";
        return RefState::OtherSpace;
    }
    if (!set[0] && !set[1]) {
        text = L"!  No reference point";
        return RefState::None;
    }
    text = L"\u2713  Set " + FileTimeText(time);
    if (!set[0] || !set[1]) {
        text += set[0] ? L" (left)" : L" (right)";
        return RefState::Partial;
    }
    return RefState::Set;
}

struct HeaderInfo {
    std::wstring main, muted;
    COLORREF bg, fg, mutedFg, dot;
    bool hollow;
};
HeaderInfo HeaderState() {
    const auto& s = g_status;
    if (!g_shm) return {L"Shared memory unavailable", L"", kRedSoft, kRed, kRed, kRed, false};
    if (!g_connected) return {L"Waiting for an OpenXR game", L"", kNeutralSoft, kInk2, kInk3, kInk3, true};
    std::wstring app = s.appName[0] ? Wd(s.appName) : L"OpenXR app";
    if (!s.handTracking) return {L"Connected \u00b7 " + app, L"  \u00b7  no hand tracking", kAmberSoft, kAmber, kAmber, kOrange, false};
    if (!s.enabled) return {L"Connected \u00b7 " + app, L"  \u00b7  key output off", kAmberSoft, kAmber, kAmber, kOrange, false};
    if (g_lastApplied.foregroundOnly && !s.foreground)
        return {L"Connected \u00b7 " + app, L"  \u00b7  not in focus: keys held back", kAmberSoft, kAmber, kAmber, kOrange, false};
    std::wstring muted = s.space == hhk::SpaceLocal ? L"  \u00b7  no play area: recenter moves the reference"
                                                    : L"  \u00b7  hand tracking active";
    return {L"Connected \u00b7 " + app, muted, kGreenSoft, kGreen, RGB(77, 138, 96), kGreenDot, false};
}

// ------------------------------------------------------------------ info bar

void Message(const std::wstring& s, Msg kind = Msg::Info) {
    g_msg = s;
    g_msgKind = kind;
    g_msgAt = GetTickCount64();
    g_msgTime = TimeNow();
    RECT r = Px(g_info);
    InvalidateRect(g_wnd, &r, FALSE);
}

// ------------------------------------------------------------------ painting the window

void PaintHeader(HDC dc, gp::Graphics& g) {
    if (g_headerIcon) {
        g.Flush(gp::FlushIntentionSync);
        DrawIconEx(dc, S(20), S(14), g_headerIcon, S(40), S(40), 0, nullptr, DI_NORMAL);
    }
    Text(dc, L"HandHeightKey", RECT{S(72), S(13), S(500), S(40)}, g_fTitle, kInk, DT_LEFT | DT_SINGLELINE);
    Text(dc, L"Hand gestures \u2192 keys & apps  \u00b7  v" HHK_VERSION_W, RECT{S(72), S(38), S(500), S(58)}, g_fSmall, kInk3,
         DT_LEFT | DT_SINGLELINE);

    HeaderInfo hi = HeaderState();
    int wMain = TextWidth(dc, hi.main, g_fBodyMed), wMuted = hi.muted.empty() ? 0 : TextWidth(dc, hi.muted, g_fSmall);
    int pw = S(34) + wMain + wMuted + S(14), ph = S(30);
    int px = S(kDesignW - 20 - 74 - 8) - pw, py = S(34) - ph / 2;  // left of the Info button
    FillRound(g, gp::RectF((float)px, (float)py, (float)pw, (float)ph), ph / 2.0f, GC(hi.bg));
    float cx = px + (float)S(17), cy = py + ph / 2.0f;
    if (hi.hollow) {
        gp::Pen pen(GC(hi.dot), F(1.5));
        g.DrawEllipse(&pen, cx - F(4), cy - F(4), F(8), F(8));
    } else {
        Circle(g, cx, cy, F(7), GC(hi.dot, 46));
        Circle(g, cx, cy, F(4), GC(hi.dot));
    }
    int tx = px + S(27);
    Text(dc, hi.main, RECT{tx, py, tx + wMain + S(4), py + ph}, g_fBodyMed, hi.fg, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (!hi.muted.empty())
        Text(dc, hi.muted, RECT{tx + wMain, py, tx + wMain + wMuted + S(4), py + ph}, g_fSmall, hi.mutedFg,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE);
}

void PaintCard(gp::Graphics& g, const DR& d) {
    gp::RectF r = Rf(d);
    FillRound(g, gp::RectF(r.X, r.Y + F(1), r.Width, r.Height), F(10), gp::Color(10, 0, 0, 0));  // soft shadow
    FillRound(g, r, F(10), GC(kCard));
    StrokeRound(g, r, F(10), GC(kLine), std::max(1.0f, F(1)));
}

void PaintFields(gp::Graphics& g, HDC dc) {
    for (auto& f : g_fields) {
        HWND h = Ctl(f.id);
        bool enabled = IsWindowEnabled(h);
        bool focus = g_focusField == f.id;
        gp::RectF r = Rf(f.r);
        FillRound(g, r, F(6), GC(enabled ? kField : kFieldDis));
        StrokeRound(g, r, F(6), GC(kFieldLine), std::max(1.0f, F(1)));
        float bw = focus ? F(2) : F(1.2);
        gp::Pen pen(GC(focus ? kBlue : (enabled ? RGB(154, 160, 170) : kFieldLine)), bw);
        float yb = r.Y + r.Height - bw / 2;
        g.DrawLine(&pen, r.X + F(5), yb, r.X + r.Width - F(5), yb);
        if (!f.unit.empty()) {
            RECT ur = Px(f.r);
            ur.right -= S(10);
            Text(dc, f.unit, ur, g_fSmall, enabled ? kInk3 : kFieldLine, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
    }
}

void PaintLeftCard(HDC dc, gp::Graphics& g) {
    PaintCard(g, g_leftCard);
    const DR& c = g_leftCard;
    gp::Pen div(GC(kLine), std::max(1.0f, F(1)));
    for (auto& s : g_sections) {
        if (s.divider) g.DrawLine(&div, F(c.x + 1), F(s.y - 12), F(c.x + c.w - 1), F(s.y - 12));
        DrawGlyph(g, s.icon, F(c.x + 16), F(s.y + 1), F(15), GC(kBlue));
        Text(dc, s.title, RECT{S(c.x + 40), S(s.y), S(c.x + 400), S(s.y + 18)}, g_fSection, kInk3,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    for (int y : g_dividers) g.DrawLine(&div, F(c.x + 1), F(y), F(c.x + c.w - 1), F(y));
    for (auto& l : g_labels) Text(dc, l.text, Px(l.r), g_fBody, kInk2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    for (auto& h : g_hints) Text(dc, h.second, Px(h.first), g_fSmall, kInk3, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintFields(g, dc);

    std::wstring t;
    RefState st = RefInfo(t);
    COLORREF bg = st == RefState::Set ? kGreenSoft : st == RefState::None ? kRedSoft : kAmberSoft;
    COLORREF fg = st == RefState::Set ? kGreen : st == RefState::None ? kRed : kAmber;
    FillRound(g, Rf(g_refPill), F(6), GC(bg));
    RECT pr = Px(g_refPill);
    pr.left += S(10);
    Text(dc, t, pr, g_fBodyMed, fg, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}

// ---- live view

float ThresholdOf(int h) {
    float t = 0.2f;
    hhk::ParseFloat(GetText(kThrId[h]), t);
    return t;
}
float HystOf() {
    float t = 0.1f;
    hhk::ParseFloat(GetText(ID_HHK_HYST), t);
    return std::max(0.0f, t);
}

void PaintLive(HDC dc, gp::Graphics& g) {
    PaintCard(g, g_liveCard);
    const DR& c = g_liveCard;
    const auto& s = g_status;
    ULONGLONG now = GetTickCount64();

    Text(dc, L"LIVE", RECT{S(c.x + 16), S(c.y + 14), S(c.x + 200), S(c.y + 32)}, g_fSection, kInk3,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    if (g_connected) {
        bool up = s.triggered != 0;
        std::wstring b = up ? L"\u25b2  UP" : L"\u25bc  DOWN";
        int bw = TextWidth(dc, b, g_fBadge) + S(18), bh = S(22);
        int bx = S(c.x + c.w - 16) - bw, by = S(c.y + 12);
        FillRound(g, gp::RectF((float)bx, (float)by, (float)bw, (float)bh), bh / 2.0f, GC(up ? kRedSoft : kNeutralSoft));
        Text(dc, b, RECT{bx, by, bx + bw, by + bh}, g_fBadge, up ? kRed : kInk2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    const float hyst = HystOf();
    const int colW = (c.w - 32) / 2;
    const int plotTop = c.y + 112, plotBottom = c.y + c.h - 16 - 40 - 30;
    for (int h = 0; h < 2; ++h) {
        const int colX = c.x + 16 + h * colW;
        const float cx = F(colX + colW / 2.0);
        const int axis = Sel(kAxisId[h]);
        const bool off = axis == hhk::AxisOff;
        const float thr = ThresholdOf(h);
        const float top = thr + 0.6f, bottom = thr - hyst - 0.9f;
        auto yOf = [&](float v) {
            float t = std::clamp((top - v) / (top - bottom), 0.0f, 1.0f);
            return F(plotTop + t * (plotBottom - plotTop));
        };
        RECT valR{S(colX), S(c.y + 40), S(colX + colW), S(c.y + 76)};
        RECT subR{S(colX - 6), S(c.y + 78), S(colX + colW + 6), S(c.y + 96)};
        RECT nameR{S(colX), S(plotBottom + 8), S(colX + colW), S(plotBottom + 28)};
        std::wstring name = std::wstring(h ? L"Right" : L"Left");
        std::wstring axisName = std::wstring(L" \u00b7 ") + Wd(hhk::kAxisNames[axis]);

        // name row: "Right" bold + " · up"
        int wn = TextWidth(dc, name, g_fBodyMed), wa = TextWidth(dc, axisName, g_fBody);
        int nx = (nameR.left + nameR.right - wn - wa) / 2;
        Text(dc, name, RECT{nx, nameR.top, nx + wn + 2, nameR.bottom}, g_fBodyMed, off ? kInk3 : kInk, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        Text(dc, axisName, RECT{nx + wn, nameR.top, nx + wn + wa + 4, nameR.bottom}, g_fBody, kInk3, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        // track
        gp::RectF track(cx - F(6), F(plotTop), F(12), F(plotBottom - plotTop));
        if (off) {
            FillRound(g, track, F(6), GC(RGB(240, 241, 244)));
            Text(dc, L"off", valR, g_fValue, kInk3, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
            Text(dc, L"not used", subR, g_fSmall, kInk3, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            continue;
        }
        const float yRaise = yOf(thr), yLower = yOf(thr - hyst), yRef = yOf(0.0f);
        if (yRaise > F(plotTop) + 1) {
            gp::RectF zone(cx - F(40), F(plotTop), F(80), yRaise - F(plotTop));
            gp::LinearGradientBrush zb(gp::PointF(0, zone.Y - 1), gp::PointF(0, zone.Y + zone.Height + 1), GC(kRed, 12), GC(kRed, 42));
            FillRound(g, zone, F(8), zb);
        }
        FillRound(g, track, F(6), GC(RGB(236, 238, 242)));

        auto dashed = [&](float y, COLORREF col, float width, std::initializer_list<float> pattern) {
            gp::Pen p(GC(col), width);
            std::vector<gp::REAL> pat(pattern);
            p.SetDashPattern(pat.data(), (INT)pat.size());
            p.SetDashCap(gp::DashCapRound);
            g.DrawLine(&p, cx - F(35), y, cx + F(35), y);
        };
        if (0.0f <= top && 0.0f >= bottom) {
            dashed(yRef, RGB(154, 160, 170), F(1.2), {2.5f, 3.5f});
            RECT lr{S(colX), (int)yRef - S(9), (int)(cx - F(41)), (int)yRef + S(9)};
            Text(dc, L"ref", lr, g_fSmall, kInk3, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        dashed(yLower, kOrange, F(2), {3.5f, 2.0f});
        {
            gp::Pen p(GC(kRed), F(2.5));
            p.SetLineCap(gp::LineCapRound, gp::LineCapRound, gp::DashCapRound);
            g.DrawLine(&p, cx - F(35), yRaise, cx + F(35), yRaise);
        }
        RECT tr{(int)(cx + F(41)), (int)yRaise - S(9), S(colX + colW + 8), (int)yRaise + S(9)};
        Text(dc, Fw(L"%.2f", thr), tr, g_fBadge, kRed, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        RECT lr2{(int)(cx + F(41)), (int)yLower - S(9), S(colX + colW + 8), (int)yLower + S(9)};
        Text(dc, Fw(L"%.2f", thr - hyst), lr2, g_fSmall, kOrange, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        bool valid = g_connected && s.valid[h] && s.axis[h] == axis && g_dispValid[h];
        if (!valid) {
            std::wstring why = !g_connected ? L"waiting for game"
                               : s.axis[h] != axis ? L"\u2026"
                               : !s.refSet[h] ? L"no reference point"
                                              : L"not tracked";
            bool bad = g_connected && s.axis[h] == axis && !s.refSet[h];
            Text(dc, L"\u2013", valR, g_fValue, kInk3, DT_CENTER | DT_BOTTOM | DT_SINGLELINE);
            Text(dc, why, subR, g_fSmall, bad ? kRed : kInk3, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            continue;
        }
        const float v = g_disp[h];
        const bool beyond = v > thr;
        const COLORREF dotC = beyond ? kRed : kBlue;

        // value: "0.27" big + " m"
        std::wstring num = Fw(L"%.2f", std::fabs(v) < 0.005f ? 0.0f : v), unit = L" m";  // no "-0.00"
        int w1 = TextWidth(dc, num, g_fValue), w2 = TextWidth(dc, unit, g_fBody);
        int vx = (valR.left + valR.right - w1 - w2) / 2;
        Text(dc, num, RECT{vx, valR.top, vx + w1 + 2, valR.bottom}, g_fValue, kInk, DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
        Text(dc, unit, RECT{vx + w1, valR.top, vx + w1 + w2 + 2, valR.bottom - S(4)}, g_fBody, kInk3, DT_LEFT | DT_BOTTOM | DT_SINGLELINE);
        std::wstring delta = beyond ? Fw(L"+%.2f m beyond trigger", v - thr) : Fw(L"%.2f m to trigger", thr - v);
        Text(dc, delta, subR, beyond ? g_fBadge : g_fSmall, beyond ? kRed : kInk3, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        // trail: from the oldest value of the last 0.6 s to now
        float yDot = yOf(v);
        if (!g_hist[h].empty()) {
            float yOld = yOf(g_hist[h].front().second);
            if (std::fabs(yOld - yDot) > F(3)) {
                float y0 = std::min(yOld, yDot), y1 = std::max(yOld, yDot);
                gp::LinearGradientBrush tb(gp::PointF(0, yOld), gp::PointF(0, yDot), GC(kBlue, 0), GC(dotC, 170));
                FillRound(g, gp::RectF(cx - F(4), y0, F(8), y1 - y0), F(4), tb);
            }
        }
        // pulse when the key fires
        if (g_pulseAt && now - g_pulseAt < 500 && beyond) {
            float t = (now - g_pulseAt) / 500.0f;
            gp::Pen pp(GC(kRed, (BYTE)(150 * (1 - t))), F(3) * (1 - t) + F(0.5));
            float rr = F(10 + 20 * t);
            g.DrawEllipse(&pp, cx - rr, yDot - rr, 2 * rr, 2 * rr);
        }
        Circle(g, cx, yDot, F(15), GC(dotC, 40));
        Circle(g, cx, yDot, F(10.5), GC(RGB(255, 255, 255)));
        Circle(g, cx, yDot, F(8), GC(dotC));
    }

    // footer
    gp::Pen div(GC(kLine), std::max(1.0f, F(1)));
    float fy = F(c.y + c.h - 40);
    g.DrawLine(&div, F(c.x + 16), fy, F(c.x + c.w - 16), fy);
    RECT fr{S(c.x + 16), S(c.y + c.h - 40), S(c.x + c.w - 16), S(c.y + c.h - 8)};
    if (g_connected) {
        std::wstring k = L"Keys ", kv = std::to_wstring(s.keyEvents), a = L"     App starts ", av = std::to_wstring(s.appStarts);
        std::wstring hb = s.suppressed ? L"     Held back " : L"", hv = s.suppressed ? std::to_wstring(s.suppressed) : L"";
        int x = fr.left;
        for (auto [t, f, col] : {std::tuple{k, g_fSmall, kInk3}, std::tuple{kv, g_fBadge, kInk}, std::tuple{a, g_fSmall, kInk3},
                                 std::tuple{av, g_fBadge, kInk}, std::tuple{hb, g_fSmall, kAmber}, std::tuple{hv, g_fBadge, kAmber}}) {
            int w = TextWidth(dc, t, f);
            Text(dc, t, RECT{x, fr.top, x + w + 2, fr.bottom}, f, col, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            x += w;
        }
    }
    if (!(g_connected && s.suppressed))  // no room for both
        Text(dc, L"from reference point", fr, g_fSmall, kInk3, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

void PaintInfo(HDC dc, gp::Graphics& g) {
    Msg kind = g_msgKind;
    if (kind == Msg::Ok && GetTickCount64() - g_msgAt > 6000) kind = Msg::Info;  // fades back after a while
    COLORREF bg, stripe, fg;
    std::wstring prefix;
    switch (kind) {
    case Msg::Ok: bg = kGreenSoft; stripe = kGreenDot; fg = RGB(20, 83, 45); prefix = L"\u2713  "; break;
    case Msg::Err: bg = kRedSoft; stripe = kRed; fg = RGB(153, 27, 27); prefix = L"!  "; break;
    case Msg::Busy: bg = RGB(232, 239, 254); stripe = kBlue; fg = RGB(30, 58, 138); prefix = L"\u25cf  "; break;
    default: bg = kNeutralSoft; stripe = RGB(176, 181, 189); fg = kInk2; break;
    }
    gp::RectF r = Rf(g_info);
    FillRound(g, r, F(8), GC(bg));
    {
        gp::GraphicsPath p;
        RoundPath(p, r, F(8));
        g.SetClip(&p);
        gp::SolidBrush sb(GC(stripe));
        g.FillRectangle(&sb, r.X, r.Y, F(3.5), r.Height);
        g.ResetClip();
    }
    RECT tr = Px(g_info);
    tr.left += S(16);
    tr.right -= S(90);
    Text(dc, prefix + g_msg, tr, g_fBody, fg, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    RECT tm = Px(g_info);
    tm.right -= S(14);
    Text(dc, g_msgTime, tm, g_fSmall, kind == Msg::Info ? kInk3 : fg, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

bool Hits(const RECT& paint, const DR& d) {
    RECT r = Px(d), x;
    return IntersectRect(&x, &paint, &r) != 0;
}

void PaintAll(HDC target, const RECT& paint) {
    RECT cr;
    GetClientRect(g_wnd, &cr);
    int w = cr.right, h = cr.bottom;
    if (w <= 0 || h <= 0) return;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, w, h);
    HGDIOBJ ob = SelectObject(dc, bmp);
    {
        gp::Graphics g(dc);
        g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(gp::PixelOffsetModeHalf);
        g_g = &g;
        gp::SolidBrush bg(GC(kBg));
        g.FillRectangle(&bg, 0, 0, w, h);
        if (Hits(paint, g_header)) PaintHeader(dc, g);
        if (Hits(paint, g_leftCard)) PaintLeftCard(dc, g);
        if (Hits(paint, g_liveCard)) PaintLive(dc, g);
        if (Hits(paint, g_info)) PaintInfo(dc, g);
        g.Flush(gp::FlushIntentionSync);
        g_g = nullptr;
    }
    BitBlt(target, paint.left, paint.top, paint.right - paint.left, paint.bottom - paint.top, dc, paint.left, paint.top, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// ------------------------------------------------------------------ owner-drawn controls

void DrawItem(const DRAWITEMSTRUCT* di) {
    const int id = (int)di->CtlID;
    const Kind kind = KindOf(id);
    RECT rc = di->rcItem;
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    HDC dc = CreateCompatibleDC(di->hDC);
    HBITMAP bmp = CreateCompatibleBitmap(di->hDC, w, h);
    HGDIOBJ ob = SelectObject(dc, bmp);
    const bool hot = g_hot == di->hwndItem, down = (di->itemState & ODS_SELECTED) != 0;
    const bool dis = (di->itemState & ODS_DISABLED) != 0;
    const bool focus = (di->itemState & ODS_FOCUS) && !(di->itemState & ODS_NOFOCUSRECT);
    wchar_t buf[128] = {};
    GetWindowTextW(di->hwndItem, buf, 128);
    std::wstring text = buf;
    {
        gp::Graphics g(dc);
        g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(gp::PixelOffsetModeHalf);
        g_g = &g;
        gp::SolidBrush card(GC(id == ID_HHK_INFO ? kBg : kCard));
        g.FillRectangle(&card, 0, 0, w, h);
        g.SetPixelOffsetMode(gp::PixelOffsetModeNone);  // keeps the right/bottom border inside the control
        gp::RectF r(0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f);
        float rad = F(6);

        switch (kind) {
        case Kind::Btn:
        case Kind::Accent:
        case Kind::Ghost: {
            COLORREF fill, fg = kInk, icoC = kBlue;
            if (kind == Kind::Accent) {
                fill = dis ? RGB(147, 172, 236) : down ? kBlueDown : hot ? kBlueHot : kBlue;
                fg = icoC = RGB(255, 255, 255);
                FillRound(g, r, rad, GC(fill));
            } else if (kind == Kind::Btn) {
                fill = down ? RGB(238, 240, 243) : hot ? RGB(246, 247, 249) : kCard;
                FillRound(g, r, rad, GC(fill));
                StrokeRound(g, r, rad, GC(RGB(212, 214, 219)), std::max(1.0f, F(1)));
                if (dis) fg = icoC = kInk3;
            } else {
                if (hot || down) FillRound(g, r, rad, GC(down ? RGB(232, 234, 238) : RGB(241, 242, 244)));
                fg = dis ? kInk3 : kInk2;
            }
            Icon icon = IconOf(id);
            int tw = TextWidth(dc, text, g_fBodyMed);
            int iw = icon != IcoNone ? S(15) + S(7) : 0;
            int x = (w - tw - iw) / 2;
            if (icon != IcoNone) DrawGlyph(g, icon, (float)x, (h - F(15)) / 2, F(15), GC(icoC));
            Text(dc, text, RECT{x + iw, 0, x + iw + tw + 2, h}, g_fBodyMed, fg, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            break;
        }
        case Kind::Toggle: {
            bool on = Tog(id);
            float sw = F(38), sh = F(20), sy = (h - sh) / 2;
            gp::RectF sr(F(1), sy, sw, sh);
            if (on) {
                FillRound(g, sr, sh / 2, GC(dis ? RGB(170, 190, 238) : hot ? kBlueHot : kBlue));
                Circle(g, sr.X + sw - sh / 2, sy + sh / 2, F(6), GC(RGB(255, 255, 255)));
            } else {
                FillRound(g, sr, sh / 2, GC(hot && !dis ? RGB(243, 244, 246) : kCard));
                StrokeRound(g, sr, sh / 2, GC(dis ? kFieldLine : RGB(141, 146, 155)), F(1.5));
                Circle(g, sr.X + sh / 2, sy + sh / 2, F(5.5), GC(dis ? kFieldLine : RGB(107, 112, 121)));
            }
            if (!text.empty())
                Text(dc, text, RECT{S(50), 0, w, h}, g_fBody, dis ? kInk3 : (on ? kInk : kInk2), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            if (focus) StrokeRound(g, gp::RectF(sr.X - F(1), sr.Y - F(1), sr.Width + F(2), sr.Height + F(2)), sh / 2 + F(1), GC(kBlue, 120), F(1.5));
            break;
        }
        case Kind::Seg: {
            bool first = id == ID_HHK_MODE_TAP;
            bool selected = (first ? hhk::ModeTap : hhk::ModeHold) == g_mode;
            // shared track: each half paints its part, rounded on its outer side only
            gp::RectF track = first ? gp::RectF(0, 0, (float)w + F(20), (float)h) : gp::RectF(-F(20), 0, (float)w + F(20), (float)h);
            FillRound(g, track, F(7), GC(RGB(238, 240, 243)));
            if (selected) {
                gp::RectF pill(first ? F(3) : F(1), F(3), (float)w - F(4), (float)h - F(6));
                FillRound(g, gp::RectF(pill.X, pill.Y + F(1), pill.Width, pill.Height), F(5), gp::Color(28, 0, 0, 0));
                FillRound(g, pill, F(5), GC(kCard));
            }
            Text(dc, text, RECT{0, 0, w, h}, selected ? g_fBodyMed : g_fBody, selected || hot ? kInk : kInk2,
                 DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            break;
        }
        case Kind::Expander: {
            if (hot || down) FillRound(g, r, rad, GC(RGB(246, 247, 249)));
            // chevron
            gp::Pen pen(GC(kInk3), F(1.6));
            pen.SetLineCap(gp::LineCapRound, gp::LineCapRound, gp::DashCapRound);
            float cx = F(16), cy = h / 2.0f;
            if (g_advOpen) {
                g.DrawLine(&pen, cx - F(4), cy - F(2), cx, cy + F(2));
                g.DrawLine(&pen, cx, cy + F(2), cx + F(4), cy - F(2));
            } else {
                g.DrawLine(&pen, cx - F(2), cy - F(4), cx + F(2), cy);
                g.DrawLine(&pen, cx + F(2), cy, cx - F(2), cy + F(4));
            }
            Text(dc, L"Advanced", RECT{S(30), 0, w, h}, g_fBodyMed, kInk2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            Text(dc, g_advOpen ? L"hide" : L"min. time \u00b7 tap duration \u00b7 joint \u00b7 tracking loss \u00b7 log",
                 RECT{0, 0, w - S(12), h}, g_fSmall, kInk3, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            break;
        }
        default:
            break;
        }
        if (focus && kind != Kind::Toggle)
            StrokeRound(g, r, rad, GC(kBlue, 150), F(1.5));
        g.Flush(gp::FlushIntentionSync);
        g_g = nullptr;
    }
    BitBlt(di->hDC, rc.left, rc.top, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
}

// Hover tracking for the owner-drawn buttons; a double click counts as two clicks.
WNDPROC g_btnProc = nullptr;
LRESULT CALLBACK ButtonSubclass(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_MOUSEMOVE && g_hot != h) {
        HWND old = g_hot;
        g_hot = h;
        if (old) InvalidateRect(old, nullptr, FALSE);
        InvalidateRect(h, nullptr, FALSE);
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, h, 0};
        TrackMouseEvent(&t);
    } else if (m == WM_MOUSELEAVE && g_hot == h) {
        g_hot = nullptr;
        InvalidateRect(h, nullptr, FALSE);
    } else if (m == WM_LBUTTONDBLCLK) {
        m = WM_LBUTTONDOWN;
    }
    return CallWindowProcW(g_btnProc, h, m, w, l);
}

// ------------------------------------------------------------------ creating controls

HWND MakeCtl(int id, Kind kind, const wchar_t* text, Icon icon = IcoNone, DWORD extra = 0, HWND parent = nullptr) {
    if (!parent) g_ctls.push_back({id, kind, icon});  // controls of other windows aren't laid out by Place()
    const wchar_t* cls = L"BUTTON";
    DWORD style = WS_CHILD | WS_TABSTOP | extra;
    switch (kind) {
    case Kind::Edit: cls = L"EDIT"; style |= ES_AUTOHSCROLL; break;
    case Kind::Combo: cls = L"COMBOBOX"; style |= CBS_DROPDOWNLIST | WS_VSCROLL; break;
    default: style |= BS_OWNERDRAW; break;
    }
    HWND h = CreateWindowExW(0, cls, text, style, 0, 0, 10, 10, parent ? parent : g_wnd, (HMENU)(INT_PTR)id, g_inst, nullptr);
    SendMessageW(h, WM_SETFONT, (WPARAM)g_fBody, FALSE);
    if (kind != Kind::Edit && kind != Kind::Combo) {
        WNDPROC old = (WNDPROC)SetWindowLongPtrW(h, GWLP_WNDPROC, (LONG_PTR)ButtonSubclass);
        if (!g_btnProc) g_btnProc = old;
    }
    return h;
}

template <size_t N>
HWND MakeCombo(int id, const char* const (&items)[N]) {
    HWND c = MakeCtl(id, Kind::Combo, L"");
    for (auto* s : items) SendMessageA(c, CB_ADDSTRING, 0, (LPARAM)s);
    return c;
}

void CreateControls() {
    g_tip = CreateWindowExA(WS_EX_TOPMOST, TOOLTIPS_CLASSA, nullptr, WS_POPUP | TTS_ALWAYSTIP | TTS_BALLOON | TTS_NOPREFIX,
                            CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, g_wnd, nullptr, g_inst, nullptr);
    SendMessageA(g_tip, TTM_SETDELAYTIME, TTDT_INITIAL, 450);
    SendMessageA(g_tip, TTM_SETDELAYTIME, TTDT_AUTOPOP, 30000);

    // creation order = tab order
    Tip("Key or key combination to send, joined with +. Applied about 1 s after you stop typing,\n"
        "or immediately with Enter / leaving the field.",
        MakeCtl(ID_HHK_KEY, Kind::Edit, L""));
    Tip("Also start a program, shortcut, document or website when the gesture triggers.", MakeCtl(ID_HHK_RUN, Kind::Toggle, L"Off"));
    Tip("Program (.exe), shortcut (.lnk), batch file, document or URL.", MakeCtl(ID_HHK_RUNPATH, Kind::Edit, L""));
    Tip("Choose the program, shortcut or file to start.", MakeCtl(ID_HHK_BROWSE, Kind::Btn, L"\u2026"));
    Tip("Optional command-line arguments. Put file names with spaces in quotes.", MakeCtl(ID_HHK_RUNARGS, Kind::Edit, L""));
    Tip("raise / lower / both", MakeCombo(ID_HHK_RUNON, hhk::kRunOnNames));
    Tip("For programs (.exe): if it is already running, it is not started a second time.\n"
        "Shortcuts, documents and URLs are always opened.",
        MakeCtl(ID_HHK_RUNSKIP, Kind::Toggle, L"Not if already running"));

    Tip("Key, key combination or joystick button that sets the reference point.\n"
        "Hold it for more than 1 second to also send the key once. Assign it with \"Learn...\".",
        MakeCtl(ID_HHK_REFBTN, Kind::Edit, L"", IcoNone, ES_READONLY));
    Tip("Click, then press the key (with Ctrl/Shift/Alt if wanted) or the joystick button within 5 s.\n"
        "Backspace = no button, Esc = cancel.",
        MakeCtl(ID_HHK_LEARN, Kind::Btn, L"Learn\u2026", IcoLearn));
    Tip("Click, then hold both hands in their rest position. After 3 seconds their current positions\n"
        "and your viewing direction (for 'forward') become the reference point.\n"
        "A hand that isn't tracked at that moment keeps its old reference.",
        MakeCtl(ID_HHK_SETREF, Kind::Btn, L"Set in 3 s", IcoRefresh));
    Tip("Delete the saved reference point. Nothing triggers until a new one is set.", MakeCtl(ID_HHK_CLEARREF, Kind::Ghost, L"Clear"));

    for (int h = 0; h < 2; ++h) {
        Tip("off / up / forward / back - measured from the reference point.", MakeCombo(kAxisId[h], hhk::kAxisNames));
        Tip("Threshold in metres from the reference point (red line), e.g. 0.20 = 20 cm.", MakeCtl(kThrId[h], Kind::Edit, L""));
    }
    Tip("How far a hand has to come back from its threshold to count as lowered (orange line).", MakeCtl(ID_HHK_HYST, Kind::Edit, L""));
    Tip("Click, then hold your hands where they should trigger. After 3 seconds the threshold of every\n"
        "active hand is set to its current value (along its own axis) and applied.",
        MakeCtl(ID_HHK_CAPTURE, Kind::Accent, L"Capture in 3 s", IcoCapture));

    Tip("Short key press when the hand goes beyond its threshold.", MakeCtl(ID_HHK_MODE_TAP, Kind::Seg, L"Tap"));
    Tip("Key held down while the hand stays beyond its threshold.", MakeCtl(ID_HHK_MODE_HOLD, Kind::Seg, L"Hold"));
    Tip("Tap mode: send the key again when the hand comes back past the orange line.",
        MakeCtl(ID_HHK_TAPLOWER, Kind::Toggle, L"Tap again when the hand comes back"));
    Tip("Master switch. When off, no keys are sent, but the hand values are still shown.",
        MakeCtl(ID_HHK_ENABLED, Kind::Toggle, L"Key output active"));
    Tip("Send keys and start the app only while the game window has the focus.",
        MakeCtl(ID_HHK_FGONLY, Kind::Toggle, L"Only while the game has the focus"));

    Tip("Show or hide the advanced settings.", MakeCtl(ID_HHK_ADV, Kind::Expander, L"Advanced"));
    Tip("What HandHeightKey does and how to use it.", MakeCtl(ID_HHK_INFO, Kind::Btn, L"Info", IcoInfo));
    Tip("A hand must stay beyond its threshold this long before the key is sent (0 = instantly).",
        MakeCtl(ID_HHK_MINABOVE, Kind::Edit, L"", IcoNone, ES_NUMBER));
    Tip("How long the key is held down for a tap.", MakeCtl(ID_HHK_TAPMS, Kind::Edit, L"", IcoNone, ES_NUMBER));
    Tip("palm / wrist / index_tip / middle_tip", MakeCombo(ID_HHK_JOINT, hhk::kJointNames));
    Tip("on = losing tracking while beyond the threshold counts as lowered.",
        MakeCtl(ID_HHK_RELLOSS, Kind::Toggle, L"Treat as lowered"));
    Tip("Write both hand values once per second to log.txt.", MakeCtl(ID_HHK_LOGH, Kind::Toggle, L"Write values to log.txt"));
}

// ------------------------------------------------------------------ settings <-> controls

void UpdateEnables() {
    for (int h = 0; h < 2; ++h) EnableWindow(Ctl(kThrId[h]), Sel(kAxisId[h]) != hhk::AxisOff);
    EnableWindow(Ctl(ID_HHK_TAPLOWER), g_mode == hhk::ModeTap);
    SetTextW(ID_HHK_RUN, Tog(ID_HHK_RUN) ? L"On" : L"Off");
    InvalidateRect(g_wnd, nullptr, FALSE);
}

void ConfigToControls(const hhk::Config& c) {
    g_loading = true;
    SetTog(ID_HHK_ENABLED, c.enabled);
    SetText(ID_HHK_KEY, c.key);
    SetText(ID_HHK_REFBTN, c.refButton);
    for (int h = 0; h < 2; ++h) {
        SetSel(kAxisId[h], c.axis[h]);
        SetText(kThrId[h], Fmt("%.3f", c.threshold[h]));
    }
    g_mode = c.mode;
    SetTog(ID_HHK_TAPLOWER, c.tapOnLower);
    SetText(ID_HHK_HYST, Fmt("%.3f", c.hysteresis));
    SetText(ID_HHK_MINABOVE, std::to_string(c.minAboveMs));
    SetText(ID_HHK_TAPMS, std::to_string(c.tapMs));
    SetSel(ID_HHK_JOINT, c.joint);
    SetTog(ID_HHK_RELLOSS, c.releaseOnTrackingLoss);
    SetTog(ID_HHK_LOGH, c.logHeights);
    SetTog(ID_HHK_RUN, c.runEnabled);
    SetText(ID_HHK_RUNPATH, c.runPath);
    SetText(ID_HHK_RUNARGS, c.runArgs);
    SetSel(ID_HHK_RUNON, c.runOn);
    SetTog(ID_HHK_RUNSKIP, c.runSkipIfRunning);
    SetTog(ID_HHK_FGONLY, c.foregroundOnly);
    UpdateEnables();
    g_loading = false;
}

// Returns an error text, empty if the values are valid.
std::wstring ControlsToConfig(hhk::Config& c) {
    c = hhk::Config{};
    c.enabled = Tog(ID_HHK_ENABLED);
    std::string key = hhk::Trim(GetText(ID_HHK_KEY));
    std::vector<WORD> vks;
    std::string bad;
    hhk::ParseKeyCombo(key.c_str(), vks, &bad);
    c.runEnabled = Tog(ID_HHK_RUN);
    if (!bad.empty()) return L"Unknown key name(s): " + Wd(bad);
    if (vks.empty() && !c.runEnabled) return L"Please enter a key, e.g. F1 or LCTRL+F2 (or start an app instead)";
    if (!key.empty() && key.back() == '+') return L"Key combination is incomplete";
    if (key.size() >= sizeof(c.key)) return L"Key text is too long";
    snprintf(c.key, sizeof(c.key), "%s", key.c_str());
    c.mode = g_mode;
    c.tapOnLower = Tog(ID_HHK_TAPLOWER);
    std::string refBtn = hhk::Trim(GetText(ID_HHK_REFBTN));
    hhk::RefTrigger trig;
    if (refBtn.size() >= sizeof(c.refButton) || !hhk::ParseRefTrigger(refBtn.c_str(), trig))
        return L"Invalid reference button: " + Wd(refBtn);
    snprintf(c.refButton, sizeof(c.refButton), "%s", refBtn.c_str());
    for (int h = 0; h < 2; ++h) {
        c.axis[h] = Sel(kAxisId[h]);
        if (!hhk::ParseFloat(GetText(kThrId[h]), c.threshold[h]))
            return std::wstring(h ? L"Right" : L"Left") + L" threshold must be a number (metres)";
    }
    if (c.axis[0] == hhk::AxisOff && c.axis[1] == hhk::AxisOff)
        return L"Both hands are off - choose up, forward or back for at least one";
    if (!hhk::ParseFloat(GetText(ID_HHK_HYST), c.hysteresis) || c.hysteresis < 0)
        return L"Hysteresis must be a number >= 0 (metres)";
    int v;
    if (!hhk::ParseInt(GetText(ID_HHK_MINABOVE), v) || v < 0) return L"Min. time above must be >= 0 ms";
    c.minAboveMs = v;
    if (!hhk::ParseInt(GetText(ID_HHK_TAPMS), v) || v < 10) return L"Tap duration must be >= 10 ms";
    c.tapMs = v;
    c.joint = Sel(ID_HHK_JOINT);
    c.releaseOnTrackingLoss = Tog(ID_HHK_RELLOSS);
    c.logHeights = Tog(ID_HHK_LOGH);
    std::string runPath = hhk::Trim(GetText(ID_HHK_RUNPATH)), runArgs = hhk::Trim(GetText(ID_HHK_RUNARGS));
    if (runPath.size() >= sizeof(c.runPath) || runArgs.size() >= sizeof(c.runArgs)) return L"App path or arguments too long";
    if (c.runEnabled) {
        if (runPath.empty()) return L"Choose the app to start (\u2026 button)";
        bool isUrl = runPath.find("://") != std::string::npos || runPath.rfind("mailto:", 0) == 0;
        bool hasFolder = runPath.find_first_of("\\/") != std::string::npos;
        if (!isUrl && hasFolder && GetFileAttributesA(runPath.c_str()) == INVALID_FILE_ATTRIBUTES)
            return L"App not found: " + Wd(runPath);
    }
    snprintf(c.runPath, sizeof(c.runPath), "%s", runPath.c_str());
    snprintf(c.runArgs, sizeof(c.runArgs), "%s", runArgs.c_str());
    c.runOn = Sel(ID_HHK_RUNON);
    c.runSkipIfRunning = Tog(ID_HHK_RUNSKIP);
    c.foregroundOnly = Tog(ID_HHK_FGONLY);
    hhk::Sanitize(c);
    return {};
}

void Publish(const hhk::Config& c) {
    if (g_shm) hhk::SeqWrite(&g_shm->configSeq, g_shm->config, c);
}

void LoadSettings() {
    bool created = hhk::EnsureIni(g_iniPath);
    hhk::Config c = hhk::LoadIni(g_iniPath);
    bool converted = hhk::IniHasOldKeys(g_iniPath);
    if (converted) hhk::SaveIni(g_iniPath, c);
    ConfigToControls(c);
    g_lastApplied = c;
    Publish(c);
    if (converted)
        Message(L"Settings converted: thresholds are now distances from a reference point - set one, then adjust "
                L"or capture the thresholds.", Msg::Busy);
    else
        Message((created ? L"Created default settings: " : L"Settings: ") + Wd(g_iniPath));
}

void CommitNow() {
    KillTimer(g_wnd, kCommitTimer);
    g_commitPending = false;
    hhk::Config c;
    std::wstring err = ControlsToConfig(c);
    if (!err.empty()) {
        Message(err + L"  (not saved)", Msg::Err);
        return;
    }
    if (memcmp(&c, &g_lastApplied, sizeof(c)) == 0) {
        if (g_msgKind == Msg::Err) Message(L"No changes.");
        return;
    }
    bool saved = hhk::SaveIni(g_iniPath, c);
    Publish(c);
    g_lastApplied = c;
    if (!saved) Message(L"Could not write the settings file - sent to the game only.", Msg::Err);
    else Message(g_connected ? L"Saved and applied in the running game" : L"Saved - applies when a game starts", Msg::Ok);
}

void ScheduleCommit(UINT ms) {
    g_commitPending = true;
    SetTimer(g_wnd, kCommitTimer, ms, nullptr);
}

// ------------------------------------------------------------------ learn / capture / countdowns

void StartLearn() {
    for (int vk = 0; vk < 256; ++vk) g_learnKeys[vk] = (GetAsyncKeyState(vk) & 0x8000) != 0;
    g_learnJoys.clear();
    for (UINT id = 0; id < 16; ++id) {
        DWORD b;
        if (hhk::JoyButtons(id, b)) g_learnJoys.push_back({id, b});
    }
    g_learnEnd = GetTickCount64() + 5000;
    SetFocus(Ctl(ID_HHK_REFBTN));  // so Space/Enter don't press a button of this window
}

bool IsModifier(int vk) {
    return (vk >= VK_SHIFT && vk <= VK_MENU) || (vk >= VK_LSHIFT && vk <= VK_RMENU) || vk == VK_LWIN || vk == VK_RWIN;
}

void FinishLearn(const std::string& text, const std::wstring& msg, Msg kind) {
    g_learnEnd = 0;
    SetTextW(ID_HHK_LEARN, L"Learn\u2026");
    if (!text.empty() || msg.find(L"removed") != std::wstring::npos) {
        SetText(ID_HHK_REFBTN, text);
        CommitNow();
    }
    Message(msg, kind);
}

void PollLearn(ULONGLONG now) {
    for (auto& [id, base] : g_learnJoys) {
        DWORD b;
        if (!hhk::JoyButtons(id, b)) continue;
        DWORD fresh = b & ~base;
        base &= b;
        for (int i = 0; i < 32; ++i)
            if (fresh & (1u << i)) {
                JOYCAPSA caps{};
                joyGetDevCapsA(id, &caps, sizeof(caps));
                std::string name = hhk::JoyButtonName(id, i);
                FinishLearn(name, L"Reference button: " + Wd(name) + (caps.szPname[0] ? L" (" + Wd(caps.szPname) + L")" : L""), Msg::Ok);
                return;
            }
    }
    for (int vk = 0x08; vk < 0xFF; ++vk) {
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        if (!down) g_learnKeys[vk] = false;
        if (!down || g_learnKeys[vk] || IsModifier(vk) || vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON ||
            vk == VK_XBUTTON1 || vk == VK_XBUTTON2)
            continue;
        if (vk == VK_ESCAPE) return FinishLearn("", L"Learning cancelled.", Msg::Info);
        if (vk == VK_BACK) return FinishLearn("", L"Reference button removed.", Msg::Ok);
        std::string combo;
        for (int m : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU})
            if (GetAsyncKeyState(m) & 0x8000) combo += hhk::KeyName((WORD)m) + "+";
        combo += hhk::KeyName((WORD)vk);
        return FinishLearn(combo, L"Reference button: " + Wd(combo), Msg::Ok);
    }
    if (now >= g_learnEnd) return FinishLearn("", L"Learning timed out - nothing pressed.", Msg::Info);
    int left = (int)((g_learnEnd - now + 999) / 1000);
    SetTextW(ID_HHK_LEARN, L"Press\u2026 " + std::to_wstring(left));
    Message(L"Press the key or joystick button for the reference point \u2026 " + std::to_wstring(left) +
                L"   (Backspace = none, Esc = cancel)", Msg::Busy);
}

void CaptureThresholds() {
    std::wstring done;
    for (int h = 0; h < 2; ++h) {
        int axis = Sel(kAxisId[h]);
        if (axis == hhk::AxisOff || !g_status.valid[h] || g_status.axis[h] != axis) continue;
        SetText(kThrId[h], Fmt("%.3f", g_status.value[h]));
        done += std::wstring(done.empty() ? L"" : L", ") + (h ? L"right " : L"left ") + Fw(L"%.3f", g_status.value[h]);
    }
    if (done.empty()) {
        Message(L"Capture failed: no active hand tracked, or no reference point set.", Msg::Err);
        return;
    }
    CommitNow();
    Message(L"Thresholds captured and applied: " + done, Msg::Ok);
}

// ------------------------------------------------------------------ tick: status + animation (30 fps)

void Tick() {
    hhk::LayerStatus s{};
    bool ok = g_shm && g_shm->magic == hhk::kMagic && hhk::SeqRead(&g_shm->statusSeq, g_shm->status, s);
    ULONGLONG now = GetTickCount64();
    bool wasConnected = g_connected;
    g_connected = ok && s.pid != 0 && s.sessionActive && now - s.heartbeatMs < 1500;
    if (ok) g_status = s;

    // countdowns
    if (g_captureEnd) {
        if (now >= g_captureEnd) {
            g_captureEnd = 0;
            SetTextW(ID_HHK_CAPTURE, L"Capture in 3 s");
            if (g_connected) CaptureThresholds();
            else Message(L"Capture failed: no game connected.", Msg::Err);
        } else {
            int left = (int)((g_captureEnd - now + 999) / 1000);
            SetTextW(ID_HHK_CAPTURE, L"Capturing\u2026 " + std::to_wstring(left));
            Message(L"Hold your hands where they should trigger \u2026 " + std::to_wstring(left), Msg::Busy);
        }
    }
    if (g_setRefEnd) {
        if (now >= g_setRefEnd) {
            g_setRefEnd = 0;
            SetTextW(ID_HHK_SETREF, L"Set in 3 s");
            if (g_connected && g_shm) {
                InterlockedIncrement(&g_shm->setRefCmd);
                Message(L"Reference point set from the current hand positions", Msg::Ok);
            } else {
                Message(L"Reference not set: no game connected.", Msg::Err);
            }
        } else {
            int left = (int)((g_setRefEnd - now + 999) / 1000);
            SetTextW(ID_HHK_SETREF, L"Setting\u2026 " + std::to_wstring(left));
            Message(L"Hold both hands in their rest position \u2026 " + std::to_wstring(left), Msg::Busy);
        }
    }
    if (g_learnEnd) PollLearn(now);
    if (!g_connected && now - g_refFileReadAt >= 1000) {
        g_refFileReadAt = now;
        g_refFromFile = hhk::LoadReference(hhk::RefPath());
    }

    // header + reference pill: repaint on change
    HeaderInfo hi = HeaderState();
    std::wstring hdr = hi.main + hi.muted;
    if (hdr != g_headerText) {
        g_headerText = hdr;
        RECT r = Px(g_header);
        InvalidateRect(g_wnd, &r, FALSE);
    }
    std::wstring ref;
    RefInfo(ref);
    if (ref != g_refText) {
        g_refText = ref;
        RECT r = Px(g_refPill);
        InvalidateRect(g_wnd, &r, FALSE);
    }

    // animation: values glide, short trail, pulse when the key fires
    for (int h = 0; h < 2; ++h) {
        bool valid = g_connected && s.valid[h];
        if (valid) {
            float target = s.value[h];
            if (!g_dispValid[h]) g_disp[h] = target;
            else g_disp[h] += (target - g_disp[h]) * 0.45f;
            g_dispValid[h] = true;
            g_hist[h].push_back({now, g_disp[h]});
        } else {
            g_dispValid[h] = false;
            g_hist[h].clear();
        }
        while (!g_hist[h].empty() && now - g_hist[h].front().first > 600) g_hist[h].pop_front();
    }
    if (g_connected) {
        if (s.pid == g_prevPid && s.keyEvents > g_prevKeyEvents) g_pulseAt = now;
        g_prevKeyEvents = s.keyEvents;
        g_prevPid = s.pid;
    }
    if (g_connected || wasConnected || (g_pulseAt && now - g_pulseAt < 600)) {
        RECT r = Px(g_liveCard);
        InvalidateRect(g_wnd, &r, FALSE);
    }
    if (g_msgKind == Msg::Ok && now - g_msgAt > 6000 && now - g_msgAt < 6100) {
        RECT r = Px(g_info);
        InvalidateRect(g_wnd, &r, FALSE);
    }
}

// ------------------------------------------------------------------ info window

HWND g_infoWnd = nullptr;
int g_infoScroll = 0;    // px
int g_infoContentH = 0;  // px, measured while painting
constexpr UINT WM_APP_INFOSCROLL = WM_APP + 1;

enum InfoType { IB_H, IB_P, IB_STEP, IB_LEG, IB_BUL, IB_PATH };
struct InfoBlock {
    InfoType type;
    std::wstring text;
    int n = 0;
};

std::vector<InfoBlock> InfoContent() {
    return {
        {IB_P, L"HandHeightKey presses a key – and optionally starts an app – when you move a hand in VR. It runs "
               L"as an OpenXR layer inside every OpenXR game, so the game needs no support for it. This app sets it up "
               L"and shows live what the layer sees."},
        {IB_H, L"How it works"},
        {IB_P, L"Your hands are measured from a reference point: their rest position, e.g. on throttle and stick. As "
               L"soon as one active hand moves beyond its threshold – up, forward or back – the key is sent. "
               L"The hand counts as lowered again once it comes back by the hysteresis, so hovering at the line "
               L"doesn't fire twice. In Tap mode the key can be sent once more on the way back; in Hold mode it stays "
               L"down as long as the hand is beyond the line."},
        {IB_H, L"Getting started"},
        {IB_STEP, L"Start your OpenXR game. The pill at the top turns green: Connected.", 1},
        {IB_STEP, L"Set the reference point: hold both hands in their rest position and press your reference button "
                  L"(assign one with Learn…) – or click Set in 3 s and get into position.", 2},
        {IB_STEP, L"Choose for each hand what triggers – up, forward or back – and how far (threshold in metres). "
                  L"Or hold your hands where they should trigger and click Capture in 3 s.", 3},
        {IB_STEP, L"Enter the key the game should receive. Every change is saved and applied immediately – no "
                  L"restart needed.", 4},
        {IB_H, L"The live view"},
        {IB_LEG, L"Threshold – beyond this line the key fires.", 0},
        {IB_LEG, L"Release line (threshold minus hysteresis) – back past it, the hand counts as lowered.", 1},
        {IB_LEG, L"The reference point (0).", 2},
        {IB_LEG, L"Your hand: blue before the threshold, red beyond it. It pulses when the key is sent.", 3},
        {IB_H, L"Good to know"},
        {IB_BUL, L"Hold the reference button for 1 second to also send the key once."},
        {IB_BUL, L"The key goes to the window that has the focus \u2013 normally the game. Turn on Only while the game "
                 L"has the focus (Behaviour) so a gesture never reaches another program, e.g. after Alt+Tab; the "
                 L"live view then counts what was held back."},
        {IB_BUL, L"Nothing triggers until a reference point is set (red pill). It is saved and stays valid until you "
                 L"set a new one."},
        {IB_BUL, L"Hover over any setting for a short explanation."},
        {IB_BUL, L"The layer's own work takes about 0.2 µs per frame – far below anything you could notice."},
        {IB_BUL, L"To start a game once without the layer, set the environment variable "
                 L"DISABLE_XR_APILAYER_NOVENDOR_HANDHEIGHTKEY=1."},
        {IB_H, L"Files"},
        {IB_P, L"Settings, reference point and log:"},
        {IB_PATH, Wd(hhk::DataDir())},
    };
}

void PaintLegend(gp::Graphics& g, int kind, float x, float cy) {
    float w = F(40);
    if (kind == 0) {
        gp::Pen p(GC(kRed), F(2.5));
        p.SetLineCap(gp::LineCapRound, gp::LineCapRound, gp::DashCapRound);
        g.DrawLine(&p, x + F(4), cy, x + w - F(4), cy);
    } else if (kind == 1 || kind == 2) {
        gp::Pen p(GC(kind == 1 ? kOrange : RGB(154, 160, 170)), kind == 1 ? F(2) : F(1.2));
        gp::REAL pat1[] = {3.5f, 2.0f}, pat2[] = {2.5f, 3.5f};
        p.SetDashPattern(kind == 1 ? pat1 : pat2, 2);
        g.DrawLine(&p, x + F(4), cy, x + w - F(4), cy);
    } else {
        Circle(g, x + F(12), cy, F(8.5), GC(RGB(255, 255, 255)));
        Circle(g, x + F(12), cy, F(6.5), GC(kBlue));
        Circle(g, x + F(29), cy, F(11), GC(kRed, 40));
        Circle(g, x + F(29), cy, F(8.5), GC(RGB(255, 255, 255)));
        Circle(g, x + F(29), cy, F(6.5), GC(kRed));
    }
}

void PaintInfoWindow(HDC target) {
    RECT cr;
    GetClientRect(g_infoWnd, &cr);
    int w = cr.right, h = cr.bottom;
    if (w <= 0 || h <= 0) return;
    const int footerH = S(64), viewH = h - footerH;
    HDC dc = CreateCompatibleDC(target);
    HBITMAP bmp = CreateCompatibleBitmap(target, w, h);
    HGDIOBJ ob = SelectObject(dc, bmp);
    int contentH = 0;
    {
        gp::Graphics g(dc);
        g.SetSmoothingMode(gp::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(gp::PixelOffsetModeHalf);
        g_g = &g;
        gp::SolidBrush white(GC(kCard));
        g.FillRectangle(&white, 0, 0, w, h);

        const int x = S(32), tw = w - S(64);
        int y = S(26) - g_infoScroll;
        auto measure = [&](const std::wstring& t, HFONT f, int width) {
            RECT r{0, 0, width, 0};
            HGDIOBJ o = SelectObject(dc, f);
            DrawTextW(dc, t.c_str(), -1, &r, DT_CALCRECT | DT_WORDBREAK | DT_NOPREFIX);
            SelectObject(dc, o);
            return (int)r.bottom;
        };
        // title
        if (g_headerIcon) {
            g.Flush(gp::FlushIntentionSync);
            DrawIconEx(dc, x, y, g_headerIcon, S(44), S(44), 0, nullptr, DI_NORMAL);
        }
        Text(dc, L"HandHeightKey", RECT{x + S(58), y, x + tw, y + S(28)}, g_fTitle, kInk, DT_LEFT | DT_SINGLELINE);
        Text(dc, L"Version " HHK_VERSION_W L"  ·  OpenXR layer + companion app", RECT{x + S(58), y + S(26), x + tw, y + S(46)},
             g_fSmall, kInk3, DT_LEFT | DT_SINGLELINE);
        y += S(64);

        for (auto& b : InfoContent()) {
            switch (b.type) {
            case IB_H: {
                y += S(10);
                int hh = measure(b.text, g_fHeading, tw);
                Text(dc, b.text, RECT{x, y, x + tw, y + hh}, g_fHeading, kInk, DT_LEFT | DT_WORDBREAK);
                y += hh + S(8);
                break;
            }
            case IB_P: {
                int hh = measure(b.text, g_fBody, tw);
                Text(dc, b.text, RECT{x, y, x + tw, y + hh}, g_fBody, kInk2, DT_LEFT | DT_WORDBREAK);
                y += hh + S(10);
                break;
            }
            case IB_STEP: {
                int indent = S(36), hh = measure(b.text, g_fBody, tw - indent);
                Circle(g, x + F(12), y + F(11), F(11.5), GC(kBlue));
                Text(dc, std::to_wstring(b.n), RECT{x, y, x + S(24), y + S(23)}, g_fBadge, RGB(255, 255, 255),
                     DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                Text(dc, b.text, RECT{x + indent, y + S(2), x + tw, y + S(2) + hh}, g_fBody, kInk, DT_LEFT | DT_WORDBREAK);
                y += std::max(hh + S(2), S(24)) + S(10);
                break;
            }
            case IB_LEG: {
                int indent = S(56), hh = measure(b.text, g_fBody, tw - indent);
                PaintLegend(g, b.n, (float)x, y + g_fontPxH / 2.0f + F(1));
                Text(dc, b.text, RECT{x + indent, y, x + tw, y + hh}, g_fBody, kInk2, DT_LEFT | DT_WORDBREAK);
                y += std::max(hh, S(20)) + S(8);
                break;
            }
            case IB_BUL: {
                int indent = S(18), hh = measure(b.text, g_fBody, tw - indent);
                Circle(g, x + F(5), y + g_fontPxH / 2.0f + F(1), F(2.6), GC(kBlue));
                Text(dc, b.text, RECT{x + indent, y, x + tw, y + hh}, g_fBody, kInk2, DT_LEFT | DT_WORDBREAK);
                y += hh + S(7);
                break;
            }
            case IB_PATH: {
                int pad = S(10), hh = measure(b.text, g_fMono, tw - 2 * pad);
                FillRound(g, gp::RectF((float)x, (float)y, (float)tw, (float)(hh + 2 * pad)), F(6), GC(kNeutralSoft));
                Text(dc, b.text, RECT{x + pad, y + pad, x + tw - pad, y + pad + hh}, g_fMono, kInk, DT_LEFT | DT_WORDBREAK);
                y += hh + 2 * pad + S(10);
                break;
            }
            }
        }
        contentH = y + g_infoScroll + S(12);

        // footer (drawn last, covers content scrolled under it)
        gp::SolidBrush fb(GC(RGB(249, 250, 251)));
        g.FillRectangle(&fb, 0, viewH, w, footerH);
        gp::Pen div(GC(kLine), std::max(1.0f, F(1)));
        g.DrawLine(&div, 0.0f, (float)viewH, (float)w, (float)viewH);
        g.Flush(gp::FlushIntentionSync);
        g_g = nullptr;
    }
    BitBlt(target, 0, 0, w, h, dc, 0, 0, SRCCOPY);
    SelectObject(dc, ob);
    DeleteObject(bmp);
    DeleteDC(dc);
    if (contentH != g_infoContentH) {
        g_infoContentH = contentH;
        PostMessageW(g_infoWnd, WM_APP_INFOSCROLL, 0, 0);
    }
}

void InfoUpdateScroll() {
    RECT cr;
    GetClientRect(g_infoWnd, &cr);
    int viewH = cr.bottom - S(64);
    int maxPos = std::max(0, g_infoContentH - viewH);
    g_infoScroll = std::clamp(g_infoScroll, 0, maxPos);
    SCROLLINFO si{sizeof(si), SIF_RANGE | SIF_PAGE | SIF_POS, 0, std::max(0, g_infoContentH - 1), (UINT)std::max(1, viewH),
                  g_infoScroll, 0};
    SetScrollInfo(g_infoWnd, SB_VERT, &si, TRUE);
}

void InfoScrollTo(int pos) {
    int old = g_infoScroll;
    g_infoScroll = pos;
    InfoUpdateScroll();
    if (g_infoScroll != old) InvalidateRect(g_infoWnd, nullptr, FALSE);
}

LRESULT CALLBACK InfoProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_infoWnd = hw;
        g_infoScroll = 0;
        g_infoContentH = 0;
        ShowWindow(MakeCtl(ID_HHK_INFO_FOLDER, Kind::Btn, L"Open settings folder", IcoFolder, 0, hw), SW_SHOWNA);
        ShowWindow(MakeCtl(ID_HHK_INFO_CLOSE, Kind::Accent, L"Close", IcoNone, 0, hw), SW_SHOWNA);
        StyleTitleBar(hw, kCard);
        return 0;
    case WM_SIZE: {
        int w = LOWORD(lp), h = HIWORD(lp);
        int by = h - S(64) + (S(64) - S(32)) / 2;
        SetWindowPos(GetDlgItem(hw, ID_HHK_INFO_CLOSE), nullptr, w - S(32) - S(100), by, S(100), S(32), SWP_NOZORDER);
        SetWindowPos(GetDlgItem(hw, ID_HHK_INFO_FOLDER), nullptr, w - S(32) - S(100) - S(10) - S(190), by, S(190), S(32), SWP_NOZORDER);
        InfoUpdateScroll();
        return 0;
    }
    case WM_APP_INFOSCROLL:
        InfoUpdateScroll();
        return 0;
    case WM_VSCROLL: {
        SCROLLINFO si{sizeof(si), SIF_ALL};
        GetScrollInfo(hw, SB_VERT, &si);
        int pos = si.nPos, line = S(40), page = (int)si.nPage - S(40);
        switch (LOWORD(wp)) {
        case SB_LINEUP: pos -= line; break;
        case SB_LINEDOWN: pos += line; break;
        case SB_PAGEUP: pos -= page; break;
        case SB_PAGEDOWN: pos += page; break;
        case SB_THUMBTRACK:
        case SB_THUMBPOSITION: pos = si.nTrackPos; break;
        case SB_TOP: pos = 0; break;
        case SB_BOTTOM: pos = si.nMax; break;
        }
        InfoScrollTo(pos);
        return 0;
    }
    case WM_MOUSEWHEEL:
        InfoScrollTo(g_infoScroll - GET_WHEEL_DELTA_WPARAM(wp) * S(60) / WHEEL_DELTA);
        return 0;
    case WM_COMMAND:
        if (LOWORD(wp) == ID_HHK_INFO_FOLDER) {
            ShellExecuteW(hw, L"open", Wd(hhk::DataDir()).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (LOWORD(wp) == ID_HHK_INFO_CLOSE || LOWORD(wp) == IDCANCEL || LOWORD(wp) == IDOK) {
            DestroyWindow(hw);
        }
        return 0;
    case WM_DRAWITEM:
        DrawItem(reinterpret_cast<DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hw, &ps);
        PaintInfoWindow(dc);
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_DPICHANGED: {
        RECT* r = reinterpret_cast<RECT*>(lp);
        SetWindowPos(hw, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_DESTROY:
        g_infoWnd = nullptr;
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

// Opens the info window (or brings it to the front), centred over the main window.
void ShowInfo() {
    if (g_infoWnd) {
        SetForegroundWindow(g_infoWnd);
        return;
    }
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VSCROLL | WS_CLIPCHILDREN;
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(g_wnd, MONITOR_DEFAULTTONEAREST), &mi);
    int workH = mi.rcWork.bottom - mi.rcWork.top;
    RECT r{0, 0, S(640), std::min(S(760), workH * 85 / 100)};
    AdjustRect(&r, style, 0);
    int ww = r.right - r.left, wh = r.bottom - r.top;
    RECT mr;
    GetWindowRect(g_wnd, &mr);
    int x = (mr.left + mr.right - ww) / 2, y = std::max<int>(mi.rcWork.top, (mr.top + mr.bottom - wh) / 2);
    CreateWindowExW(0, L"HandHeightKeyInfo", L"About HandHeightKey", style, x, y, ww, wh, g_wnd, nullptr, g_inst, nullptr);
    ShowWindow(g_infoWnd, SW_SHOW);
}

// ------------------------------------------------------------------ window procedure

LRESULT CALLBACK WndProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_wnd = hw;
        g_dpi = DpiOf(hw);
        CreateFonts();
        CreateControls();
        ApplyFonts();
        LoadSettings();
        Layout();
        FitWindow(true);
        StyleTitleBar(hw, kBg);
        SetTimer(hw, kTickTimer, 33, nullptr);
        return 0;
    case WM_TIMER:
        if (wp == kCommitTimer) CommitNow();
        else Tick();
        return 0;
    case WM_DPICHANGED: {
        g_dpi = HIWORD(wp);
        g_zoom = 1.0;
        CreateFonts();
        ApplyFonts();
        FitWindow(false, reinterpret_cast<RECT*>(lp));
        return 0;
    }
    case WM_DISPLAYCHANGE:
    case WM_SETTINGCHANGE:
        if (g_wnd) FitWindow(false);
        break;
    case WM_COMMAND: {
        int id = LOWORD(wp), code = HIWORD(wp);
        if (g_loading) return 0;
        if (id == IDOK) CommitNow();
        else if (id == ID_HHK_INFO) ShowInfo();
        else if (id == ID_HHK_BROWSE) {
            char file[MAX_PATH] = {};
            std::string cur = GetText(ID_HHK_RUNPATH);
            if (cur.find("://") == std::string::npos) snprintf(file, sizeof(file), "%s", cur.c_str());
            OPENFILENAMEA ofn{sizeof(ofn)};
            ofn.hwndOwner = g_wnd;
            ofn.lpstrFilter = "Programs and shortcuts (*.exe;*.lnk;*.bat;*.cmd)\0*.exe;*.lnk;*.bat;*.cmd\0All files (*.*)\0*.*\0";
            ofn.lpstrFile = file;
            ofn.nMaxFile = sizeof(file);
            ofn.lpstrTitle = "App to start";
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NODEREFERENCELINKS | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
            if (GetOpenFileNameA(&ofn)) SetText(ID_HHK_RUNPATH, file);
        } else if (id == ID_HHK_CAPTURE) {
            if (!g_connected) Message(L"No game connected - start your OpenXR game first.", Msg::Err);
            else if (!g_captureEnd) g_captureEnd = GetTickCount64() + 3000;
        } else if (id == ID_HHK_SETREF) {
            if (!g_connected) Message(L"No game connected - start your OpenXR game first.", Msg::Err);
            else if (!g_setRefEnd) g_setRefEnd = GetTickCount64() + 3000;
        } else if (id == ID_HHK_CLEARREF) {
            if (MessageBoxW(hw, L"Delete the saved reference point?", kTitle, MB_YESNO | MB_ICONQUESTION) == IDYES) {
                if (g_shm) InterlockedIncrement(&g_shm->clearRefCmd);
                if (!g_connected) DeleteFileA(hhk::RefPath().c_str());
                g_refFileReadAt = 0;
                Message(L"Reference point cleared", Msg::Ok);
            }
        } else if (id == ID_HHK_LEARN) {
            if (g_learnEnd) FinishLearn("", L"Learning cancelled.", Msg::Info);
            else StartLearn();
        } else if (id == ID_HHK_ADV) {
            g_advOpen = !g_advOpen;
            InvalidateRect(Ctl(ID_HHK_ADV), nullptr, FALSE);
            Relayout();
        } else if (id == ID_HHK_MODE_TAP || id == ID_HHK_MODE_HOLD) {
            g_mode = id == ID_HHK_MODE_TAP ? hhk::ModeTap : hhk::ModeHold;
            InvalidateRect(Ctl(ID_HHK_MODE_TAP), nullptr, FALSE);
            InvalidateRect(Ctl(ID_HHK_MODE_HOLD), nullptr, FALSE);
            UpdateEnables();
            CommitNow();
        } else if (code == BN_CLICKED && KindOf(id) == Kind::Toggle) {
            SetTog(id, !Tog(id));
            if (id == ID_HHK_RUN) {
                UpdateEnables();
                Relayout();
                if (Tog(ID_HHK_RUN) && hhk::Trim(GetText(ID_HHK_RUNPATH)).empty()) {
                    SetFocus(Ctl(ID_HHK_RUNPATH));
                    Message(L"Choose the app to start (\u2026 button) - it is saved once a valid app is set.", Msg::Busy);
                    return 0;
                }
            }
            CommitNow();
        } else if (code == EN_CHANGE) {
            ScheduleCommit(id == ID_HHK_KEY || id == ID_HHK_RUNPATH || id == ID_HHK_RUNARGS ? 1200 : 500);
            RECT r = Px(g_liveCard);
            InvalidateRect(hw, &r, FALSE);
        } else if (code == EN_SETFOCUS || code == EN_KILLFOCUS) {
            g_focusField = code == EN_SETFOCUS ? id : 0;
            for (auto& f : g_fields)
                if (f.id == id) {
                    RECT r = Px(f.r);
                    InflateRect(&r, 2, 2);
                    InvalidateRect(hw, &r, FALSE);
                }
            if (code == EN_KILLFOCUS && g_commitPending) CommitNow();
        } else if (code == CBN_SELCHANGE) {
            UpdateEnables();
            CommitNow();
        }
        return 0;
    }
    case WM_DRAWITEM:
        DrawItem(reinterpret_cast<DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        HWND c = (HWND)lp;
        bool enabled = IsWindowEnabled(c);
        SetBkColor(dc, enabled ? kField : kFieldDis);
        SetTextColor(dc, enabled ? kInk : kInk3);
        return (LRESULT)(enabled ? g_brField : g_brFieldDis);
    }
    case WM_CTLCOLORBTN:
        return (LRESULT)g_brCard;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hw, &ps);
        PaintAll(dc, ps.rcPaint);
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_PRINTCLIENT: {  // themed combo boxes ask for the background behind their corners
        RECT cr;
        GetClientRect(hw, &cr);
        PaintAll((HDC)wp, cr);
        return 0;
    }
    case WM_CLOSE:
        if (g_commitPending) CommitNow();
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, kTickTimer);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

}  // namespace

int WINAPI WinMain(HINSTANCE inst, HINSTANCE, LPSTR, int show) {
    g_inst = inst;
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);

    HANDLE single = CreateMutexW(nullptr, TRUE, L"Local\\HandHeightKey_Companion");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND other = FindWindowA("HandHeightKeyCompanion", nullptr);
        if (other) {
            ShowWindow(other, SW_RESTORE);
            SetForegroundWindow(other);
        }
        return 0;
    }

    gp::GdiplusStartupInput gsi;
    ULONG_PTR gpToken = 0;
    gp::GdiplusStartup(&gpToken, &gsi, nullptr);

    if (FontExists(L"Segoe UI Variable Text")) {
        g_face = L"Segoe UI Variable Text";
        g_faceDisplay = FontExists(L"Segoe UI Variable Display") ? L"Segoe UI Variable Display" : g_face;
    }
    g_brField = CreateSolidBrush(kField);
    g_brFieldDis = CreateSolidBrush(kFieldDis);
    g_brCard = CreateSolidBrush(kCard);

    g_iniPath = hhk::IniPath();
    g_shm = hhk::OpenShared(g_map);

    HICON iconBig = nullptr, iconSmall = nullptr;
    using LoadIconScaleFn = HRESULT(WINAPI*)(HINSTANCE, PCWSTR, int, int, HICON*);
    auto loadIconScale = reinterpret_cast<LoadIconScaleFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleA("comctl32.dll"), "LoadIconWithScaleDown")));
    auto loadIcon = [&](int w, int h, HICON& out) {
        if (!loadIconScale || FAILED(loadIconScale(inst, MAKEINTRESOURCEW(1), w, h, &out)))
            out = (HICON)LoadImageA(inst, MAKEINTRESOURCEA(1), IMAGE_ICON, w, h, LR_DEFAULTCOLOR);
    };
    loadIcon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), iconBig);
    loadIcon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), iconSmall);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = iconBig ? iconBig : LoadIcon(nullptr, IDI_APPLICATION);
    wc.hIconSm = iconSmall ? iconSmall : wc.hIcon;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"HandHeightKeyCompanion";
    RegisterClassExW(&wc);
    WNDCLASSEXW ic = wc;
    ic.lpfnWndProc = InfoProc;
    ic.lpszClassName = L"HandHeightKeyInfo";
    RegisterClassExW(&ic);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    HWND hw = CreateWindowExW(0, wc.lpszClassName, kTitle, style, CW_USEDEFAULT, CW_USEDEFAULT, 900, 700, nullptr, nullptr,
                              inst, nullptr);
    ShowWindow(hw, show);

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0)) {
        if (g_infoWnd && IsDialogMessageW(g_infoWnd, &m)) continue;  // Esc / Enter close it
        if (IsDialogMessageW(hw, &m)) continue;                       // Tab navigation, Enter = commit
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    if (g_shm) UnmapViewOfFile(g_shm);
    if (g_map) CloseHandle(g_map);
    for (HFONT f : {g_fBody, g_fBodyMed, g_fSmall, g_fSection, g_fTitle, g_fValue, g_fBadge, g_fHeading, g_fMono})
        if (f) DeleteObject(f);
    DeleteObject(g_brField);
    DeleteObject(g_brFieldDis);
    DeleteObject(g_brCard);
    if (g_headerIcon) DestroyIcon(g_headerIcon);
    if (iconBig) DestroyIcon(iconBig);
    if (iconSmall) DestroyIcon(iconSmall);
    gp::GdiplusShutdown(gpToken);
    if (single) CloseHandle(single);
    return 0;
}
