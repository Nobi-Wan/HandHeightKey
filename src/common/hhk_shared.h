// Shared between the OpenXR layer and the companion GUI.
// - Shared memory layout (named file mapping "Local\HandHeightKey_Shared_v1")
// - Seqlock helpers for tear-free reads/writes across processes
// - Config struct + .ini load/save + key-combo parsing
#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <sddl.h>
#include <mmsystem.h>

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace hhk {

constexpr wchar_t kShmName[] = L"Local\\HandHeightKey_Shared_v5";
constexpr uint32_t kMagic = 0x314B4848;  // "HHK1"
constexpr uint32_t kVersion = 5;
constexpr char kIniFile[] = "HandHeightKey.ini";
constexpr char kRefFile[] = "reference.ini";  // written by the layer only

enum : int32_t { HandLeft = 0, HandRight = 1, HandAny = 2 };  // only for reading old ini files
enum : int32_t { ModeTap = 0, ModeHold = 1 };
enum : int32_t { SpaceStage = 0, SpaceLocal = 1 };
enum : int32_t { JointPalm = 0, JointWrist = 1, JointIndexTip = 2, JointMiddleTip = 3 };

inline const char* const kHandNames[] = {"left", "right", "any"};
inline const char* const kModeNames[] = {"tap", "hold"};
inline const char* const kSpaceNames[] = {"stage", "local"};
inline const char* const kJointNames[] = {"palm", "wrist", "index_tip", "middle_tip"};
enum : int32_t { RunOnRaise = 0, RunOnLower = 1, RunOnBoth = 2 };
inline const char* const kRunOnNames[] = {"raise", "lower", "both"};
constexpr size_t kRunTextLen = 260;

// What a hand is measured on, always relative to the reference point: "up" = height,
// "forward"/"back" = horizontal distance along the headset's facing when the point was set.
enum : int32_t { AxisOff = 0, AxisUp = 1, AxisForward = 2, AxisBack = 3 };
inline const char* const kAxisNames[] = {"off", "up", "forward", "back"};
// GUI -> layer
struct Config {
    int32_t enabled = 1;
    char key[64] = "F1";
    int32_t mode = ModeTap;
    float hysteresis = 0.10f;
    int32_t minAboveMs = 150;
    int32_t tapMs = 80;
    int32_t joint = JointPalm;
    int32_t releaseOnTrackingLoss = 0;
    int32_t tapOnLower = 1;
    int32_t logHeights = 0;
    // optional app start, in addition to (or instead of) the key
    int32_t runEnabled = 0;
    int32_t runOn = RunOnRaise;
    int32_t runSkipIfRunning = 1;  // don't start a second instance of an .exe that is already running
    char runPath[kRunTextLen] = "";  // exe, .lnk, .bat, document or URL
    char runArgs[kRunTextLen] = "";
    // per hand: 0 = left, 1 = right
    int32_t axis[2] = {AxisOff, AxisUp};
    float threshold[2] = {0.20f, 0.20f};
    char refButton[64] = "";  // key/combo ("F9", "LCTRL+F9") or joystick button ("JOY1 BUTTON5")
    int32_t foregroundOnly = 0;  // send keys / start apps only while the game window has the focus
};

// layer -> GUI
struct LayerStatus {
    uint32_t pid;
    uint32_t reserved;
    uint64_t heartbeatMs;   // GetTickCount64() of the last update (system-wide clock)
    char appName[128];
    int32_t sessionActive;
    int32_t handTracking;   // hand trackers + reference space are working
    int32_t space;          // space actually in use: SpaceStage, or SpaceLocal if the runtime has no stage
    int32_t enabled;
    int32_t valid[2];       // value available (hand tracked and reference point set)
    float value[2];         // metres along the hand's axis, same meaning as its threshold
    int32_t axis[2];        // axis the layer currently uses per hand
    int32_t triggered;      // counted as "up"
    uint32_t keyEvents;     // number of key taps/presses sent this session
    uint32_t appStarts;     // number of app starts triggered this session
    int32_t refSet[2];      // reference point present per hand
    int32_t refOtherSpace;  // a reference exists but was set in the other space (stage/local)
    uint32_t refCaptures;   // reference captures this session
    uint64_t refTime;       // FILETIME (UTC) of the last capture, 0 = none
    int32_t foreground;     // the game's window has the focus
    uint32_t suppressed;    // keys / app starts held back because the game wasn't in the foreground
};

struct Shared {
    uint32_t magic;
    uint32_t version;
    volatile LONG statusSeq;
    uint32_t pad0;
    LayerStatus status;
    volatile LONG configSeq;  // bumped by the GUI each time it publishes a new config
    uint32_t pad1;
    Config config;
    // GUI -> layer commands: the GUI increments a counter, the layer acts on every change
    volatile LONG setRefCmd;
    volatile LONG clearRefCmd;
};

// Creates or opens the mapping. The security descriptor lets a non-elevated GUI
// talk to an elevated game (and vice versa).
inline Shared* OpenShared(HANDLE& hMap) {
    hMap = nullptr;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, FALSE};
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:(A;;GA;;;WD)S:(ML;;NW;;;LW)", SDDL_REVISION_1,
                                                             &sd, nullptr))
        sa.lpSecurityDescriptor = sd;
    hMap = CreateFileMappingW(INVALID_HANDLE_VALUE, sd ? &sa : nullptr, PAGE_READWRITE, 0, sizeof(Shared), kShmName);
    if (sd) LocalFree(sd);
    if (!hMap) return nullptr;
    auto* p = static_cast<Shared*>(MapViewOfFile(hMap, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(Shared)));
    if (!p) {
        CloseHandle(hMap);
        hMap = nullptr;
        return nullptr;
    }
    if (p->magic != kMagic) {  // fresh mapping (zero-filled)
        p->version = kVersion;
        MemoryBarrier();
        p->magic = kMagic;
    }
    return p;
}

