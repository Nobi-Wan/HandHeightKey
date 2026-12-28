// HandHeightKey - OpenXR API layer
// Sends a configurable keystroke when a tracked hand is raised above a given height
// (and optionally again when it is lowered below height - hysteresis).
//
// Talks to the companion GUI through named shared memory (see hhk_shared.h):
//   layer -> GUI : live hand heights and status, every frame
//   GUI -> layer : new settings, applied immediately without restarting the game

#include "hhk_shared.h"

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#include <objbase.h>
#include <shellapi.h>
#include <tlhelp32.h>

#include <cmath>
#include <cstdarg>
#include <functional>
#include <map>
#include <memory>
#include <mutex>

#define LAYER_NAME "XR_APILAYER_NOVENDOR_handheightkey"

namespace {

// ------------------------------------------------------------------ logging / config

hhk::Config g_cfg;
std::vector<WORD> g_keys;
XrHandJointEXT g_joint = XR_HAND_JOINT_PALM_EXT;
std::string g_iniPath;
char g_appName[128] = "";

FILE* g_log = nullptr;
std::mutex g_logMutex;

HANDLE g_shmHandle = nullptr;
hhk::Shared* g_shm = nullptr;
LONG g_lastConfigSeq = 0;

void Log(const char* fmt, ...) {
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::lock_guard<std::mutex> lk(g_logMutex);
    OutputDebugStringA("[HandHeightKey] ");
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
    if (g_log) {
        fprintf(g_log, "%s\n", buf);
        fflush(g_log);
    }
}

XrHandJointEXT JointFromConfig(int32_t j) {
    switch (j) {
    case hhk::JointWrist: return XR_HAND_JOINT_WRIST_EXT;
    case hhk::JointIndexTip: return XR_HAND_JOINT_INDEX_TIP_EXT;
    case hhk::JointMiddleTip: return XR_HAND_JOINT_MIDDLE_TIP_EXT;
    default: return XR_HAND_JOINT_PALM_EXT;
    }
}

// ------------------------------------------------------------------ keyboard

bool IsExtendedKey(WORD vk) {
    switch (vk) {
    case VK_RCONTROL: case VK_RMENU: case VK_INSERT: case VK_DELETE: case VK_HOME:
    case VK_END: case VK_PRIOR: case VK_NEXT: case VK_LEFT: case VK_RIGHT: case VK_UP:
    case VK_DOWN: case VK_DIVIDE: case VK_NUMLOCK:
        return true;
    default:
        return false;
    }
}

// Scan codes so DirectInput / raw-input games (DCS etc.) see the keys.
void SendKeys(const std::vector<WORD>& keys, bool down) {
    if (keys.empty()) return;
    std::vector<INPUT> inputs;
    auto add = [&](WORD vk) {
        INPUT in{};
        in.type = INPUT_KEYBOARD;
        in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        in.ki.dwFlags = KEYEVENTF_SCANCODE | (IsExtendedKey(vk) ? KEYEVENTF_EXTENDEDKEY : 0) |
                        (down ? 0 : KEYEVENTF_KEYUP);
        inputs.push_back(in);
    };
    if (down) for (WORD vk : keys) add(vk);
    else for (auto it = keys.rbegin(); it != keys.rend(); ++it) add(*it);
    SendInput((UINT)inputs.size(), inputs.data(), sizeof(INPUT));
}

// ------------------------------------------------------------------ OpenXR state

PFN_xrGetInstanceProcAddr next_xrGetInstanceProcAddr = nullptr;
PFN_xrDestroyInstance next_xrDestroyInstance = nullptr;
PFN_xrCreateSession next_xrCreateSession = nullptr;
PFN_xrDestroySession next_xrDestroySession = nullptr;
PFN_xrWaitFrame next_xrWaitFrame = nullptr;
PFN_xrGetSystemProperties next_xrGetSystemProperties = nullptr;
PFN_xrCreateReferenceSpace next_xrCreateReferenceSpace = nullptr;
PFN_xrDestroySpace next_xrDestroySpace = nullptr;
PFN_xrLocateSpace next_xrLocateSpace = nullptr;  // optional: head direction for "forward"
PFN_xrCreateHandTrackerEXT next_xrCreateHandTrackerEXT = nullptr;
PFN_xrDestroyHandTrackerEXT next_xrDestroyHandTrackerEXT = nullptr;
PFN_xrLocateHandJointsEXT next_xrLocateHandJointsEXT = nullptr;

// Per-instance state. An app may create several instances (the CTS does), so nothing about an
// instance may live in globals. All access under g_stateMutex.
struct InstanceInfo {
    bool appEnabledHand = false;  // the APP enabled XR_EXT_hand_tracking itself
    bool handTracking = false;    // extension active on the runtime and functions resolved
    bool dataSource = false;      // XR_EXT_hand_tracking_data_source active
};
std::map<XrInstance, InstanceInfo> g_instances;

std::mutex g_stateMutex;
// The one session the layer works with (the first one created). Further sessions - allowed by
// some runtimes - are passed through untouched.
XrSession g_session = XR_NULL_HANDLE;
XrInstance g_sessionInstance = XR_NULL_HANDLE;
XrSpace g_space = XR_NULL_HANDLE;
XrSpace g_viewSpace = XR_NULL_HANDLE;  // head pose, for the forward direction of the reference point
int32_t g_activeSpace = hhk::SpaceStage;  // stage, or local if the runtime has no stage space
XrHandTrackerEXT g_trackers[2] = {XR_NULL_HANDLE, XR_NULL_HANDLE};  // 0 = left, 1 = right

struct TriggerState {
    bool triggered = false;
    ULONGLONG aboveSince = 0;
    bool keyDown = false;
    ULONGLONG keyDownAt = 0;
    ULONGLONG lastHeightLog = 0;
    uint32_t keyEvents = 0;
    uint32_t appStarts = 0;
    uint32_t refCaptures = 0;
    uint32_t suppressed = 0;
    bool extraTapDown = false;   // key tap from a long press of the reference button
    ULONGLONG extraTapAt = 0;
} g_st;

struct LiveHands {
    bool posValid[2] = {false, false};
    XrVector3f pos[2] = {};      // joint position in the active reference space
    bool valid[2] = {false, false};
    float value[2] = {0.0f, 0.0f};  // along the hand's axis (see ComputeValue)
} g_live;

hhk::ReferencePoint g_ref;     // current reference point (loaded at session start)
hhk::RefTrigger g_refTrigger;  // parsed from g_cfg.refButton
hhk::RefTriggerPoller g_refPoller;
LONG g_lastSetRefCmd = 0, g_lastClearRefCmd = 0;

void ReleaseKeyIfDown() {
    if (g_st.keyDown) {
        SendKeys(g_keys, false);
        g_st.keyDown = false;
    }
}

void ReleaseExtraTap() {
    if (g_st.extraTapDown) {
        SendKeys(g_keys, false);
        g_st.extraTapDown = false;
    }
}

// True if the foreground window belongs to this process - the game the layer runs in.
bool GameInForeground() {
    HWND fg = GetForegroundWindow();
    DWORD pid = 0;
    if (fg) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// "Only while the game has the focus": false (and counted, logged) if output must be held back.
bool OutputAllowed(const char* what) {
    if (!g_cfg.foregroundOnly || GameInForeground()) return true;
    ++g_st.suppressed;
    Log("%s held back - the game is not in the foreground", what);
    return false;
}

void PressKey(ULONGLONG now) {
    if (g_keys.empty()) return;  // no key configured (app start only)
    if (!OutputAllowed("Key")) return;
    if (g_st.keyDown) SendKeys(g_keys, false);  // previous tap still in progress
    SendKeys(g_keys, true);
    g_st.keyDown = true;
    g_st.keyDownAt = now;
    ++g_st.keyEvents;
}

// ------------------------------------------------------------------ app start

// Runs a job on its own thread, so slow work (starting a program, writing a file) never stalls
// the game's frame loop. The thread holds its own reference to the layer DLL: the loader unloads
// layers on xrDestroyInstance, and the thread must still be able to run its code then.
struct BackgroundJob {
    std::function<void()> fn;
    HMODULE self;
};

DWORD WINAPI BackgroundThread(LPVOID param) {
    HMODULE self;
    {
        std::unique_ptr<BackgroundJob> job(static_cast<BackgroundJob*>(param));
        self = job->self;
        job->fn();
    }
    FreeLibraryAndExitThread(self, 0);  // the DLL may only be unloaded after this thread is gone
    return 0;
}

bool RunInBackground(std::function<void()> fn) {
    HMODULE self = nullptr;
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCSTR)&RunInBackground, &self)) return false;
    auto* job = new BackgroundJob{std::move(fn), self};
    HANDLE th = CreateThread(nullptr, 0, BackgroundThread, job, 0, nullptr);
    if (!th) {
        Log("Could not create a background thread (error %lu)", GetLastError());
        delete job;
        FreeLibrary(self);
        return false;
    }
    CloseHandle(th);
    return true;
}

