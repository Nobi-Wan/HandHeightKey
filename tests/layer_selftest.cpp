// Layer self-test: loads the HandHeightKey layer DLL exactly like the OpenXR loader does and puts a
// mock runtime underneath it. Checks the rules the OpenXR CTS relies on at the layer boundary:
// a layer must be invisible to the app (same results, same errors, no extra functions, no leaks).
//
// Usage: layer_selftest.exe <path to XR_APILAYER_NOVENDOR_handheightkey.dll>
// Exit code 0 = all checks passed.
//
// The test uses its own settings folder (HANDHEIGHTKEY_DATA_DIR) with an empty key, so it never
// touches your real settings and never sends keystrokes.

#include "hhk_shared.h"

#include <openxr/openxr.h>
#include <openxr/openxr_loader_negotiation.h>

#include <cmath>
#include <cstdio>
#include <map>
#include <cstring>
#include <set>
#include <string>
#include <vector>

static int g_pass = 0, g_fail = 0;
static void Check(bool ok, const char* what) {
    (ok ? g_pass : g_fail)++;
    printf("  %s  %s\n", ok ? "PASS" : "FAIL", what);
}

// ------------------------------------------------------------------ mock runtime

namespace mock {
bool runtimeHasHand = true, runtimeHasDataSource = true;
std::set<std::string> enabledExts;  // extensions enabled on the most recent instance
int instancesAlive = 0, sessionsAlive = 0;
int trackersCreated = 0, trackersDestroyed = 0, spacesCreated = 0, spacesDestroyed = 0;
XrVector3f handPos[2] = {};             // position of every joint of the left / right hand
XrQuaternionf headQ = {0, 0, 0, 1};       // head orientation (identity = looking along -Z)
std::map<XrHandTrackerEXT, int> trackerHand;
void SetHands(float y) { handPos[0] = {-0.3f, y, 0.0f}; handPos[1] = {0.3f, y, 0.0f}; }
uintptr_t nextHandle = 0x10000;
template <typename H> H NewHandle() { return (H)(nextHandle += 0x10); }

XrResult XRAPI_CALL CreateApiLayerInstance(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo*,
                                           XrInstance* inst) {
    std::set<std::string> e;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        std::string n = info->enabledExtensionNames[i];
        if ((n == XR_EXT_HAND_TRACKING_EXTENSION_NAME && !runtimeHasHand) ||
            (n == XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME && !runtimeHasDataSource))
            return XR_ERROR_EXTENSION_NOT_PRESENT;
        e.insert(n);
    }
    enabledExts = e;
    *inst = NewHandle<XrInstance>();
    ++instancesAlive;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroyInstance(XrInstance) { --instancesAlive; return XR_SUCCESS; }
XrResult XRAPI_CALL CreateSession(XrInstance, const XrSessionCreateInfo*, XrSession* s) {
    *s = NewHandle<XrSession>();
    ++sessionsAlive;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroySession(XrSession) { --sessionsAlive; return XR_SUCCESS; }
XrResult XRAPI_CALL WaitFrame(XrSession, const XrFrameWaitInfo*, XrFrameState* fs) {
    fs->predictedDisplayTime = 1000;
    fs->shouldRender = XR_TRUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetSystemProperties(XrInstance, XrSystemId, XrSystemProperties* p) {
    strcpy(p->systemName, "MockHMD");
    for (auto* n = (XrBaseOutStructure*)p->next; n; n = n->next)
        if (n->type == XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT)
            ((XrSystemHandTrackingPropertiesEXT*)n)->supportsHandTracking = XR_TRUE;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL CreateReferenceSpace(XrSession, const XrReferenceSpaceCreateInfo*, XrSpace* sp) {
    *sp = NewHandle<XrSpace>();
    ++spacesCreated;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroySpace(XrSpace) { ++spacesDestroyed; return XR_SUCCESS; }
XrResult XRAPI_CALL CreateHandTracker(XrSession, const XrHandTrackerCreateInfoEXT* ci, XrHandTrackerEXT* t) {
    *t = NewHandle<XrHandTrackerEXT>();
    trackerHand[*t] = ci->hand == XR_HAND_LEFT_EXT ? 0 : 1;
    ++trackersCreated;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL DestroyHandTracker(XrHandTrackerEXT) { ++trackersDestroyed; return XR_SUCCESS; }
XrResult XRAPI_CALL LocateHandJoints(XrHandTrackerEXT t, const XrHandJointsLocateInfoEXT*, XrHandJointLocationsEXT* l) {
    l->isActive = XR_TRUE;
    XrVector3f p = handPos[trackerHand[t]];
    for (uint32_t i = 0; i < l->jointCount; ++i) {
        l->jointLocations[i].locationFlags = XR_SPACE_LOCATION_POSITION_VALID_BIT | XR_SPACE_LOCATION_POSITION_TRACKED_BIT;
        l->jointLocations[i].pose.orientation.w = 1.0f;
        l->jointLocations[i].pose.position = p;
    }
    return XR_SUCCESS;
}
XrResult XRAPI_CALL LocateSpace(XrSpace, XrSpace, XrTime, XrSpaceLocation* loc) {  // only used for the head
    loc->locationFlags = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    loc->pose.orientation = headQ;
    loc->pose.position = {0.0f, 1.2f, 0.0f};
    return XR_SUCCESS;
}
XrResult XRAPI_CALL EnumerateInstanceExtensionProperties(const char*, uint32_t, uint32_t* c, XrExtensionProperties*) {
    *c = 0;
    return XR_SUCCESS;
}
XrResult XRAPI_CALL GetInstanceProcAddr(XrInstance inst, const char* name, PFN_xrVoidFunction* fn);

struct Entry { const char* name; PFN_xrVoidFunction fn; bool needsHand; };
const Entry kTable[] = {
    {"xrGetInstanceProcAddr", (PFN_xrVoidFunction)GetInstanceProcAddr, false},
    {"xrDestroyInstance", (PFN_xrVoidFunction)DestroyInstance, false},
    {"xrCreateSession", (PFN_xrVoidFunction)CreateSession, false},
    {"xrDestroySession", (PFN_xrVoidFunction)DestroySession, false},
    {"xrWaitFrame", (PFN_xrVoidFunction)WaitFrame, false},
    {"xrGetSystemProperties", (PFN_xrVoidFunction)GetSystemProperties, false},
    {"xrCreateReferenceSpace", (PFN_xrVoidFunction)CreateReferenceSpace, false},
    {"xrDestroySpace", (PFN_xrVoidFunction)DestroySpace, false},
    {"xrLocateSpace", (PFN_xrVoidFunction)LocateSpace, false},
    {"xrCreateHandTrackerEXT", (PFN_xrVoidFunction)CreateHandTracker, true},
    {"xrDestroyHandTrackerEXT", (PFN_xrVoidFunction)DestroyHandTracker, true},
    {"xrLocateHandJointsEXT", (PFN_xrVoidFunction)LocateHandJoints, true},
};

// Behaves like a conformant runtime: XR_NULL_HANDLE only for the pre-instance functions,
// extension functions only when their extension is enabled, unknown names unsupported.
XrResult XRAPI_CALL GetInstanceProcAddr(XrInstance inst, const char* name, PFN_xrVoidFunction* fn) {
    *fn = nullptr;
    std::string n = name;
    if (inst == XR_NULL_HANDLE) {
        if (n == "xrEnumerateInstanceExtensionProperties") {
            *fn = (PFN_xrVoidFunction)EnumerateInstanceExtensionProperties;
            return XR_SUCCESS;
        }
        return XR_ERROR_HANDLE_INVALID;
    }
    bool hand = enabledExts.count(XR_EXT_HAND_TRACKING_EXTENSION_NAME) != 0;
    for (auto& e : kTable)
        if (n == e.name) {
            if (e.needsHand && !hand) return XR_ERROR_FUNCTION_UNSUPPORTED;
            *fn = e.fn;
            return XR_SUCCESS;
        }
    return XR_ERROR_FUNCTION_UNSUPPORTED;
}
}  // namespace mock

// ------------------------------------------------------------------ harness

struct Layer {
    PFN_xrGetInstanceProcAddr gipa = nullptr;
    PFN_xrCreateApiLayerInstance create = nullptr;
};

static XrResult CreateInstance(const Layer& L, std::vector<const char*> exts, XrInstance& inst) {
    XrInstanceCreateInfo ci{XR_TYPE_INSTANCE_CREATE_INFO};
    strcpy(ci.applicationInfo.applicationName, "LayerSelfTest");
    ci.applicationInfo.apiVersion = XR_API_VERSION_1_0;
    ci.enabledExtensionCount = (uint32_t)exts.size();
    ci.enabledExtensionNames = exts.empty() ? nullptr : exts.data();

    XrApiLayerNextInfo next{XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO, XR_API_LAYER_NEXT_INFO_STRUCT_VERSION,
                            sizeof(next)};
    strcpy(next.layerName, "XR_APILAYER_NOVENDOR_handheightkey");
    next.nextGetInstanceProcAddr = mock::GetInstanceProcAddr;
    next.nextCreateApiLayerInstance = mock::CreateApiLayerInstance;
    next.next = nullptr;
    XrApiLayerCreateInfo li{XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO, XR_API_LAYER_CREATE_INFO_STRUCT_VERSION,
                            sizeof(li)};
    li.loaderInstance = (void*)1;
    li.nextInfo = &next;
    inst = XR_NULL_HANDLE;
    return L.create(&ci, &li, &inst);
}

template <typename F>
static F Get(const Layer& L, XrInstance inst, const char* name) {
    PFN_xrVoidFunction fn = nullptr;
    L.gipa(inst, name, &fn);
    return (F)fn;
}

static XrSession MakeSession(const Layer& L, XrInstance inst) {
    XrSessionCreateInfo sci{XR_TYPE_SESSION_CREATE_INFO};
    sci.systemId = 1;
    XrSession s = XR_NULL_HANDLE;
    Get<PFN_xrCreateSession>(L, inst, "xrCreateSession")(inst, &sci, &s);
    return s;
}

static void Frames(const Layer& L, XrInstance inst, XrSession s, int n) {
    auto wait = Get<PFN_xrWaitFrame>(L, inst, "xrWaitFrame");
    for (int i = 0; i < n; ++i) {
        XrFrameState fs{XR_TYPE_FRAME_STATE};
        wait(s, nullptr, &fs);
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        printf("usage: layer_selftest <layer dll>\n");
        return 2;
    }
    // Private settings folder: no key, start cmd.exe on raise, which appends a line to launched.txt -
    // so the app start can be verified. Written in the format of version 1.3 (Hand=right,
    // Height=1.0 above the floor), so the conversion of old settings is tested too.
    char tmp[MAX_PATH];
    GetTempPathA(MAX_PATH, tmp);
    std::string dataDir = std::string(tmp) + "hhk_selftest_" + std::to_string(GetCurrentProcessId());
    CreateDirectoryA(dataDir.c_str(), nullptr);
    SetEnvironmentVariableA("HANDHEIGHTKEY_DATA_DIR", dataDir.c_str());
    std::string launched = dataDir + "\\launched.txt";
    {
        hhk::Config c;
        c.key[0] = 0;
        c.hysteresis = 0.1f;
        c.minAboveMs = 0;
        c.runEnabled = 1;
        c.runOn = hhk::RunOnRaise;
        c.runSkipIfRunning = 0;
        snprintf(c.runPath, sizeof(c.runPath), "cmd.exe");
        snprintf(c.runArgs, sizeof(c.runArgs), "/c echo started>>\"%s\"", launched.c_str());
        std::string ini = hhk::IniPath();
        hhk::SaveIni(ini, c);
        for (const char* k : {"LeftAxis", "RightAxis", "LeftThreshold", "RightThreshold", "ReferenceMode"})
            WritePrivateProfileStringA("Settings", k, nullptr, ini.c_str());
        WritePrivateProfileStringA("Settings", "Hand", "right", ini.c_str());
        WritePrivateProfileStringA("Settings", "Height", "1.0", ini.c_str());
    }

    HMODULE dll = LoadLibraryA(argv[1]);
    if (!dll) { printf("cannot load %s (error %lu)\n", argv[1], GetLastError()); return 2; }
    auto negotiate = (PFN_xrNegotiateLoaderApiLayerInterface)GetProcAddress(dll, "xrNegotiateLoaderApiLayerInterface");
    if (!negotiate) { printf("entry point xrNegotiateLoaderApiLayerInterface not exported\n"); return 2; }

    printf("[negotiation]\n");
    {
        XrNegotiateLoaderInfo li{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(li),
                                 1, XR_CURRENT_LOADER_API_LAYER_VERSION, XR_MAKE_VERSION(1, 0, 0), XR_CURRENT_API_VERSION};
        XrNegotiateApiLayerRequest bad{XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST, XR_API_LAYER_INFO_STRUCT_VERSION, 0};
        Check(XR_FAILED(negotiate(&li, "x", &bad)), "rejects a request struct with a wrong size");
        XrNegotiateLoaderInfo old = li;
        old.maxApiVersion = XR_MAKE_VERSION(1, 0, 0);
        XrNegotiateApiLayerRequest rq{XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST, XR_API_LAYER_INFO_STRUCT_VERSION, sizeof(rq)};
        Check(XR_SUCCEEDED(negotiate(&old, "x", &rq)) && rq.layerApiVersion <= old.maxApiVersion,
              "with a 1.0-only loader, claims no API version newer than 1.0");
    }
    Layer L;
    {
        XrNegotiateLoaderInfo li{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, XR_LOADER_INFO_STRUCT_VERSION, sizeof(li),
                                 1, XR_CURRENT_LOADER_API_LAYER_VERSION, XR_MAKE_VERSION(1, 0, 0), XR_CURRENT_API_VERSION};
        XrNegotiateApiLayerRequest rq{XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST, XR_API_LAYER_INFO_STRUCT_VERSION, sizeof(rq)};
        XrResult r = negotiate(&li, "XR_APILAYER_NOVENDOR_handheightkey", &rq);
        Check(XR_SUCCEEDED(r) && rq.getInstanceProcAddr && rq.createApiLayerInstance, "negotiation succeeds");
        L.gipa = rq.getInstanceProcAddr;
        L.create = rq.createApiLayerInstance;
        if (!L.gipa || !L.create) return 1;
    }

    printf("[xrGetInstanceProcAddr]\n");
    XrInstance inst;
    Check(XR_SUCCEEDED(CreateInstance(L, {}, inst)), "instance created (app enables no extensions)");
    Check(mock::enabledExts.count(XR_EXT_HAND_TRACKING_EXTENSION_NAME) == 1, "layer enabled XR_EXT_hand_tracking on the runtime for itself");
    {
        PFN_xrVoidFunction fn = (PFN_xrVoidFunction)1;
        XrResult r = L.gipa(XR_NULL_HANDLE, "xrCreateSession", &fn);
        Check(r == XR_ERROR_HANDLE_INVALID && fn == nullptr, "XR_NULL_HANDLE + xrCreateSession -> XR_ERROR_HANDLE_INVALID, function = NULL");
        fn = (PFN_xrVoidFunction)1;
        r = L.gipa(XR_NULL_HANDLE, "xrWaitFrame", &fn);
        Check(r == XR_ERROR_HANDLE_INVALID && fn == nullptr, "XR_NULL_HANDLE + xrWaitFrame (hooked) -> XR_ERROR_HANDLE_INVALID");
        fn = (PFN_xrVoidFunction)1;
        r = L.gipa(inst, "xrNoSuchFunction", &fn);
        Check(r == XR_ERROR_FUNCTION_UNSUPPORTED && fn == nullptr, "unknown function -> XR_ERROR_FUNCTION_UNSUPPORTED, function = NULL");
        fn = nullptr;
        r = L.gipa(inst, "xrCreateHandTrackerEXT", &fn);
        Check(r == XR_ERROR_FUNCTION_UNSUPPORTED && fn == nullptr,
              "extension function of an extension the APP did not enable -> XR_ERROR_FUNCTION_UNSUPPORTED");
        fn = nullptr;
        r = L.gipa(inst, "xrLocateHandJointsEXT", &fn);
        Check(r == XR_ERROR_FUNCTION_UNSUPPORTED && fn == nullptr, "... same for xrLocateHandJointsEXT");
        fn = nullptr;
        r = L.gipa(inst, "xrGetInstanceProcAddr", &fn);
        Check(r == XR_SUCCESS && fn == (PFN_xrVoidFunction)L.gipa, "xrGetInstanceProcAddr returns the layer's own");
        fn = nullptr;
        r = L.gipa(inst, "xrGetSystemProperties", &fn);
        Check(r == XR_SUCCESS && fn == (PFN_xrVoidFunction)mock::GetSystemProperties, "not hooked function is passed through unchanged");
    }

    printf("[session lifecycle]\n");
    {
        XrSession s = MakeSession(L, inst);
        Frames(L, inst, s, 5);
        Check(mock::trackersCreated == 2 && mock::spacesCreated == 2,
              "session: layer created 2 hand trackers + 2 spaces (play area + head)");
        Get<PFN_xrDestroySession>(L, inst, "xrDestroySession")(s);
        Check(mock::trackersDestroyed == mock::trackersCreated && mock::spacesDestroyed == mock::spacesCreated,
              "xrDestroySession: all layer-owned handles destroyed");

        // two sessions at once (some runtimes allow it)
        int tc = mock::trackersCreated, sc = mock::spacesCreated;
        XrSession a = MakeSession(L, inst), b = MakeSession(L, inst);
        Frames(L, inst, a, 2);
        Frames(L, inst, b, 2);
        Get<PFN_xrDestroySession>(L, inst, "xrDestroySession")(a);
        Get<PFN_xrDestroySession>(L, inst, "xrDestroySession")(b);
        Check(mock::trackersCreated > tc && mock::trackersDestroyed == mock::trackersCreated &&
                  mock::spacesCreated > sc && mock::spacesDestroyed == mock::spacesCreated,
              "two concurrent sessions: no leaked trackers/spaces");

        // xrDestroyInstance with a live session (allowed: destroys children)
        XrSession live = MakeSession(L, inst);
        Frames(L, inst, live, 1);
        Get<PFN_xrDestroyInstance>(L, inst, "xrDestroyInstance")(inst);
        Check(mock::trackersDestroyed == mock::trackersCreated && mock::spacesDestroyed == mock::spacesCreated,
              "xrDestroyInstance with live session: layer handles cleaned up");
        mock::sessionsAlive = 0;
    }

    printf("[multiple instances]\n");
    {
        XrInstance a, b;
        CreateInstance(L, {}, a);
        XrSession sa = MakeSession(L, a);
        int destroyedBefore = mock::trackersDestroyed;
        CreateInstance(L, {}, b);
        Get<PFN_xrDestroyInstance>(L, b, "xrDestroyInstance")(b);
        Check(mock::trackersDestroyed == destroyedBefore, "destroying instance B leaves instance A's session alone");
        Frames(L, a, sa, 2);
        Get<PFN_xrDestroySession>(L, a, "xrDestroySession")(sa);
        Get<PFN_xrDestroyInstance>(L, a, "xrDestroyInstance")(a);
        Check(mock::trackersDestroyed == mock::trackersCreated, "instance A cleaned up afterwards");
    }

    printf("[app enables hand tracking itself]\n");
    {
        XrInstance i;
        CreateInstance(L, {XR_EXT_HAND_TRACKING_EXTENSION_NAME}, i);
        PFN_xrVoidFunction fn = nullptr;
        XrResult r = L.gipa(i, "xrCreateHandTrackerEXT", &fn);
        Check(r == XR_SUCCESS && fn != nullptr, "app that enabled XR_EXT_hand_tracking gets xrCreateHandTrackerEXT");
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
    }

    printf("[runtime without the extensions]\n");
    {
        mock::runtimeHasHand = false;
        mock::runtimeHasDataSource = false;
        XrInstance i;
        XrResult r = CreateInstance(L, {}, i);
        Check(XR_SUCCEEDED(r) && mock::enabledExts.empty(), "instance still created, with exactly the app's extension list");
        XrSession s = MakeSession(L, i);
        int tc = mock::trackersCreated;
        Frames(L, i, s, 2);
        Check(mock::trackersCreated == tc, "no hand trackers attempted without the extension");
        Get<PFN_xrDestroySession>(L, i, "xrDestroySession")(s);
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
        mock::runtimeHasHand = true;
        mock::runtimeHasDataSource = false;
        r = CreateInstance(L, {}, i);
        Check(XR_SUCCEEDED(r) && mock::enabledExts.count(XR_EXT_HAND_TRACKING_EXTENSION_NAME) &&
                  !mock::enabledExts.count(XR_EXT_HAND_TRACKING_DATA_SOURCE_EXTENSION_NAME),
              "runtime with hand tracking but no data-source extension: falls back cleanly");
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
    }

    // ---------------- reference point and per-hand axes, driven like the companion app does it
    HANDLE shmHandle;
    hhk::Shared* shm = hhk::OpenShared(shmHandle);
    auto status = [&] {
        hhk::LayerStatus st{};
        hhk::SeqRead(&shm->statusSeq, shm->status, st);
        return st;
    };
    auto publish = [&](const hhk::Config& c) { hhk::SeqWrite(&shm->configSeq, shm->config, c); };
    auto approx = [](float a, float b) { return std::fabs(a - b) < 0.002f; };

    printf("[settings of version 1.3 (floor mode) converted]\n");
    {
        hhk::Config conv = hhk::LoadIni(hhk::IniPath());
        Check(conv.axis[0] == hhk::AxisOff && conv.axis[1] == hhk::AxisUp && hhk::IniHasOldKeys(hhk::IniPath()),
              "Hand=right -> left off, right up; old keys detected");
        Check(approx(conv.threshold[1], 0.20f), "absolute Height=1.0 replaced by the starting distance 0.20");
    }
    {
        XrInstance i;
        CreateInstance(L, {}, i);
        XrSession s = MakeSession(L, i);
        mock::SetHands(0.5f);
        Frames(L, i, s, 1);
        hhk::LayerStatus st = status();
        Check(st.axis[0] == hhk::AxisOff && st.axis[1] == hhk::AxisUp, "Hand=right -> left off, right up");
        Check(!st.valid[0] && !st.valid[1], "no reference point yet: no values (nothing measured from the floor)");
        Get<PFN_xrDestroySession>(L, i, "xrDestroySession")(s);
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
    }

    printf("[ParseRefTrigger]\n");
    {
        hhk::RefTrigger t;
        Check(hhk::ParseRefTrigger("", t) && t.none, "empty = no button");
        Check(hhk::ParseRefTrigger("LCTRL+F9", t) && !t.joystick && t.keys.size() == 2, "LCTRL+F9 = keyboard combo");
        Check(hhk::ParseRefTrigger("joy2 button5", t) && t.joystick && t.joyId == 1 && t.button == 4,
              "joy2 button5 = joystick 2, button 5");
        Check(!hhk::ParseRefTrigger("JOY17 BUTTON1", t) && !hhk::ParseRefTrigger("JOY1 BUTTON33", t) &&
                  !hhk::ParseRefTrigger("F9+", t) && !hhk::ParseRefTrigger("BLAH", t),
              "invalid texts rejected");

        hhk::RefTriggerPoller p;
        auto e1 = p.Step(true, 10000);
        auto e2 = p.Step(true, 10999);
        auto e3 = p.Step(true, 11000);
        auto e4 = p.Step(true, 15000);
        Check(e1.pressed && !e1.longPress && !e2.pressed && !e2.longPress, "button down: one press event, no long press yet");
        Check(e3.longPress && !e4.longPress, "held 1 s: exactly one long-press event, none while held longer");
        p.Step(false, 15100);
        auto e5 = p.Step(true, 16000);
        auto e6 = p.Step(false, 16500);
        Check(e5.pressed && !e6.longPress && !p.Step(false, 18000).longPress, "short press: no long-press event");
    }

    printf("[reference point]\n");
    {
        hhk::Config c = hhk::LoadIni(hhk::IniPath());
        c.runEnabled = 0;
        c.axis[0] = hhk::AxisUp;
        c.threshold[0] = 0.20f;
        c.axis[1] = hhk::AxisForward;
        c.threshold[1] = 0.30f;
        c.hysteresis = 0.05f;
        XrInstance i;
        CreateInstance(L, {}, i);
        XrSession s = MakeSession(L, i);
        publish(c);
        mock::handPos[0] = {-0.3f, 1.0f, -0.3f};
        mock::handPos[1] = {0.3f, 1.0f, -0.3f};
        Frames(L, i, s, 2);
        hhk::LayerStatus st = status();
        Check(!st.valid[0] && !st.valid[1] && !st.refSet[0],
              "no reference point yet: no values, nothing can trigger");

        mock::headQ = {0.0f, 0.70710678f, 0.0f, 0.70710678f};  // head turned 90 deg left: forward = -X
        InterlockedIncrement(&shm->setRefCmd);
        Frames(L, i, s, 2);
        st = status();
        Check(st.refSet[0] && st.refSet[1] && st.refCaptures == 1 && st.refTime != 0,
              "set by command from the app: both hands captured");
        Check(st.valid[0] && approx(st.value[0], 0.0f) && st.valid[1] && approx(st.value[1], 0.0f),
              "right after setting: both values 0");
        std::string refFile = dataDir + "\\reference.ini";
        for (int n = 0; n < 40 && GetFileAttributesA(refFile.c_str()) == INVALID_FILE_ATTRIBUTES; ++n) Sleep(50);
        Check(GetFileAttributesA(refFile.c_str()) != INVALID_FILE_ATTRIBUTES, "reference point saved to reference.ini");

        mock::handPos[1].z = -0.7f;  // 40 cm along -Z, which is now sideways
        Frames(L, i, s, 2);
        st = status();
        Check(approx(st.value[1], 0.0f) && !st.triggered, "forward follows the head direction: moving along -Z = 0");
        mock::handPos[1] = {0.05f, 1.0f, -0.3f};  // 25 cm along -X = forward
        Frames(L, i, s, 2);
        st = status();
        Check(approx(st.value[1], 0.25f) && !st.triggered, "right 25 cm forward (threshold 30): not triggered");
        mock::handPos[1].x = -0.05f;  // 35 cm forward
        Frames(L, i, s, 2);
        Check(status().triggered, "right 35 cm forward: triggered");
        mock::handPos[1].x = 0.3f;
        Frames(L, i, s, 2);
        Check(!status().triggered, "right back at the reference: released");

        mock::handPos[0].y = 1.25f;  // left 25 cm above its reference (threshold 20)
        Frames(L, i, s, 2);
        Check(status().triggered, "left 25 cm up: triggered (independent of the right hand)");
        mock::handPos[0].y = 1.17f;
        Frames(L, i, s, 2);
        Check(status().triggered, "left down to 17 cm (inside the 5 cm hysteresis): still triggered");
        mock::handPos[0].y = 1.10f;
        Frames(L, i, s, 2);
        Check(!status().triggered, "left down to 10 cm: released");

        c.axis[1] = hhk::AxisBack;
        c.threshold[1] = 0.10f;
        publish(c);
        mock::handPos[1].x = 0.45f;  // 15 cm backwards (+X)
        Frames(L, i, s, 2);
        st = status();
        Check(approx(st.value[1], 0.15f) && st.triggered, "axis back: 15 cm backwards (threshold 10) triggers");
        mock::handPos[1].x = 0.3f;
        Frames(L, i, s, 2);

        Get<PFN_xrDestroySession>(L, i, "xrDestroySession")(s);
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
        Sleep(300);  // let the background save finish

        // next game start: the reference comes back from reference.ini
        mock::headQ = {0, 0, 0, 1};
        CreateInstance(L, {}, i);
        s = MakeSession(L, i);
        publish(c);
        mock::handPos[0].y = 1.25f;
        Frames(L, i, s, 2);
        st = status();
        Check(st.refSet[0] && st.refSet[1] && st.refCaptures == 0 && st.triggered,
              "after restart: reference loaded from file, left 25 cm up triggers again");
        mock::handPos[0].y = 1.0f;
        mock::handPos[1].x = 0.05f;  // 25 cm along -X: forward is still the SAVED direction (-X), not the head now
        Frames(L, i, s, 2);
        Check(approx(status().value[1], -0.25f), "saved forward direction is used, not the current head direction");

        InterlockedIncrement(&shm->clearRefCmd);
        Frames(L, i, s, 2);
        st = status();
        Check(!st.refSet[0] && !st.refSet[1] && !st.valid[0] && !st.valid[1], "cleared by command: no values");

        Get<PFN_xrDestroySession>(L, i, "xrDestroySession")(s);
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
        Sleep(300);

        // the reference button for real: F9 pressed via SendInput, read back by the layer
        printf("[reference button F9: short press / held 1 s]\n");
        auto key = [](WORD vk, bool down) {
            INPUT in{};
            in.type = INPUT_KEYBOARD;
            in.ki.wVk = vk;
            in.ki.dwFlags = down ? 0 : KEYEVENTF_KEYUP;
            SendInput(1, &in, sizeof(in));
        };
        auto runFor = [&](XrInstance inst, XrSession ses, int ms) {
            for (ULONGLONG end = GetTickCount64() + ms; GetTickCount64() < end;) {
                Frames(L, inst, ses, 1);
                Sleep(15);
            }
        };
        c.axis[0] = hhk::AxisUp;
        c.threshold[0] = 0.20f;
        c.axis[1] = hhk::AxisOff;
        snprintf(c.key, sizeof(c.key), "F24");
        snprintf(c.refButton, sizeof(c.refButton), "F9");
        c.tapMs = 50;
        CreateInstance(L, {}, i);
        s = MakeSession(L, i);
        publish(c);
        mock::SetHands(1.0f);
        runFor(i, s, 100);
        key(VK_F9, true);
        runFor(i, s, 400);
        key(VK_F9, false);
        runFor(i, s, 200);
        st = status();
        Check(st.refCaptures == 1 && st.keyEvents == 0, "short press: reference set, no key");
        key(VK_F9, true);
        runFor(i, s, 600);
        Check(status().keyEvents == 0, "held 0.6 s: still no key");
        runFor(i, s, 700);
        st = status();
        Check(st.refCaptures == 2 && st.keyEvents == 1, "held 1.3 s: reference set once more and the key sent once");
        runFor(i, s, 1200);
        Check(status().keyEvents == 1, "held 2.5 s: still only one key");
        key(VK_F9, false);
        runFor(i, s, 200);
        Get<PFN_xrDestroySession>(L, i, "xrDestroySession")(s);
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
        Sleep(300);

        printf("[only while the game has the focus]\n");
        auto pump = [] {
            MSG m;
            for (int n = 0; n < 20; ++n) {
                while (PeekMessageA(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageA(&m);
                Sleep(10);
            }
        };
        c.foregroundOnly = 1;
        c.mode = hhk::ModeTap;
        c.tapOnLower = 1;
        c.minAboveMs = 0;
        CreateInstance(L, {}, i);
        s = MakeSession(L, i);
        publish(c);
        mock::SetHands(1.0f);  // at the reference point
        runFor(i, s, 300);
        mock::handPos[0].y = 1.3f;  // left hand 30 cm up (threshold 20)
        runFor(i, s, 200);
        st = status();
        Check(st.triggered && st.keyEvents == 0 && st.suppressed == 1 && !st.foreground,
              "game not in front: gesture recognised, key held back");
        mock::handPos[0].y = 1.0f;
        runFor(i, s, 200);
        st = status();
        Check(!st.triggered && st.keyEvents == 0 && st.suppressed == 2, "the tap on lowering is held back too");
        HWND game = CreateWindowExA(0, "STATIC", "HHK test game", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 0, 0, 240, 120, nullptr,
                                    nullptr, GetModuleHandleA(nullptr), nullptr);
        SetForegroundWindow(game);
        pump();
        runFor(i, s, 300);  // the layer checks the foreground every 200 ms for the status
        mock::handPos[0].y = 1.3f;
        runFor(i, s, 200);
        st = status();
        Check(GetForegroundWindow() == game && st.foreground && st.keyEvents == 1 && st.suppressed == 2,
              "window of the game process in front: key sent");
        mock::handPos[0].y = 1.0f;
        runFor(i, s, 200);
        Check(status().keyEvents == 2, "and the tap on lowering as well");
        c.foregroundOnly = 0;
        publish(c);
        DestroyWindow(game);
        pump();
        Get<PFN_xrDestroySession>(L, i, "xrDestroySession")(s);
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
        Sleep(300);

        // settings for the app-start test below: right hand up, 1.0 m above a reference point at 0
        c = hhk::LoadIni(hhk::IniPath());
        c.axis[0] = hhk::AxisOff;
        c.axis[1] = hhk::AxisUp;
        c.threshold[1] = 1.0f;
        publish(c);
        hhk::ReferencePoint zero;
        zero.space = hhk::SpaceStage;
        zero.set[0] = zero.set[1] = true;
        hhk::SaveReference(hhk::RefPath(), zero);
    }

    printf("[hand gesture -> app start]\n");
    {
        auto countLines = [&]() {
            int n = 0;
            if (FILE* f = fopen(launched.c_str(), "r")) {
                char line[256];
                while (fgets(line, sizeof(line), f)) ++n;
                fclose(f);
            }
            return n;
        };
        auto waitLines = [&](int want) {
            for (int i = 0; i < 100 && countLines() < want; ++i) Sleep(50);
            Sleep(300);  // make sure no extra start follows
            return countLines();
        };
        XrInstance i;
        CreateInstance(L, {}, i);
        XrSession s = MakeSession(L, i);
        mock::SetHands(0.5f);
        Frames(L, i, s, 3);
        Check(waitLines(1) == 0, "hand below the trigger height: nothing started");
        mock::SetHands(1.5f);
        Frames(L, i, s, 3);
        Check(waitLines(1) == 1, "hand raised above 1.0 m: app started exactly once");
        mock::SetHands(0.95f);
        Frames(L, i, s, 3);
        Check(waitLines(2) == 1, "lowered only into the hysteresis band (0.9..1.0): no new start");
        mock::SetHands(0.5f);
        Frames(L, i, s, 3);
        Check(waitLines(2) == 1, "lowered below 0.9 m with RunOn=raise: no start on lowering");
        mock::SetHands(1.5f);
        Frames(L, i, s, 1);
        // Shut everything down while the second start may still be running: the start thread holds
        // its own reference to the DLL, so unloading it here must not crash the process.
        Get<PFN_xrDestroySession>(L, i, "xrDestroySession")(s);
        Get<PFN_xrDestroyInstance>(L, i, "xrDestroyInstance")(i);
        FreeLibrary(dll);
        Check(waitLines(2) == 2, "raised again: second start - and unloading the layer meanwhile did not crash");
        mock::SetHands(0.0f);
    }

    // remove the private settings folder again (best effort)
    UnmapViewOfFile(shm);
    CloseHandle(shmHandle);
    for (const char* f : {"launched.txt", "HandHeightKey.ini", "log.txt", "reference.ini"}) DeleteFileA((dataDir + "\\" + f).c_str());
    RemoveDirectoryA(dataDir.c_str());

    printf("\n%d passed, %d failed\n", g_pass, g_fail);
    return g_fail ? 1 : 0;
}