inline LONG SeqLoad(volatile LONG* seq) { return InterlockedCompareExchange(seq, 0, 0); }

template <typename T>
void SeqWrite(volatile LONG* seq, T& dst, const T& src) {
    InterlockedIncrement(seq);  // odd: write in progress
    memcpy(static_cast<void*>(&dst), &src, sizeof(T));
    InterlockedIncrement(seq);  // even: consistent
}

template <typename T>
bool SeqRead(volatile LONG* seq, const T& src, T& out, LONG* outSeq = nullptr) {
    for (int i = 0; i < 100; ++i) {
        LONG s1 = SeqLoad(seq);
        if (s1 & 1) {
            YieldProcessor();
            continue;
        }
        memcpy(static_cast<void*>(&out), &src, sizeof(T));
        MemoryBarrier();
        if (SeqLoad(seq) == s1) {
            if (outSeq) *outSeq = s1;
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- strings / keys

inline std::string Trim(std::string s) {
    auto ns = [](unsigned char c) { return !std::isspace(c); };
    s.erase(s.begin(), std::find_if(s.begin(), s.end(), ns));
    s.erase(std::find_if(s.rbegin(), s.rend(), ns).base(), s.end());
    return s;
}

inline std::string Lower(std::string s) {
    for (auto& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

inline bool ParseFloat(const std::string& s, float& out) {
    std::string t = Trim(s);
    std::replace(t.begin(), t.end(), ',', '.');  // accept German decimal comma
    if (t.empty()) return false;
    auto res = std::from_chars(t.data(), t.data() + t.size(), out);
    return res.ec == std::errc() && res.ptr == t.data() + t.size();
}

inline bool ParseInt(const std::string& s, int& out) {
    std::string t = Trim(s);
    if (t.empty()) return false;
    auto res = std::from_chars(t.data(), t.data() + t.size(), out);
    return res.ec == std::errc() && res.ptr == t.data() + t.size();
}

inline WORD ParseKeyToken(const std::string& raw) {
    std::string t = Trim(raw);
    for (auto& c : t) c = (char)std::toupper((unsigned char)c);
    if (t.empty()) return 0;
    if (t.size() == 1 && std::isalnum((unsigned char)t[0])) return (WORD)t[0];
    if (t.rfind("0X", 0) == 0 && t.size() > 2) return (WORD)strtoul(t.c_str(), nullptr, 16);
    if (t[0] == 'F' && t.size() >= 2 && t.size() <= 3 &&
        std::all_of(t.begin() + 1, t.end(), [](char c) { return std::isdigit((unsigned char)c); })) {
        int n = atoi(t.c_str() + 1);
        if (n >= 1 && n <= 24) return (WORD)(VK_F1 + n - 1);
    }
    if (t.rfind("NUMPAD", 0) == 0 && t.size() == 7 && std::isdigit((unsigned char)t[6]))
        return (WORD)(VK_NUMPAD0 + (t[6] - '0'));
    static const struct { const char* name; WORD vk; } table[] = {
        {"SPACE", VK_SPACE},      {"ENTER", VK_RETURN},       {"RETURN", VK_RETURN},
        {"ESC", VK_ESCAPE},       {"ESCAPE", VK_ESCAPE},      {"TAB", VK_TAB},
        {"BACKSPACE", VK_BACK},   {"SHIFT", VK_LSHIFT},       {"LSHIFT", VK_LSHIFT},
        {"RSHIFT", VK_RSHIFT},    {"CTRL", VK_LCONTROL},      {"LCTRL", VK_LCONTROL},
        {"RCTRL", VK_RCONTROL},   {"ALT", VK_LMENU},          {"LALT", VK_LMENU},
        {"RALT", VK_RMENU},       {"UP", VK_UP},              {"DOWN", VK_DOWN},
        {"LEFT", VK_LEFT},        {"RIGHT", VK_RIGHT},        {"INSERT", VK_INSERT},
        {"DELETE", VK_DELETE},    {"HOME", VK_HOME},          {"END", VK_END},
        {"PAGEUP", VK_PRIOR},     {"PAGEDOWN", VK_NEXT},      {"PAUSE", VK_PAUSE},
        {"SCROLLLOCK", VK_SCROLL}, {"MINUS", VK_OEM_MINUS},   {"EQUALS", VK_OEM_PLUS},
        {"COMMA", VK_OEM_COMMA},  {"PERIOD", VK_OEM_PERIOD},  {"MULTIPLY", VK_MULTIPLY},
        {"ADD", VK_ADD},          {"SUBTRACT", VK_SUBTRACT},  {"DIVIDE", VK_DIVIDE},
        {"DECIMAL", VK_DECIMAL},
    };
    for (auto& e : table)
        if (t == e.name) return e.vk;
    return 0;
}

// "LCTRL+F2" -> {VK_LCONTROL, VK_F2}. Unknown tokens are collected in *bad.
inline void ParseKeyCombo(const char* combo, std::vector<WORD>& out, std::string* bad = nullptr) {
    out.clear();
    std::string s(combo ? combo : "");
    size_t start = 0;
    while (true) {
        size_t end = s.find('+', start);
        std::string tok = Trim(s.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (!tok.empty()) {
            WORD vk = ParseKeyToken(tok);
            if (vk) out.push_back(vk);
            else if (bad) *bad += (bad->empty() ? "" : ", ") + tok;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
}

// Inverse of ParseKeyToken, for showing a learned key.
inline std::string KeyName(WORD vk) {
    if ((vk >= '0' && vk <= '9') || (vk >= 'A' && vk <= 'Z')) return std::string(1, (char)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return "F" + std::to_string(vk - VK_F1 + 1);
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return "NUMPAD" + std::to_string(vk - VK_NUMPAD0);
    static const struct { WORD vk; const char* name; } table[] = {
        {VK_SPACE, "SPACE"}, {VK_RETURN, "ENTER"}, {VK_TAB, "TAB"}, {VK_BACK, "BACKSPACE"},
        {VK_LSHIFT, "LSHIFT"}, {VK_RSHIFT, "RSHIFT"}, {VK_LCONTROL, "LCTRL"}, {VK_RCONTROL, "RCTRL"},
        {VK_LMENU, "LALT"}, {VK_RMENU, "RALT"}, {VK_UP, "UP"}, {VK_DOWN, "DOWN"}, {VK_LEFT, "LEFT"},
        {VK_RIGHT, "RIGHT"}, {VK_INSERT, "INSERT"}, {VK_DELETE, "DELETE"}, {VK_HOME, "HOME"},
        {VK_END, "END"}, {VK_PRIOR, "PAGEUP"}, {VK_NEXT, "PAGEDOWN"}, {VK_PAUSE, "PAUSE"},
        {VK_SCROLL, "SCROLLLOCK"}, {VK_OEM_MINUS, "MINUS"}, {VK_OEM_PLUS, "EQUALS"},
        {VK_OEM_COMMA, "COMMA"}, {VK_OEM_PERIOD, "PERIOD"}, {VK_MULTIPLY, "MULTIPLY"}, {VK_ADD, "ADD"},
        {VK_SUBTRACT, "SUBTRACT"}, {VK_DIVIDE, "DIVIDE"}, {VK_DECIMAL, "DECIMAL"},
    };
    for (auto& e : table)
        if (e.vk == vk) return e.name;
    char b[8];
    snprintf(b, sizeof(b), "0x%02X", vk);
    return b;
}

// The button that sets the reference point: a key / key combo, or a joystick button.
struct RefTrigger {
    bool none = true;
    bool joystick = false;
    std::vector<WORD> keys;  // keyboard: all must be held
    UINT joyId = 0;          // joystick: winmm id 0..15 (shown as JOY1..JOY16)
    int button = 0;          // 0..31 (shown as BUTTON1..BUTTON32)
};

// "" -> none, "F9" / "LCTRL+F9" -> keyboard, "JOY2 BUTTON5" -> joystick. Returns false if invalid.
inline bool ParseRefTrigger(const char* text, RefTrigger& t) {
    t = RefTrigger{};
    std::string s = Trim(text ? text : "");
    if (s.empty()) return true;
    std::string u = s;
    for (auto& c : u) c = (char)std::toupper((unsigned char)c);
    int joy = 0, btn = 0;
    char tail = 0;
    if (u.rfind("JOY", 0) == 0) {
        if (sscanf(u.c_str(), "JOY%d BUTTON%d%c", &joy, &btn, &tail) != 2 || joy < 1 || joy > 16 || btn < 1 ||
            btn > 32)
            return false;
        t.none = false;
        t.joystick = true;
        t.joyId = (UINT)(joy - 1);
        t.button = btn - 1;
        return true;
    }
    std::string bad;
    ParseKeyCombo(s.c_str(), t.keys, &bad);
    if (!bad.empty() || t.keys.empty() || s.back() == '+') return false;
    t.none = false;
    return true;
}

inline std::string JoyButtonName(UINT joyId, int button) {
    return "JOY" + std::to_string(joyId + 1) + " BUTTON" + std::to_string(button + 1);
}

// Buttons of a joystick (bit n = button n+1), or false if it isn't connected.
inline bool JoyButtons(UINT joyId, DWORD& buttons) {
    JOYINFOEX ji{sizeof(ji)};
    ji.dwFlags = JOY_RETURNBUTTONS;
    if (joyGetPosEx(joyId, &ji) != JOYERR_NOERROR) return false;
    buttons = ji.dwButtons;
    return true;
}

// Polls a trigger. Works no matter which window has the focus. A joystick that isn't connected
// is only re-checked every 2 s (querying a missing joystick is slow).
constexpr ULONGLONG kLongPressMs = 1000;  // holding the reference button this long also sends the key

struct RefTriggerEvents {
    bool pressed = false;    // rising edge
    bool longPress = false;  // held for kLongPressMs - reported once per press
};

struct RefTriggerPoller {
    bool wasDown = false;
    bool longFired = false;
    ULONGLONG downSince = 0;
    ULONGLONG joyRetryAt = 0;

    static bool IsDown(const RefTrigger& t, ULONGLONG now, ULONGLONG& joyRetryAt) {
        if (t.none) return false;
        if (t.joystick) {
            DWORD b = 0;
            if (now < joyRetryAt) return false;
            if (JoyButtons(t.joyId, b)) return (b >> t.button) & 1;
            joyRetryAt = now + 2000;
            return false;
        }
        return std::all_of(t.keys.begin(), t.keys.end(),
                           [](WORD vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; });
    }

    // The edge logic on its own (also used by the self-test with a simulated button).
    RefTriggerEvents Step(bool down, ULONGLONG now) {
        RefTriggerEvents e;
        if (down && !wasDown) {
            e.pressed = true;
            downSince = now;
            longFired = false;
        }
        if (down && !longFired && now - downSince >= kLongPressMs) {
            e.longPress = true;
            longFired = true;
        }
        wasDown = down;
        return e;
    }

    RefTriggerEvents Poll(const RefTrigger& t) {
        ULONGLONG now = GetTickCount64();
        return Step(IsDown(t, now, joyRetryAt), now);
    }
};

// ---------------------------------------------------------------- reference point

// Saved by the layer in %LOCALAPPDATA%\HandHeightKey\reference.ini (a separate file, so the
// layer and the companion app never write the same file).
struct ReferencePoint {
    int32_t space = -1;              // SpaceStage / SpaceLocal it was taken in, -1 = none
    bool set[2] = {false, false};    // per hand
    float pos[2][3] = {};            // joint position per hand
    float fwd[2] = {0.0f, -1.0f};    // horizontal forward direction (x, z), unit length
    uint64_t time = 0;               // FILETIME (UTC)
};

// ---------------------------------------------------------------- ini

inline std::string IniGet(const std::string& path, const char* key, const char* def) {
    char buf[1024] = {};
    GetPrivateProfileStringA("Settings", key, def, buf, sizeof(buf), path.c_str());
    return Trim(buf);
}

template <size_t N>
int32_t IndexOf(const char* const (&names)[N], const std::string& v, int32_t def) {
    std::string l = Lower(v);
    for (size_t i = 0; i < N; ++i)
        if (l == names[i]) return (int32_t)i;
    return def;
}

inline void Sanitize(Config& c) {
    c.key[sizeof(c.key) - 1] = 0;
    c.refButton[sizeof(c.refButton) - 1] = 0;
    for (int h = 0; h < 2; ++h) {
        c.axis[h] = std::clamp(c.axis[h], 0, 3);
        c.threshold[h] = std::clamp(c.threshold[h], -5.0f, 5.0f);
    }
    c.mode = std::clamp(c.mode, 0, 1);
    c.joint = std::clamp(c.joint, 0, 3);
    c.hysteresis = std::clamp(c.hysteresis, 0.0f, 2.0f);
    c.minAboveMs = std::clamp(c.minAboveMs, 0, 10000);
    c.tapMs = std::clamp(c.tapMs, 10, 2000);
    c.runOn = std::clamp(c.runOn, 0, 2);
    c.runPath[sizeof(c.runPath) - 1] = 0;
    c.runArgs[sizeof(c.runArgs) - 1] = 0;
}

inline Config LoadIni(const std::string& path) {
    Config c;
    int i;
    float f;
    auto getInt = [&](const char* k, int32_t& dst) { if (ParseInt(IniGet(path, k, ""), i)) dst = i; };
    auto getFlt = [&](const char* k, float& dst) { if (ParseFloat(IniGet(path, k, ""), f)) dst = f; };

    getInt("Enabled", c.enabled);
    std::string key = IniGet(path, "Key", "F1");
    snprintf(c.key, sizeof(c.key), "%s", key.c_str());
    c.mode = IndexOf(kModeNames, IniGet(path, "Mode", "tap"), ModeTap);
    c.joint = IndexOf(kJointNames, IniGet(path, "Joint", "palm"), JointPalm);
    getFlt("Hysteresis", c.hysteresis);
    getInt("MinAboveMs", c.minAboveMs);
    getInt("TapMs", c.tapMs);
    getInt("ReleaseOnTrackingLoss", c.releaseOnTrackingLoss);
    getInt("TapOnLower", c.tapOnLower);
    getInt("LogHeights", c.logHeights);
    getInt("RunApp", c.runEnabled);
    snprintf(c.runPath, sizeof(c.runPath), "%s", IniGet(path, "RunPath", "").c_str());
    snprintf(c.runArgs, sizeof(c.runArgs), "%s", IniGet(path, "RunArgs", "").c_str());
    c.runOn = IndexOf(kRunOnNames, IniGet(path, "RunOn", "raise"), RunOnRaise);
    getInt("RunSkipIfRunning", c.runSkipIfRunning);
    getInt("OnlyWhenForeground", c.foregroundOnly);

    snprintf(c.refButton, sizeof(c.refButton), "%s", IniGet(path, "RefButton", "").c_str());
    if (IniGet(path, "LeftAxis", "").empty() && IniGet(path, "RightAxis", "").empty()) {
        // ini of version 1.3 or older: Hand=left|right|any (Height is absolute -> starting value below)
        int32_t hand = IndexOf(kHandNames, IniGet(path, "Hand", "right"), HandRight);
        c.axis[0] = hand == HandRight ? AxisOff : AxisUp;
        c.axis[1] = hand == HandLeft ? AxisOff : AxisUp;
    } else {
        c.axis[0] = IndexOf(kAxisNames, IniGet(path, "LeftAxis", "off"), AxisOff);
        c.axis[1] = IndexOf(kAxisNames, IniGet(path, "RightAxis", "up"), AxisUp);
        getFlt("LeftThreshold", c.threshold[0]);
        getFlt("RightThreshold", c.threshold[1]);
    }
    // Up to version 1.5 there was also a floor mode with absolute thresholds (e.g. 1.60 m above the
    // floor). Those can't be turned into distances from a reference point, so they get a starting
    // value. Settings that were already in reference point mode are kept.
    if (Lower(IniGet(path, "ReferenceMode", "point")) != "point" || !IniGet(path, "Height", "").empty())
        for (int h = 0; h < 2; ++h) c.threshold[h] = c.axis[h] == AxisUp ? 0.20f : 0.30f;
    Sanitize(c);
    return c;
}

// Keys of versions up to 1.5 (floor mode, reference space, single hand/height).
inline bool IniHasOldKeys(const std::string& path) {
    for (const char* k : {"Hand", "Height", "ReferenceMode", "ReferenceSpace"})
        if (!IniGet(path, k, "").empty()) return true;
    return false;
}

inline bool SaveIni(const std::string& path, const Config& c) {
    char buf[64];
    bool ok = true;
    auto put = [&](const char* k, const char* v) {
        ok &= WritePrivateProfileStringA("Settings", k, v, path.c_str()) != 0;
    };
    auto putInt = [&](const char* k, int v) { snprintf(buf, sizeof(buf), "%d", v); put(k, buf); };
    auto putFlt = [&](const char* k, float v) { snprintf(buf, sizeof(buf), "%.3f", v); put(k, buf); };
    putInt("Enabled", c.enabled ? 1 : 0);
    put("Key", c.key);
    put("Mode", kModeNames[c.mode]);
    putInt("TapOnLower", c.tapOnLower ? 1 : 0);
    putFlt("Hysteresis", c.hysteresis);
    putInt("MinAboveMs", c.minAboveMs);
    putInt("TapMs", c.tapMs);
    put("Joint", kJointNames[c.joint]);
    putInt("ReleaseOnTrackingLoss", c.releaseOnTrackingLoss ? 1 : 0);
    putInt("LogHeights", c.logHeights ? 1 : 0);
    // GetPrivateProfileString strips ONE pair of enclosing quotes - so always add a pair; quotes
    // inside the value (e.g. a quoted file name in the arguments) survive the round trip.
    auto putQuoted = [&](const char* k, const char* v) { put(k, ("\"" + std::string(v) + "\"").c_str()); };
    putInt("RunApp", c.runEnabled ? 1 : 0);
    putQuoted("RunPath", c.runPath);
    putQuoted("RunArgs", c.runArgs);
    put("RunOn", kRunOnNames[c.runOn]);
    putInt("RunSkipIfRunning", c.runSkipIfRunning ? 1 : 0);
    putInt("OnlyWhenForeground", c.foregroundOnly ? 1 : 0);
    put("RefButton", c.refButton);
    put("LeftAxis", kAxisNames[c.axis[0]]);
    put("RightAxis", kAxisNames[c.axis[1]]);
    putFlt("LeftThreshold", c.threshold[0]);
    putFlt("RightThreshold", c.threshold[1]);
    // keys of older versions, no longer used
    for (const char* old : {"Hand", "Height", "ReferenceMode", "ReferenceSpace"})
        WritePrivateProfileStringA("Settings", old, nullptr, path.c_str());
    WritePrivateProfileStringA(nullptr, nullptr, nullptr, path.c_str());  // flush
    return ok;
}


// ---------------------------------------------------------------- file locations

// %LOCALAPPDATA%\HandHeightKey (created if missing) - holds the ini and the log.
// The environment variable HANDHEIGHTKEY_DATA_DIR overrides it (used by the self-test, so a test
// run never touches your real settings).
inline std::string DataDir() {
    char buf[MAX_PATH] = {};
    if (GetEnvironmentVariableA("HANDHEIGHTKEY_DATA_DIR", buf, MAX_PATH)) {
        CreateDirectoryA(buf, nullptr);
        return buf;
    }
    std::string dir = GetEnvironmentVariableA("LOCALAPPDATA", buf, MAX_PATH) ? std::string(buf) : std::string(".");
    dir += "\\HandHeightKey";
    CreateDirectoryA(dir.c_str(), nullptr);
    return dir;
}
inline std::string IniPath() { return DataDir() + "\\" + kIniFile; }
inline std::string LogPath() { return DataDir() + "\\log.txt"; }
inline std::string RefPath() { return DataDir() + "\\" + kRefFile; }

inline ReferencePoint LoadReference(const std::string& path) {
    ReferencePoint r;
    auto get = [&](const char* k) {
        char b[64] = {};
        GetPrivateProfileStringA("Reference", k, "", b, sizeof(b), path.c_str());
        return std::string(b);
    };
    std::string space = get("Space");
    if (space.empty()) return r;
    r.space = IndexOf(kSpaceNames, space, -1);
    const char* hand[2] = {"Left", "Right"};
    for (int h = 0; h < 2; ++h) {
        float v[3];
        bool ok = true;
        for (int a = 0; a < 3; ++a) ok &= ParseFloat(get((std::string(hand[h]) + "XYZ"[a]).c_str()), v[a]);
        if (ok) {
            r.set[h] = true;
            memcpy(r.pos[h], v, sizeof(v));
        }
    }
    float fx, fz;
    if (ParseFloat(get("ForwardX"), fx) && ParseFloat(get("ForwardZ"), fz) && fx * fx + fz * fz > 0.5f) {
        r.fwd[0] = fx;
        r.fwd[1] = fz;
    }
    r.time = strtoull(get("Time").c_str(), nullptr, 10);
    if (r.space < 0) r = ReferencePoint{};
    return r;
}

// Writes the whole file at once (atomic replace), so a reader never sees half of it.
inline bool SaveReference(const std::string& path, const ReferencePoint& r) {
    if (r.space < 0) return DeleteFileA(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND;
    std::string t = "; Reference point for HandHeightKey - written by the layer, set it with the reference button\r\n"
                    "[Reference]\r\nSpace=" + std::string(kSpaceNames[r.space]) + "\r\n";
    char b[96];
    const char* hand[2] = {"Left", "Right"};
    for (int h = 0; h < 2; ++h)
        if (r.set[h])
            for (int a = 0; a < 3; ++a) {
                snprintf(b, sizeof(b), "%s%c=%.4f\r\n", hand[h], "XYZ"[a], r.pos[h][a]);
                t += b;
            }
    snprintf(b, sizeof(b), "ForwardX=%.5f\r\nForwardZ=%.5f\r\nTime=%llu\r\n", r.fwd[0], r.fwd[1],
             (unsigned long long)r.time);
    t += b;
    std::string tmp = path + ".tmp";
    HANDLE f = CreateFileA(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    bool ok = WriteFile(f, t.data(), (DWORD)t.size(), &w, nullptr) && w == t.size();
    CloseHandle(f);
    return ok && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

inline const char kDefaultIni[] = R"HHKINI(; HandHeightKey configuration
; Location: %LOCALAPPDATA%\HandHeightKey\HandHeightKey.ini (created with defaults if missing)
; Edit with HandHeightKeyCompanion.exe: every change there is written to this file AND applied
; to a running game immediately. Hand edits take effect at the next game start.
; Comments must be on their own line.

[Settings]
; 1 = active, 0 = layer loads but does nothing
Enabled=1

; Key or combo, joined with "+". Examples: F1   SPACE   LCTRL+F2   LSHIFT+LALT+K   NUMPAD5   0x4B
; May be empty if RunApp=1 (then the gesture only starts the app).
Key=F1

; 1 = also start an app / open a file or URL (after the key is sent)
RunApp=0
; Program, shortcut (.lnk), batch file, document or URL. Keep the quotes.
RunPath=""
; Command-line arguments for the program. Keep the outer quotes.
RunArgs=""
; When to start it: raise | lower | both
RunOn=raise
; 1 = don't start an .exe again if it is already running
RunSkipIfRunning=1

; All thresholds are distances from a REFERENCE POINT: hold both hands in their rest position
; (e.g. on throttle and stick) and press RefButton - or use "Set in 3 s" in the companion app.
; The point (and your viewing direction at that moment, which defines "forward") is saved in
; reference.ini and stays valid until you set a new one. Nothing triggers until it is set.

; Button that sets the reference point. Holding it for more than 1 second also sends the Key once.
; Key or combo like F9 or LCTRL+F9, or a joystick button like JOY1 BUTTON5.
; Easiest to assign with "Learn..." in the companion app. Empty = only via the app.
RefButton=

; Per hand: what is measured - off | up | forward | back
;   up      = height above the reference point
;   forward = horizontal distance forward, in the direction you were looking when the
;             reference point was set
;   back    = the same, backwards
LeftAxis=off
RightAxis=up

; Per hand: threshold in metres along that hand's axis. The key fires as soon as ONE active hand
; goes beyond its threshold. Examples: up 0.20 = 20 cm above the reference; forward 0.30 = 30 cm
; forward of it.
LeftThreshold=0.20
RightThreshold=0.20

; Which hand joint is measured: palm | wrist | index_tip | middle_tip
Joint=palm

; 1 = only send the key / start the app while the game window has the focus
;     (held back while you are e.g. in another window after Alt+Tab)
OnlyWhenForeground=0

; tap  = short key press when the hand goes up (and when it comes down, see TapOnLower)
; hold = key held down as long as the hand stays up
Mode=tap

; Tap mode only: 1 = also tap the key when the hand is lowered again, 0 = only on raise
TapOnLower=1

; A hand counts as lowered again below its threshold minus this (metres).
; 0.10 = the hand has to come down 10 cm below the threshold
Hysteresis=0.10

; Hand must stay beyond its threshold this long before triggering (filters accidental swipes)
MinAboveMs=150

; Key press duration in tap mode
TapMs=80

; 0 = keep the current state when tracking is lost (hands often leave the cameras' view above your head)
; 1 = treat lost tracking as "hand lowered"
ReleaseOnTrackingLoss=0

; 1 = write hand heights once per second to %LOCALAPPDATA%\HandHeightKey\log.txt (use this to calibrate)
LogHeights=0
)HHKINI";

// Writes the commented default ini if none exists. Returns true if a new file was created.
inline bool EnsureIni(const std::string& path) {
    if (GetFileAttributesA(path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
    HANDLE f = CreateFileA(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;  // created concurrently by the other side, or no access
    std::string text = kDefaultIni;
    std::string crlf;
    for (char ch : text) {
        if (ch == '\n') crlf += '\r';
        crlf += ch;
    }
    DWORD written = 0;
    WriteFile(f, crlf.data(), (DWORD)crlf.size(), &written, nullptr);
    CloseHandle(f);
    return true;
}

inline std::string ExeDir(HMODULE module) {
    char path[MAX_PATH] = {};
    GetModuleFileNameA(module, path, MAX_PATH);
    std::string s(path);
    auto pos = s.find_last_of("\\/");
    return pos == std::string::npos ? std::string(".") : s.substr(0, pos);
}

}  // namespace hhk