bool IsProcessRunning(const std::string& exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32 pe{sizeof(pe)};
    bool found = false;
    for (BOOL ok = Process32First(snap, &pe); ok && !found; ok = Process32Next(snap, &pe))
        found = _stricmp(pe.szExeFile, exeName.c_str()) == 0;
    CloseHandle(snap);
    return found;
}

// ShellExecuteEx can take a while (it may even show a "how do you want to open this" lookup).
void StartApp(const std::string& file, const std::string& args, bool skipIfRunning) {
    std::string name = file.substr(file.find_last_of("\\/") + 1);
    bool isExe = name.size() > 4 && _stricmp(name.c_str() + name.size() - 4, ".exe") == 0;
    if (skipIfRunning && isExe && IsProcessRunning(name)) {
        Log("App start skipped - %s is already running", name.c_str());
        return;
    }
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    std::string dir;
    auto slash = file.find_last_of("\\/");
    if (slash != std::string::npos && file.find("://") == std::string::npos) dir = file.substr(0, slash);
    SHELLEXECUTEINFOA sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpFile = file.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();  // start in the program's folder
    sei.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExA(&sei))
        Log("Started: %s %s", file.c_str(), args.c_str());
    else
        Log("Starting '%s' failed (error %lu)", file.c_str(), GetLastError());
    if (SUCCEEDED(co)) CoUninitialize();
}

void LaunchApp() {
    if (!g_cfg.runEnabled || !g_cfg.runPath[0]) return;
    if (!OutputAllowed("App start")) return;
    std::string path = g_cfg.runPath, args = g_cfg.runArgs;
    bool skip = g_cfg.runSkipIfRunning != 0;
    if (RunInBackground([path, args, skip] { StartApp(path, args, skip); })) ++g_st.appStarts;
}

// Called at startup and whenever the GUI publishes new settings (under g_stateMutex once running).
void ApplyConfig(const hhk::Config& in) {
    hhk::Config c = in;
    hhk::Sanitize(c);
    std::vector<WORD> keys;
    std::string bad;
    hhk::ParseKeyCombo(c.key, keys, &bad);
    if (!bad.empty()) Log("Unknown key token(s) ignored: %s", bad.c_str());

    if (g_st.keyDown && (keys != g_keys || !c.enabled)) ReleaseKeyIfDown();  // release with the OLD keys
    if (keys != g_keys || !c.enabled) ReleaseExtraTap();
    if (!c.enabled) {
        g_st.triggered = false;
        g_st.aboveSince = 0;
    }
    if (!hhk::ParseRefTrigger(c.refButton, g_refTrigger)) Log("Invalid reference button '%s' ignored", c.refButton);
    if (strcmp(c.refButton, g_cfg.refButton) != 0) g_refPoller = hhk::RefTriggerPoller{};
    g_cfg = c;
    g_keys = keys;
    g_joint = JointFromConfig(c.joint);
    Log("Config: enabled=%d key='%s' (%zu keys) mode=%s tapOnLower=%d hyst=%.3f minAbove=%d tap=%d joint=%s",
        c.enabled, c.key, keys.size(), hhk::kModeNames[c.mode], c.tapOnLower, c.hysteresis, c.minAboveMs, c.tapMs,
        hhk::kJointNames[c.joint]);
    Log("Config: reference button='%s' left=%s %.3f right=%s %.3f", c.refButton, hhk::kAxisNames[c.axis[0]],
        c.threshold[0], hhk::kAxisNames[c.axis[1]], c.threshold[1]);
    if (c.foregroundOnly) Log("Config: keys / app starts only while the game has the focus");
    if (c.runEnabled)
        Log("Config: start app on %s: '%s' args '%s'%s", hhk::kRunOnNames[c.runOn], c.runPath, c.runArgs,
            c.runSkipIfRunning ? " (skip if running)" : "");
}

void LoadConfig() {
    static bool loaded = false;
    if (loaded) return;
    loaded = true;

    fopen_s(&g_log, hhk::LogPath().c_str(), "w");

    g_iniPath = hhk::IniPath();
    if (hhk::EnsureIni(g_iniPath)) Log("Created default config: %s", g_iniPath.c_str());
    Log("Loading config: %s", g_iniPath.c_str());
    ApplyConfig(hhk::LoadIni(g_iniPath));

    g_shm = hhk::OpenShared(g_shmHandle);
    if (g_shm) {
        g_lastConfigSeq = hhk::SeqLoad(&g_shm->configSeq);  // the ini wins at startup
        g_lastSetRefCmd = hhk::SeqLoad(&g_shm->setRefCmd);   // ignore commands from before we started
        g_lastClearRefCmd = hhk::SeqLoad(&g_shm->clearRefCmd);
        Log("Shared memory ready");
    } else {
        Log("Shared memory unavailable (error %lu) - GUI will not connect", GetLastError());
    }
}

void PollSharedConfig() {
    if (!g_shm) return;
    LONG seq = hhk::SeqLoad(&g_shm->configSeq);
    if (seq == g_lastConfigSeq || (seq & 1)) return;
    hhk::Config c;
    LONG readSeq = 0;
    if (hhk::SeqRead(&g_shm->configSeq, g_shm->config, c, &readSeq)) {
        g_lastConfigSeq = readSeq;
        Log("New settings received from GUI");
        ApplyConfig(c);
    }
}

void PublishStatus() {
    if (!g_shm) return;
    hhk::LayerStatus s{};
    s.pid = GetCurrentProcessId();
    s.heartbeatMs = GetTickCount64();
    snprintf(s.appName, sizeof(s.appName), "%s", g_appName);
    s.sessionActive = g_session != XR_NULL_HANDLE;
    s.handTracking = g_space != XR_NULL_HANDLE && (g_trackers[0] || g_trackers[1]);
    s.space = g_activeSpace;
    s.enabled = g_cfg.enabled;
    for (int h = 0; h < 2; ++h) {
        s.valid[h] = g_live.valid[h];
        s.value[h] = g_live.value[h];
        s.axis[h] = g_cfg.axis[h];
        s.refSet[h] = g_ref.space == g_activeSpace && g_ref.set[h];
    }
    s.triggered = g_st.triggered;
    s.keyEvents = g_st.keyEvents;
    s.appStarts = g_st.appStarts;
    s.refOtherSpace = g_ref.space >= 0 && g_ref.space != g_activeSpace;
    s.refCaptures = g_st.refCaptures;
    s.refTime = g_ref.space >= 0 ? g_ref.time : 0;
    static ULONGLONG fgCheckedAt = 0;
    static bool fg = true;
    if (s.heartbeatMs - fgCheckedAt >= 200) {  // cheap, but no need to ask every frame
        fgCheckedAt = s.heartbeatMs;
        fg = GameInForeground();
    }
    s.foreground = fg;
    s.suppressed = g_st.suppressed;
    hhk::SeqWrite(&g_shm->statusSeq, g_shm->status, s);
}

bool CreateSpace() {
    if (g_space != XR_NULL_HANDLE) {
        next_xrDestroySpace(g_space);
        g_space = XR_NULL_HANDLE;
    }
    if (g_viewSpace == XR_NULL_HANDLE && next_xrLocateSpace) {
        XrReferenceSpaceCreateInfo vs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
        vs.poseInReferenceSpace.orientation.w = 1.0f;
        vs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
        if (XR_FAILED(next_xrCreateReferenceSpace(g_session, &vs, &g_viewSpace))) g_viewSpace = XR_NULL_HANDLE;
    }
    // Always the play area (stage): it doesn't move when you recenter, so the reference point stays
    // where you set it. Only if the runtime has no stage space, local is used instead.
    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.poseInReferenceSpace.orientation.w = 1.0f;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_STAGE;
    if (XR_SUCCEEDED(next_xrCreateReferenceSpace(g_session, &rs, &g_space))) {
        g_activeSpace = hhk::SpaceStage;
        Log("Reference space: STAGE");
        return true;
    }
    Log("STAGE space unavailable, using LOCAL (recentering will move the reference point)");
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    if (XR_SUCCEEDED(next_xrCreateReferenceSpace(g_session, &rs, &g_space))) {
        g_activeSpace = hhk::SpaceLocal;
        return true;
    }
    g_space = XR_NULL_HANDLE;
    Log("Could not create reference space");
    return false;
}

bool LocateHand(int idx, XrTime time, XrVector3f& out) {
    if (g_trackers[idx] == XR_NULL_HANDLE || g_space == XR_NULL_HANDLE) return false;
    XrHandJointLocationEXT joints[XR_HAND_JOINT_COUNT_EXT];
    XrHandJointLocationsEXT locs{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
    locs.jointCount = XR_HAND_JOINT_COUNT_EXT;
    locs.jointLocations = joints;
    XrHandJointsLocateInfoEXT info{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT};
    info.baseSpace = g_space;
    info.time = time;
    if (XR_FAILED(next_xrLocateHandJointsEXT(g_trackers[idx], &info, &locs)) || !locs.isActive) return false;
    const auto& j = joints[g_joint];
    if (!(j.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) return false;
    out = j.pose.position;
    return true;
}

// Horizontal facing of the headset in the active space (x, z), unit length. False if unknown or
// looking (nearly) straight up/down.
bool HeadForward(XrTime time, float& fx, float& fz) {
    if (g_viewSpace == XR_NULL_HANDLE || !next_xrLocateSpace) return false;
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    if (XR_FAILED(next_xrLocateSpace(g_viewSpace, g_space, time, &loc)) ||
        !(loc.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT))
        return false;
    const XrQuaternionf& q = loc.pose.orientation;
    // the view looks along -Z: rotate (0, 0, -1) by q
    float x = -2.0f * (q.x * q.z + q.w * q.y);
    float z = -(1.0f - 2.0f * (q.x * q.x + q.y * q.y));
    float len = std::sqrt(x * x + z * z);
    if (len < 0.2f) return false;
    fx = x / len;
    fz = z / len;
    return true;
}

// Value of a hand along its axis - the same meaning as its threshold.
bool ComputeValue(int h, float& v) {
    int axis = g_cfg.axis[h];
    if (axis == hhk::AxisOff || !g_live.posValid[h]) return false;
    if (g_ref.space != g_activeSpace || !g_ref.set[h]) return false;  // no reference for this hand
    XrVector3f p = g_live.pos[h];
    p.x -= g_ref.pos[h][0];
    p.y -= g_ref.pos[h][1];
    p.z -= g_ref.pos[h][2];
    float forward = p.x * g_ref.fwd[0] + p.z * g_ref.fwd[1];
    v = axis == hhk::AxisUp ? p.y : axis == hhk::AxisForward ? forward : -forward;
    return true;
}

void SaveReferenceAsync() {
    hhk::ReferencePoint r = g_ref;
    RunInBackground([r] {
        if (!hhk::SaveReference(hhk::RefPath(), r)) Log("Could not save the reference point (error %lu)", GetLastError());
    });
}

// Takes the current hand positions as the new reference point.
void CaptureReference(XrTime time, const char* source) {
    if (g_space == XR_NULL_HANDLE) return;
    if (!g_live.posValid[0] && !g_live.posValid[1]) {
        Log("Reference point NOT set (%s): no hand is tracked", source);
        return;
    }
    hhk::ReferencePoint r;
    if (g_ref.space == g_activeSpace) r = g_ref;  // keeps the old point of a hand that isn't tracked now
    r.space = g_activeSpace;
    for (int h = 0; h < 2; ++h)
        if (g_live.posValid[h]) {
            r.set[h] = true;
            r.pos[h][0] = g_live.pos[h].x;
            r.pos[h][1] = g_live.pos[h].y;
            r.pos[h][2] = g_live.pos[h].z;
        }
    float fx, fz;
    if (HeadForward(time, fx, fz)) {
        r.fwd[0] = fx;
        r.fwd[1] = fz;
    }
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    r.time = ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
    g_ref = r;
    ++g_st.refCaptures;
    // a hand that was "up" relative to the old point must not fire just because the point moved
    g_st.triggered = false;
    g_st.aboveSince = 0;
    ReleaseKeyIfDown();
    Log("Reference point set (%s): left %s, right %s, forward (%.2f, %.2f)", source,
        g_live.posValid[0] ? "captured" : (r.set[0] ? "kept" : "none"),
        g_live.posValid[1] ? "captured" : (r.set[1] ? "kept" : "none"), r.fwd[0], r.fwd[1]);
    SaveReferenceAsync();
}

void ClearReference() {
    g_ref = hhk::ReferencePoint{};
    g_st.triggered = false;
    g_st.aboveSince = 0;
    ReleaseKeyIfDown();
    Log("Reference point cleared");
    SaveReferenceAsync();
}

void Update(XrTime time) {
    std::lock_guard<std::mutex> lk(g_stateMutex);
    if (g_session == XR_NULL_HANDLE) return;

    PollSharedConfig();

    for (int i = 0; i < 2; ++i) g_live.posValid[i] = LocateHand(i, time, g_live.pos[i]);

    // reference point: button, or a command from the companion app
    hhk::RefTriggerEvents btn = g_refPoller.Poll(g_refTrigger);
    bool setRef = btn.pressed;
    const char* source = "button";
    if (g_shm) {
        LONG cmd = hhk::SeqLoad(&g_shm->setRefCmd);
        if (cmd != g_lastSetRefCmd) {
            g_lastSetRefCmd = cmd;
            setRef = true;
            source = "companion app";
        }
        cmd = hhk::SeqLoad(&g_shm->clearRefCmd);
        if (cmd != g_lastClearRefCmd) {
            g_lastClearRefCmd = cmd;
            ClearReference();
        }
    }
    if (setRef) CaptureReference(time, source);

    // Holding the reference button for 1 s also taps the key once (the reference was already set
    // when the button went down). Skipped while the hand gesture holds the same key down.
    ULONGLONG tnow = GetTickCount64();
    if (btn.longPress && g_cfg.enabled && !g_keys.empty()) {
        if (g_st.keyDown || g_st.extraTapDown) {
            Log("Reference button held 1 s - key not sent, it is already down");
        } else if (OutputAllowed("Key (reference button held 1 s)")) {
            SendKeys(g_keys, true);
            g_st.extraTapDown = true;
            g_st.extraTapAt = tnow;
            ++g_st.keyEvents;
            Log("Reference button held 1 s - key tapped");
        }
    }
    if (g_st.extraTapDown && tnow - g_st.extraTapAt >= (ULONGLONG)g_cfg.tapMs) {
        SendKeys(g_keys, false);
        g_st.extraTapDown = false;
    }

    // Each active hand gives "how far beyond its threshold" (score). The highest score of the
    // tracked hands drives one shared state machine: up when > 0, down again when < -hysteresis.
    bool valid = false;
    float h = 0.0f;
    for (int i = 0; i < 2; ++i) {
        g_live.valid[i] = ComputeValue(i, g_live.value[i]);
        if (!g_live.valid[i]) continue;
        float score = g_live.value[i] - g_cfg.threshold[i];
        h = valid ? std::max(h, score) : score;
        valid = true;
    }

    ULONGLONG now = GetTickCount64();

    if (g_cfg.logHeights && now - g_st.lastHeightLog >= 1000) {
        g_st.lastHeightLog = now;
        Log("Values  left(%s)=%s%.3f  right(%s)=%s%.3f  (thresholds %.3f / %.3f)", hhk::kAxisNames[g_cfg.axis[0]],
            g_live.valid[0] ? "" : "(n/a) ", g_live.value[0], hhk::kAxisNames[g_cfg.axis[1]],
            g_live.valid[1] ? "" : "(n/a) ", g_live.value[1], g_cfg.threshold[0], g_cfg.threshold[1]);
    }

    if (g_cfg.enabled) {
        if (!g_st.triggered) {
            if (valid && h > 0.0f) {
                if (!g_st.aboveSince) g_st.aboveSince = now;
                if (now - g_st.aboveSince >= (ULONGLONG)g_cfg.minAboveMs) {
                    g_st.triggered = true;
                    PressKey(now);
                    if (g_cfg.runOn != hhk::RunOnLower) LaunchApp();  // after the key: the app may take focus
                    Log("Raised (%.3f beyond threshold) - key %s", h, g_cfg.mode == hhk::ModeHold ? "held" : "tapped");
                }
            } else {
                g_st.aboveSince = 0;
            }
        } else {
            bool lowered = valid && h < -g_cfg.hysteresis;
            bool lost = !valid && g_cfg.releaseOnTrackingLoss;
            if (lowered || lost) {
                g_st.triggered = false;
                g_st.aboveSince = 0;
                if (g_cfg.mode == hhk::ModeHold) {
                    ReleaseKeyIfDown();
                } else if (g_cfg.tapOnLower) {
                    PressKey(now);
                }
                if (g_cfg.runOn != hhk::RunOnRaise) LaunchApp();
                Log("Lowered (%s), %.3f from threshold", lowered ? "hand lowered" : "tracking lost", valid ? h : 0.0f);
            }
        }
        if (g_cfg.mode == hhk::ModeTap && g_st.keyDown && now - g_st.keyDownAt >= (ULONGLONG)g_cfg.tapMs)
            ReleaseKeyIfDown();
    }

    PublishStatus();
}

void DestroySessionResources() {
    std::lock_guard<std::mutex> lk(g_stateMutex);
    ReleaseKeyIfDown();
    ReleaseExtraTap();
    g_st = TriggerState{};
    g_live = LiveHands{};
    for (auto& t : g_trackers) {
        if (t != XR_NULL_HANDLE && next_xrDestroyHandTrackerEXT) next_xrDestroyHandTrackerEXT(t);
        t = XR_NULL_HANDLE;
    }
    if (g_space != XR_NULL_HANDLE && next_xrDestroySpace) next_xrDestroySpace(g_space);
    if (g_viewSpace != XR_NULL_HANDLE && next_xrDestroySpace) next_xrDestroySpace(g_viewSpace);
    g_space = XR_NULL_HANDLE;
    g_viewSpace = XR_NULL_HANDLE;
    g_session = XR_NULL_HANDLE;
    g_sessionInstance = XR_NULL_HANDLE;
    PublishStatus();
}

// ------------------------------------------------------------------ hooks

bool g_faulted = false;

// Our per-frame work runs under an SEH guard (MSVC): a crash in it disables the layer
// instead of taking the game down.
void UpdateGuarded(XrTime time) {
#ifdef _MSC_VER
    __try {
        Update(time);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_faulted = true;
        Log("Exception 0x%08lX in per-frame update - layer disabled for this session", GetExceptionCode());
    }
#else
    Update(time);
#endif
}

XrResult XRAPI_CALL Layer_xrWaitFrame(XrSession session, const XrFrameWaitInfo* waitInfo, XrFrameState* frameState) {
    static bool first = true;
    if (first) { first = false; Log("First xrWaitFrame"); }
    XrResult r = next_xrWaitFrame(session, waitInfo, frameState);
    if (XR_SUCCEEDED(r) && !g_faulted && session == g_session && frameState)
        UpdateGuarded(frameState->predictedDisplayTime);
    return r;
}

XrResult XRAPI_CALL Layer_xrCreateSession(XrInstance instance, const XrSessionCreateInfo* createInfo, XrSession* session) {
    Log("xrCreateSession");
    XrResult r = next_xrCreateSession(instance, createInfo, session);
    Log("xrCreateSession result: %d", (int)r);
    g_faulted = false;
    if (XR_FAILED(r)) return r;

    std::lock_guard<std::mutex> lk(g_stateMutex);
    if (g_session != XR_NULL_HANDLE) {
        Log("Additional session - passed through, the layer keeps working with the first one");
        return r;
    }
    InstanceInfo info;
    if (auto it = g_instances.find(instance); it != g_instances.end()) info = it->second;
    g_session = *session;  // tracked even without hand tracking, so the GUI sees the game
    g_sessionInstance = instance;
    g_st = TriggerState{};
    g_live = LiveHands{};
    g_ref = hhk::LoadReference(hhk::RefPath());
    if (g_ref.space >= 0)
        Log("Reference point loaded (%s space): left %s, right %s", hhk::kSpaceNames[g_ref.space],
            g_ref.set[0] ? "set" : "none", g_ref.set[1] ? "set" : "none");

    if (!info.handTracking) {
        Log("Hand tracking extension not enabled - heights unavailable");
        PublishStatus();
        return r;
    }

    XrSystemHandTrackingPropertiesEXT htProps{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
    XrSystemProperties sysProps{XR_TYPE_SYSTEM_PROPERTIES, &htProps};
    if (XR_FAILED(next_xrGetSystemProperties(instance, createInfo->systemId, &sysProps)) ||
        !htProps.supportsHandTracking) {
        Log("System '%s' does not support hand tracking - layer inactive", sysProps.systemName);
        PublishStatus();
        return r;
    }
    Log("System: %s", sysProps.systemName);

    if (!CreateSpace()) {
        PublishStatus();
        return r;
    }

    XrHandTrackingDataSourceEXT sources[2] = {XR_HAND_TRACKING_DATA_SOURCE_UNOBSTRUCTED_EXT,
                                              XR_HAND_TRACKING_DATA_SOURCE_CONTROLLER_EXT};
    XrHandTrackingDataSourceInfoEXT dsInfo{XR_TYPE_HAND_TRACKING_DATA_SOURCE_INFO_EXT};
    dsInfo.requestedDataSourceCount = 2;
    dsInfo.requestedDataSources = sources;

    const XrHandEXT hands[2] = {XR_HAND_LEFT_EXT, XR_HAND_RIGHT_EXT};
    for (int i = 0; i < 2; ++i) {
        XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
        ci.next = info.dataSource ? &dsInfo : nullptr;
        ci.hand = hands[i];
        ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        Log("Creating %s hand tracker", i ? "right" : "left");
        XrResult hr = next_xrCreateHandTrackerEXT(*session, &ci, &g_trackers[i]);
        if (XR_FAILED(hr)) {
            Log("xrCreateHandTrackerEXT(%s) failed: %d", i ? "right" : "left", (int)hr);
            g_trackers[i] = XR_NULL_HANDLE;
        }
    }

    Log("Session ready (controller data source: %s)", info.dataSource ? "yes" : "no");
    PublishStatus();
    return r;
}

XrResult XRAPI_CALL Layer_xrDestroySession(XrSession session) {
    Log("xrDestroySession");
    if (session == g_session) DestroySessionResources();
    return next_xrDestroySession(session);
}

XrResult XRAPI_CALL Layer_xrDestroyInstance(XrInstance instance) {
    Log("xrDestroyInstance");
    bool ownsSession;
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        ownsSession = instance != XR_NULL_HANDLE && instance == g_sessionInstance;
    }
    // Destroying an instance destroys its sessions too - clean up our handles first,
    // but only if our session belongs to THIS instance.
    if (ownsSession) DestroySessionResources();
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_instances.erase(instance);
    }
    return next_xrDestroyInstance(instance);
}

bool IsHandTrackingFunction(const char* name) {
    return !strcmp(name, "xrCreateHandTrackerEXT") || !strcmp(name, "xrDestroyHandTrackerEXT") ||
           !strcmp(name, "xrLocateHandJointsEXT");
}

XrResult XRAPI_CALL Layer_xrGetInstanceProcAddr(XrInstance instance, const char* name, PFN_xrVoidFunction* function) {
    if (!function) return XR_ERROR_VALIDATION_FAILURE;
    *function = nullptr;
    if (!name) return XR_ERROR_VALIDATION_FAILURE;
    if (!next_xrGetInstanceProcAddr) return XR_ERROR_HANDLE_INVALID;

    // The layer enables XR_EXT_hand_tracking for its own use. If the app didn't enable it, the
    // app must not see its functions (the spec requires XR_ERROR_FUNCTION_UNSUPPORTED).
    if (instance != XR_NULL_HANDLE && IsHandTrackingFunction(name)) {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        auto it = g_instances.find(instance);
        if (it != g_instances.end() && !it->second.appEnabledHand) return XR_ERROR_FUNCTION_UNSUPPORTED;
    }

    // Ask the next layer / runtime first: it validates the handle and decides whether the function
    // exists. Only on success is the pointer replaced with our hook - this way the app gets
    // exactly the same results and errors as without the layer.
    XrResult r = next_xrGetInstanceProcAddr(instance, name, function);
    if (XR_FAILED(r)) {
        *function = nullptr;
        return r;
    }
    if (!strcmp(name, "xrGetInstanceProcAddr")) *function = (PFN_xrVoidFunction)Layer_xrGetInstanceProcAddr;
    else if (!strcmp(name, "xrDestroyInstance")) *function = (PFN_xrVoidFunction)Layer_xrDestroyInstance;
    else if (!strcmp(name, "xrCreateSession")) *function = (PFN_xrVoidFunction)Layer_xrCreateSession;
    else if (!strcmp(name, "xrDestroySession")) *function = (PFN_xrVoidFunction)Layer_xrDestroySession;
    else if (!strcmp(name, "xrWaitFrame")) *function = (PFN_xrVoidFunction)Layer_xrWaitFrame;
    return r;
}

template <typename T>
void Resolve(XrInstance inst, const char* name, T& fn) {
    if (XR_FAILED(next_xrGetInstanceProcAddr(inst, name, (PFN_xrVoidFunction*)&fn))) fn = nullptr;
}

XrResult XRAPI_CALL Layer_xrCreateApiLayerInstance(const XrInstanceCreateInfo* info,
                                                   const XrApiLayerCreateInfo* apiLayerInfo,
                                                   XrInstance* instance) {
    LoadConfig();
    Log("xrCreateApiLayerInstance: app='%s' engine='%s' api=%u.%u",
        info ? info->applicationInfo.applicationName : "?", info ? info->applicationInfo.engineName : "?",
        info ? (unsigned)XR_VERSION_MAJOR(info->applicationInfo.apiVersion) : 0,
        info ? (unsigned)XR_VERSION_MINOR(info->applicationInfo.apiVersion) : 0);
    if (!info || !apiLayerInfo || !apiLayerInfo->nextInfo || !instance ||
        apiLayerInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO ||
        apiLayerInfo->nextInfo->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO ||
        !apiLayerInfo->nextInfo->nextGetInstanceProcAddr || !apiLayerInfo->nextInfo->nextCreateApiLayerInstance)
        return XR_ERROR_INITIALIZATION_FAILED;
    next_xrGetInstanceProcAddr = apiLayerInfo->nextInfo->nextGetInstanceProcAddr;
    snprintf(g_appName, sizeof(g_appName), "%s", info->applicationInfo.applicationName);
    Log("Next in chain: '%s'", apiLayerInfo->nextInfo->layerName);

    XrApiLayerCreateInfo chain = *apiLayerInfo;
    chain.nextInfo = apiLayerInfo->nextInfo->next;

    std::vector<const char*> exts;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        exts.push_back(info->enabledExtensionNames[i]);
        Log("  app extension: %s", info->enabledExtensionNames[i]);
    }
    auto has = [&](const char* e) {
        return std::any_of(exts.begin(), exts.end(), [&](const char* x) { return x && !strcmp(x, e); });
    };
    const bool appHand = has(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
    const bool appDataSource = has(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);

    // No pre-instance query of the runtime (that call crashes some runtimes/layers).
    // Instead: try with both extensions, then hand tracking only, then the app's original list.
    XrResult r = XR_ERROR_INITIALIZATION_FAILED;
    bool gotHand = false, gotDataSource = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        if (!g_cfg.enabled && attempt < 2) continue;
        std::vector<const char*> tryExts = exts;
        bool addHand = attempt < 2 && !appHand;
        bool addDs = attempt == 0 && !appDataSource;
        if (attempt == 1 && appHand) continue;  // nothing different to try
        if (addHand) tryExts.push_back(XR_EXT_HAND_TRACKING_EXTENSION_NAME);
        if (addDs) tryExts.push_back(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME);

        XrInstanceCreateInfo ci = *info;
        ci.enabledExtensionCount = (uint32_t)tryExts.size();
        ci.enabledExtensionNames = tryExts.data();
        Log("Attempt %d: creating instance (+hand=%d +datasource=%d)", attempt, addHand, addDs);
        r = apiLayerInfo->nextInfo->nextCreateApiLayerInstance(&ci, &chain, instance);
        Log("Attempt %d result: %d", attempt, (int)r);
        if (XR_SUCCEEDED(r)) {
            gotHand = appHand || attempt < 2;
            gotDataSource = appDataSource || attempt == 0;
            break;
        }
        if (r != XR_ERROR_EXTENSION_NOT_PRESENT && attempt < 2) {
            // Unexpected error - go straight to the untouched create info.
            attempt = 1;
        }
    }
    if (XR_FAILED(r)) return r;

    InstanceInfo inst;
    inst.appEnabledHand = appHand;
    inst.handTracking = gotHand && (g_cfg.enabled || appHand);
    inst.dataSource = gotDataSource && (g_cfg.enabled || appDataSource);

    Resolve(*instance, "xrDestroyInstance", next_xrDestroyInstance);
    Resolve(*instance, "xrCreateSession", next_xrCreateSession);
    Resolve(*instance, "xrDestroySession", next_xrDestroySession);
    Resolve(*instance, "xrWaitFrame", next_xrWaitFrame);
    Resolve(*instance, "xrGetSystemProperties", next_xrGetSystemProperties);
    Resolve(*instance, "xrCreateReferenceSpace", next_xrCreateReferenceSpace);
    Resolve(*instance, "xrDestroySpace", next_xrDestroySpace);
    Resolve(*instance, "xrLocateSpace", next_xrLocateSpace);
    if (inst.handTracking) {
        Resolve(*instance, "xrCreateHandTrackerEXT", next_xrCreateHandTrackerEXT);
        Resolve(*instance, "xrDestroyHandTrackerEXT", next_xrDestroyHandTrackerEXT);
        Resolve(*instance, "xrLocateHandJointsEXT", next_xrLocateHandJointsEXT);
        if (!next_xrCreateHandTrackerEXT || !next_xrDestroyHandTrackerEXT || !next_xrLocateHandJointsEXT)
            inst.handTracking = false;
    }
    if (!next_xrDestroyInstance || !next_xrCreateSession || !next_xrDestroySession || !next_xrWaitFrame ||
        !next_xrGetSystemProperties || !next_xrCreateReferenceSpace || !next_xrDestroySpace) {
        Log("Failed to resolve core functions - layer inactive");
        inst.handTracking = false;
    }
    {
        std::lock_guard<std::mutex> lk(g_stateMutex);
        g_instances[*instance] = inst;
    }
    Log("Instance ready. Hand tracking: %s, controller data source: %s",
        inst.handTracking ? "enabled" : "NOT available", inst.dataSource ? "yes" : "no");
    return r;
}

}  // namespace

// ------------------------------------------------------------------ loader entry point

extern "C" __declspec(dllexport) XrResult XRAPI_CALL
xrNegotiateLoaderApiLayerInterface(const XrNegotiateLoaderInfo* loaderInfo, const char* /*layerName*/,
                                   XrNegotiateApiLayerRequest* apiLayerRequest) {
    LoadConfig();
    Log("xrNegotiateLoaderApiLayerInterface called");
    if (!loaderInfo || !apiLayerRequest ||
        loaderInfo->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO ||
        loaderInfo->structVersion != XR_LOADER_INFO_STRUCT_VERSION ||
        loaderInfo->structSize != sizeof(XrNegotiateLoaderInfo) ||
        apiLayerRequest->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
        apiLayerRequest->structVersion != XR_API_LAYER_INFO_STRUCT_VERSION ||
        apiLayerRequest->structSize != sizeof(XrNegotiateApiLayerRequest) ||
        loaderInfo->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION ||
        loaderInfo->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION) {
        Log("Negotiation failed: incompatible loader");
        return XR_ERROR_INITIALIZATION_FAILED;
    }
    apiLayerRequest->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    // Never claim a newer API than the game's loader knows about (old loaders reject that).
    apiLayerRequest->layerApiVersion =
        loaderInfo->maxApiVersion < XR_CURRENT_API_VERSION ? loaderInfo->maxApiVersion : XR_CURRENT_API_VERSION;
    Log("Negotiated: loader api %u.%u-%u.%u, layer api %u.%u",
        (unsigned)XR_VERSION_MAJOR(loaderInfo->minApiVersion), (unsigned)XR_VERSION_MINOR(loaderInfo->minApiVersion),
        (unsigned)XR_VERSION_MAJOR(loaderInfo->maxApiVersion), (unsigned)XR_VERSION_MINOR(loaderInfo->maxApiVersion),
        (unsigned)XR_VERSION_MAJOR(apiLayerRequest->layerApiVersion), (unsigned)XR_VERSION_MINOR(apiLayerRequest->layerApiVersion));
    apiLayerRequest->getInstanceProcAddr = Layer_xrGetInstanceProcAddr;
    apiLayerRequest->createApiLayerInstance = Layer_xrCreateApiLayerInstance;
    return XR_SUCCESS;
}
