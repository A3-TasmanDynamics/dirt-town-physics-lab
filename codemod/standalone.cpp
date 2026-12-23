// Physics Lab without a Mod Loader: this file makes physics_lab.c and lab.cpp run on their own in Dirt Town 0.2.0 build
// 8bc760ee0dcf (the public branch since 2026-12-21), which no Mod Loader supports.
//
// How it gets in: it is XInput1_4.dll beside dirttown.exe. The game's SDL loads that by name when it starts its game
// controllers, so this copy is found first; every XInput call is passed on to the system's XInput1_4.dll. The game's
// other free spots are taken: dxgi.dll there is the dog turntable, winmm.dll the wide mod and version.dll the Mod
// Loader, and this file leaves them alone.
//
// What it gives physics_lab.c and lab.cpp, as the Mod Loader SDK's MLApi table (modloader.h):
//  - the frame: the site's main loop calls ImGui::NewFrame() at one place; that call goes through here, and right
//    after the game's NewFrame the tick (60 a second, by the clock) and the panel run, in the game's Dear ImGui
//    context. The main loop keeps the site in r14 the whole time, so the hook hands it on.
//  - the machine you drive: the site's machine list at site + 0x15760, {data, count, capacity}, empty
//    slots 0, and the number of the one you drive at site + 0x15B5C (offsets from the
//    code, the list's shape read live 2026-12-21: build\re8\live_frame.py).
//  - the diff lock: the step of a mod's machine (rva 0x211F60, once a physics step) works its drive and then moves its
//    wheels with one call; that call goes through WheelsHook, which lets PhysLabWheels (physics_lab.c) join the wheels
//    of the truck you drive before and after it.
//  - its keys and settings: physics_lab.ini beside this DLL; the log: physics_lab.log beside it.
// Every address is checked against the bytes the game has there before anything is changed: on another build (or in
// another program) nothing is patched and the DLL only passes XInput on. The log says which.
//
// Found statically on 8bc760ee0dcf (build\re8\pe8.py; the loader's kit.cpp light-build table shows the same places
// for its builds): the NewFrame call at rva 0x974459 (E8 to 0x1884ED0, the function that Begin()s "Debug##Default"),
// GImGui 0x22BA728 (SetNextWindowSize at 0x1843E90 reads it), the allocator 0x1D25678 (malloc) / 0x1D25670 (free) /
// 0x22BA7A0 (user), both read by CreateContext at 0x18960C0.
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include <share.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "paper.h"

#define HOST_VERSION "0.6.0-beta.2"
#define GAME_ID "8bc760ee0dcf"

// ---- the game's code and data, build 8bc760ee0dcf (offsets from dirttown.exe's base)
#define RVA_FRAME_CALL 0x974459u        // call ImGui::NewFrame in the site's main loop (r14 = the site)
#define RVA_NEWFRAME 0x1884ED0u
#define RVA_WHEELS_CALL 0x212F18u       // call (step the wheels) in the step of a mod's machine (rcx = the machine)
#define RVA_WHEELS 0x3EDB50u
#define RVA_SET_NEXT_SIZE 0x1843E90u    // ImGui::SetNextWindowSize: mov rax, [GImGui]
#define RVA_CREATE_CTX 0x18960CEu       // in ImGui::CreateContext: mov rdx, [alloc user]; ...; call [alloc fn]
#define RVA_GIMGUI 0x22BA728u
#define RVA_ALLOC_FN 0x1D25678u
#define RVA_FREE_FN 0x1D25670u
#define RVA_ALLOC_USER 0x22BA7A0u
#define SITE_MACHINES 0x15760u          // {machine** data, count, capacity}; a slot is 0 when its machine is gone
#define SITE_SEAT 0x15B5Cu              // int: the number of the machine you drive (-1 none)
// three of the main loop's reads of them, to be sure these offsets are this build's
static const struct { uint32_t rva; const char* hex; } kChecks[] = {
    {0x9731AB, "498b9660570100"},       // mov rdx, [r14 + 0x15760]
    {0x974FC4, "4963965c5b0100"},       // movsxd rdx, dword [r14 + 0x15B5C]
    {0x974FF7, "418bbe145c0100"},       // mov edi, [r14 + 0x15C14] (the local player)
};

// Our Dear ImGui must lay out the context exactly as the game's: its CreateContext allocates 0x2D60 bytes (the mov ecx
// in the bytes checked at RVA_CREATE_CTX) and its SetNextWindowSize sets the flags at +0x2058 and the size at +0x207C.
static_assert(sizeof(ImGuiContext) == 0x2D60, "Dear ImGui's context differs from the game's: wrong version or config");
static_assert(offsetof(ImGuiContext, NextWindowData) + offsetof(ImGuiNextWindowData, HasFlags) == 0x2058, "ImGui layout");
static_assert(offsetof(ImGuiContext, NextWindowData) + offsetof(ImGuiNextWindowData, SizeVal) == 0x207C, "ImGui layout");

extern "C" void PhysLabStart(const MLApi* api);   // physics_lab.c
extern "C" void PhysLabWheels(uintptr_t machine, int after);
extern "C" int PhysLabWheelsHooked = 0;

static uint8_t* g_base;                 // dirttown.exe in memory
static char g_dir[MAX_PATH];            // this DLL's folder (the game's folder)
static char g_ini[MAX_PATH];
static FILE* g_log;
static SRWLOCK g_log_lock = SRWLOCK_INIT;
static bool g_on;                       // hooks in and the panel running

// ------------------------------------------------------------------------------------------------------------ log
static void LogV(const char* mod, const char* fmt, va_list ap) {
    AcquireSRWLockExclusive(&g_log_lock);
    if (!g_log) {
        char p[MAX_PATH];
        snprintf(p, sizeof p, "%s\\physics_lab.log", g_dir);
        g_log = _fsopen(p, "w", _SH_DENYWR);
    }
    if (g_log) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        fprintf(g_log, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
        if (mod && strcmp(mod, "physics_lab") != 0) fprintf(g_log, "%s: ", mod);
        vfprintf(g_log, fmt, ap);
        fputc('\n', g_log);
        fflush(g_log);
    }
    ReleaseSRWLockExclusive(&g_log_lock);
}
static void ApiLog(const char* mod, const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(mod, fmt, ap);
    va_end(ap);
}
static void Log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    LogV(nullptr, fmt, ap);
    va_end(ap);
}

// ------------------------------------------------------------------------------------------------------- settings
struct Setting { const char* name; const char* def; const char* note; };
static const Setting kSettings[] = {
    {"panel", "Insert", "show the panel (hidden at the start), then its next page, then hide it"},
    {"tare", "Home", "take the loads standing now as the empty ones"},
    {"record", "End", "start / stop a recording (CSV in physics_lab_telemetry beside the game)"},
    {"panel side", "right", "right or left"},
    {"diff lock", "item", "the diff lock switch: item (the key of the driven item's diff_lock toggle, K on the Volvo FMX; "
                          "set it here too if you rebound it in the game), a key name, or none"},
};

static void WriteDefaultIni() {
    if (GetFileAttributesA(g_ini) != INVALID_FILE_ATTRIBUTES) return;
    FILE* f = fopen(g_ini, "w");
    if (!f) return;
    fprintf(f, "; Physics Lab %s settings. Keys are Dear ImGui key names (Insert, Home, End, F5, PageUp, Keypad5 ...);\n"
               "; none turns one off. Read again within a second of a change while the game runs.\n[physics_lab]\n",
            HOST_VERSION);
    for (const Setting& s : kSettings) fprintf(f, "; %s\n%s=%s\n", s.note, s.name, s.def);
    fclose(f);
}

static const char* DefaultOf(const char* name) {
    for (const Setting& s : kSettings)
        if (!_stricmp(s.name, name)) return s.def;
    return "";
}

static int ApiSetting(const char* mod, const char* name, char* out, int n) {
    (void)mod;
    if (!out || n <= 0) return 0;
    GetPrivateProfileStringA("physics_lab", name, DefaultOf(name), out, (DWORD)n, g_ini);
    // trim spaces and a trailing comment
    char* c = strchr(out, ';');
    if (c) *c = 0;
    int len = (int)strlen(out);
    while (len && (out[len - 1] == ' ' || out[len - 1] == '\t')) out[--len] = 0;
    char* s = out;
    while (*s == ' ' || *s == '\t') s++;
    if (s != out) memmove(out, s, strlen(s) + 1);
    return 1;
}

// ------------------------------------------------------------------------------------------------------------ keys
// A key name from the ini to Dear ImGui's key; ImGuiKey_None for "none", "off" or an unknown name.
static ImGuiKey KeyOf(const char* text) {
    if (!text[0] || !_stricmp(text, "none") || !_stricmp(text, "off")) return ImGuiKey_None;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; k++) {
        const char* kn = ImGui::GetKeyName((ImGuiKey)k);
        if (kn && !_stricmp(kn, text)) return (ImGuiKey)k;
    }
    return ImGuiKey_None;
}

struct Key { const char* name; char text[32]; ImGuiKey key; bool pressed; };
static Key g_keys[] = {{"panel", "", ImGuiKey_None, false}, {"tare", "", ImGuiKey_None, false}, {"record", "", ImGuiKey_None, false},
                       {"diff lock", "", ImGuiKey_None, false}};
static ULONGLONG g_keys_read;
static FILETIME g_ini_time;
static char g_item_key[32];             // the driven item's diff_lock key (physics_lab.c), for "diff lock = item"

static ImGuiKey KeyOfSetting(const Key& k) {
    return !_stricmp(k.text, "item") ? KeyOf(g_item_key) : KeyOf(k.text);
}

static void ReadKeys(bool log) {
    for (Key& k : g_keys) {
        ApiSetting("physics_lab", k.name, k.text, sizeof k.text);
        k.key = KeyOfSetting(k);
        if (log && k.text[0] && _stricmp(k.text, "none") && _stricmp(k.text, "off") && _stricmp(k.text, "item") &&
            k.key == ImGuiKey_None)
            Log("settings: %s = %s is not a key name Dear ImGui knows: off", k.name, k.text);
    }
}

// physics_lab.c, when you get into a machine: the key of its item's diff_lock toggle ("" for none)
extern "C" void PhysLabItemKey(const char* key) {
    snprintf(g_item_key, sizeof g_item_key, "%s", key ? key : "");
    for (Key& k : g_keys)
        if (!_stricmp(k.name, "diff lock")) {
            k.key = KeyOfSetting(k);
            k.pressed = false;
            if (g_item_key[0] && !_stricmp(k.text, "item") && k.key == ImGuiKey_None)
                Log("settings: the item's diff_lock key %s is not a key name Dear ImGui knows: no diff lock key", g_item_key);
        }
}

// once a frame, in the game's ImGui frame: the presses of this frame, kept until the tick asks
static void PollKeys() {
    ULONGLONG now = GetTickCount64();
    if (now - g_keys_read > 1000) {
        g_keys_read = now;
        WIN32_FILE_ATTRIBUTE_DATA a;
        if (GetFileAttributesExA(g_ini, GetFileExInfoStandard, &a) && CompareFileTime(&a.ftLastWriteTime, &g_ini_time)) {
            bool first = !g_ini_time.dwLowDateTime && !g_ini_time.dwHighDateTime;
            g_ini_time = a.ftLastWriteTime;
            ReadKeys(true);
            if (!first)
                Log("settings read again: panel %s, tare %s, record %s, diff lock %s", g_keys[0].text, g_keys[1].text,
                    g_keys[2].text, g_keys[3].text);
        }
    }
    if (ImGui::GetIO().WantTextInput) return;    // typing in the game's chat or a text field
    for (Key& k : g_keys)
        if (k.key != ImGuiKey_None && ImGui::IsKeyPressed(k.key, false)) k.pressed = true;
}

static Key* FindKey(const char* name) {
    for (Key& k : g_keys)
        if (!_stricmp(k.name, name)) return &k;
    return nullptr;
}
static int ApiKeyPressed(const char* mod, const char* name) {
    (void)mod;
    Key* k = FindKey(name);
    if (!k || !k->pressed) return 0;
    k->pressed = false;
    return 1;
}
static int ApiKeyHeld(const char* mod, const char* name) {
    (void)mod;
    Key* k = FindKey(name);
    return k && k->key != ImGuiKey_None && GImGui && ImGui::IsKeyDown(k->key) ? 1 : 0;
}
static int ApiKeyName(const char* mod, const char* name, char* out, int n) {
    (void)mod;
    if (!out || n <= 0) return 0;
    Key* k = FindKey(name);
    snprintf(out, (size_t)n, "%s", k && k->key != ImGuiKey_None ? ImGui::GetKeyName(k->key) : "");
    return out[0] != 0;
}

// ------------------------------------------------------------------------------------------------------- the site
template <class T> static bool At(uintptr_t a, T* v) {
    if (a < 0x10000 || a > 0x7FFFFFFFFFFFull) return false;
    __try {
        *v = *(const T*)a;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static uintptr_t ApiControlled(uintptr_t site) {
    uintptr_t data = 0, count = 0, m = 0;
    int seat = -1;
    if (!site || !At(site + SITE_MACHINES, &data) || !At(site + SITE_MACHINES + 8, &count) || !At(site + SITE_SEAT, &seat))
        return 0;
    if (seat < 0 || !data || count > 4096 || (uint64_t)seat >= count) return 0;
    return At(data + (uint64_t)seat * 8, &m) ? m : 0;
}

extern "C" int PhysLabOnSite(uintptr_t site, uintptr_t m) {     // physics_lab.c: is the machine still in the site's list
    uintptr_t data = 0, count = 0, q = 0;
    if (!m || !site || !At(site + SITE_MACHINES, &data) || !At(site + SITE_MACHINES + 8, &count) || !data || count > 4096)
        return 0;
    for (uint64_t i = 0; i < count; i++)
        if (At(data + i * 8, &q) && q == m) return 1;
    return 0;
}
static int ApiMachineName(uintptr_t m, char* out, int n) {      // the name the loader reads: {text, length} at +8
    if (!out || n <= 0) return 0;
    out[0] = 0;
    const char* p = nullptr;
    uint64_t len = 0;
    if (!m || !At(m + 8, &p) || !At(m + 16, &len) || !p || len == 0 || len > 200) return 0;
    char buf[201];
    __try {
        memcpy(buf, p, (size_t)len);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    buf[len] = 0;
    for (uint64_t i = 0; i < len; i++)
        if ((unsigned char)buf[i] < 32 || (unsigned char)buf[i] > 126) return 0;
    snprintf(out, (size_t)n, "%s", buf);
    return (int)len;
}

static int ApiPlayerPos(uintptr_t site, double xyz[3]) {        // not on this build: lab.cpp uses the wheels instead
    (void)site;
    (void)xyz;
    return 0;
}

// ---------------------------------------------------------------------------------------------------- Dear ImGui
static ImFont *g_fBold, *g_fLabel, *g_fBlack, *g_fMono, *g_fMonoBold;
static bool g_fonts_done;

static float Scale() {                                         // the loader's: 1 at 1080 lines
    float h = ImGui::GetIO().DisplaySize.y;
    if (h <= 0) h = 1080.0f;
    return h < 800 ? 0.8f : h < 1300 ? 1.0f : h < 1700 ? 1.25f : h < 2000 ? 1.5f : 2.0f;
}

// the loader's style for code mods' windows (kit_spawner.cpp, MIT), put on around the panel and taken off after it
static void Style(ImGuiStyle& s, float k) {
    auto r = [k](float v) { return float(int(v * k + 0.5f)); };
    s.WindowRounding = s.ChildRounding = s.FrameRounding = s.GrabRounding = s.PopupRounding = s.ScrollbarRounding = 0;
    s.WindowBorderSize = s.ChildBorderSize = 0;
    s.PopupBorderSize = 1;
    s.WindowPadding = ImVec2(r(26), r(20));
    s.FramePadding = ImVec2(r(9), r(6.5f));
    s.ItemSpacing = ImVec2(r(8), r(6));
    s.ItemInnerSpacing = ImVec2(r(8), r(5));
    s.ScrollbarSize = r(9);
    s.GrabMinSize = r(12);
    s.WindowMinSize = ImVec2(8, 8);
    s.Alpha = 1.0f;
    const ImVec4 ink = ImGui::ColorConvertU32ToFloat4(paper::kInk), none(0, 0, 0, 0);
    auto inkA = [&](float a) { return ImVec4(ink.x, ink.y, ink.z, a); };
    ImVec4* c = s.Colors;
    c[ImGuiCol_Text] = ink;
    c[ImGuiCol_TextDisabled] = ImGui::ColorConvertU32ToFloat4(paper::kMuted);
    c[ImGuiCol_WindowBg] = none;
    c[ImGuiCol_ChildBg] = none;
    c[ImGuiCol_Border] = ink;
    c[ImGuiCol_PopupBg] = ImGui::ColorConvertU32ToFloat4(paper::kPaperTop);
    c[ImGuiCol_ScrollbarBg] = inkA(0.05f);
    c[ImGuiCol_ScrollbarGrab] = inkA(0.30f);
    c[ImGuiCol_ScrollbarGrabHovered] = inkA(0.45f);
    c[ImGuiCol_ScrollbarGrabActive] = inkA(0.60f);
    c[ImGuiCol_NavCursor] = none;
}

static ImGuiContext* GameContext() {
    ImGuiContext* ctx = *(ImGuiContext**)(g_base + RVA_GIMGUI);
    return ctx && ctx->WithinFrameScope ? ctx : nullptr;
}

static void FindFonts() {
    g_fonts_done = true;
    auto find = [](const char* file) -> ImFont* {
        for (ImFont* f : ImGui::GetIO().Fonts->Fonts)
            for (ImFontConfig* c : f->Sources)
                if (c && !_strnicmp(c->Name, file, strlen(file))) return f;
        return nullptr;
    };
    ImFont* def = ImGui::GetFont();
    g_fBold = find("Roboto-Bold");
    g_fLabel = find("Roboto-Regular");
    g_fBlack = find("Roboto-Black");
    g_fMono = find("CourierPrime-Regular");
    g_fMonoBold = find("CourierPrime-Bold");
    char names[400] = "";
    for (ImFont* f : ImGui::GetIO().Fonts->Fonts) {
        size_t l = strlen(names);
        snprintf(names + l, sizeof names - l, "%s%s", l ? ", " : "", f->GetDebugName());
    }
    Log("the game's fonts: %s (bold %s, regular %s, black %s, courier %s)", names, g_fBold ? "yes" : "no",
        g_fLabel ? "yes" : "no", g_fBlack ? "yes" : "no", g_fMono ? "yes" : "no");
    if (!g_fBold) g_fBold = def;
    if (!g_fLabel) g_fLabel = def;
    if (!g_fBlack) g_fBlack = g_fBold;
    if (!g_fMono) g_fMono = g_fLabel;
    if (!g_fMonoBold) g_fMonoBold = g_fMono;
}

static int ApiImGui(MLImGui* out) {
    ImGuiContext* ctx = g_on ? GameContext() : nullptr;
    if (!out || !ctx || !g_fonts_done) return 0;
    out->context = ctx;
    out->alloc = *(void* (**)(size_t, void*))(g_base + RVA_ALLOC_FN);
    out->free = *(void (**)(void*, void*))(g_base + RVA_FREE_FN);
    out->user = *(void**)(g_base + RVA_ALLOC_USER);
    out->font_bold = g_fBold;
    out->font_regular = g_fLabel;
    out->font_black = g_fBlack;
    out->font_mono = g_fMono;
    out->font_mono_bold = g_fMonoBold;
    out->scale = Scale();
    return 1;
}

// ------------------------------------------------------------------------------------------------------- the rest
typedef void (*SiteFn)(uintptr_t site);
static SiteFn g_tick, g_frame;

static int ApiSubscribe(const char* mod, int event, void* fn) {
    (void)mod;
    if (event == ML_TICK) g_tick = (SiteFn)fn;
    else if (event == ML_FRAME) g_frame = (SiteFn)fn;
    else return 0;
    return 1;
}
static int ApiSetSetting(const char*, const char*, const char*) { return 0; }
static void ApiCard(const MLCard*) {}
static void ApiToast(const char*) {}
static void ApiFreeMouse(const char*, int) {}
static float ApiNoticeBottom(void) { return 0; }
static int ApiHookCall(const char*, uint32_t, uint32_t, void*, void**) { return 0; }
static int ApiLuauFunction(const char*, const char*, const char*, int (*)(void*)) { return 0; }   // no Luau here
static int ApiSession(int* p) {
    if (p) *p = 0;
    return 0;
}
static int ApiSimulator(uintptr_t, uintptr_t) { return -1; }

static MLApi g_api;

static void FillApi() {
    g_api.version = 5;
    g_api.loader_version = "standalone " HOST_VERSION;
    g_api.game = g_base;
    g_api.Log = &ApiLog;
    g_api.Subscribe = &ApiSubscribe;
    g_api.KeyHeld = &ApiKeyHeld;
    g_api.KeyPressed = &ApiKeyPressed;
    g_api.KeyName = &ApiKeyName;
    g_api.Setting = &ApiSetting;
    g_api.SetSetting = &ApiSetSetting;
    g_api.Card = &ApiCard;
    g_api.Toast = &ApiToast;
    g_api.FreeMouse = &ApiFreeMouse;
    g_api.ImGui = &ApiImGui;
    g_api.NoticeBottom = &ApiNoticeBottom;
    g_api.Controlled = &ApiControlled;
    g_api.PlayerPos = &ApiPlayerPos;
    g_api.MachineName = &ApiMachineName;
    g_api.HookCall = &ApiHookCall;
    g_api.game_id = GAME_ID;
    g_api.game_version = "0.2.0";
    g_api.steam_branch = "";
    g_api.engine = 1;
    g_api.luau = nullptr;
    g_api.LuauFunction = &ApiLuauFunction;
    g_api.Session = &ApiSession;
    g_api.Simulator = &ApiSimulator;
}

// ------------------------------------------------------------------------------------------------------ the frame
static void (*g_newframe)(void);
static LARGE_INTEGER g_qpf, g_last_tick;
static int g_faults;
static bool g_first_frame = true;

static void GameFrame(uintptr_t site) {
    ImGuiContext* ctx = GameContext();
    if (!ctx) return;
    static bool alloc = false;
    if (!alloc) {
        ImGui::SetAllocatorFunctions(*(ImGuiMemAllocFunc*)(g_base + RVA_ALLOC_FN), *(ImGuiMemFreeFunc*)(g_base + RVA_FREE_FN),
                                     *(void**)(g_base + RVA_ALLOC_USER));
        alloc = true;
    }
    ImGui::SetCurrentContext(ctx);
    if (!g_fonts_done) FindFonts();
    if (g_first_frame) {
        g_first_frame = false;
        uintptr_t count = 0;
        int seat = -1;
        At(site + SITE_MACHINES + 8, &count);
        At(site + SITE_SEAT, &seat);
        Log("first frame on a site (%p): %llu machine slots, you in #%d, display %.0f x %.0f", (void*)site,
            (unsigned long long)count, seat, ImGui::GetIO().DisplaySize.x, ImGui::GetIO().DisplaySize.y);
    }
    PollKeys();
    // the tick: 60 a second by the clock (the game's physics step is 1/60 s), at most 4 to catch up after a stall
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!g_last_tick.QuadPart) g_last_tick = now;
    const LONGLONG step = g_qpf.QuadPart / 60;
    LONGLONG due = step > 0 ? (now.QuadPart - g_last_tick.QuadPart) / step : 0;
    if (due > 4) {
        g_last_tick = now;
        due = 4;
    } else {
        g_last_tick.QuadPart += due * step;
    }
    if (g_tick)
        for (LONGLONG i = 0; i < due; i++) g_tick(site);
    // the panel, in the loader's style for code mods' windows; the game's style back after it
    if (g_frame) {
        ImGuiStyle saved = ImGui::GetStyle();
        Style(ImGui::GetStyle(), Scale());
        g_frame(site);
        ImGui::GetStyle() = saved;
    }
}

// in place of the game's step of a machine's wheels: it, with the diff lock before and after
static void (*g_wheels)(uintptr_t machine, uintptr_t site);
extern "C" void WheelsHook(uintptr_t machine, uintptr_t site) {
    PhysLabWheels(machine, 0);
    g_wheels(machine, site);
    PhysLabWheels(machine, 1);
}

// the game's call of NewFrame comes here (from the stub, rcx = the site): the game's NewFrame, then ours
extern "C" void FrameHook(uintptr_t site) {
    g_newframe();
    if (!g_on) return;
    __try {
        GameFrame(site);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (++g_faults >= 3) {
            g_on = false;
            Log("a fault in the panel for the third time (code 0x%08lX): Physics Lab is off until the game restarts",
                GetExceptionCode());
        } else {
            Log("a fault in the panel (code 0x%08lX), skipped that frame", GetExceptionCode());
        }
    }
}

// ------------------------------------------------------------------------------------------------------ the hooks
static bool BytesAre(uint32_t rva, const char* hex) {
    size_t n = strlen(hex) / 2;
    __try {
        for (size_t i = 0; i < n; i++) {
            if (hex[2 * i] == '.') continue;
            unsigned v;
            if (sscanf(hex + 2 * i, "%2x", &v) != 1 || g_base[rva + i] != (uint8_t)v) return false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}
static uint32_t RipTarget(uint32_t disp_rva, uint32_t next_rva) { return next_rva + *(int32_t*)(g_base + disp_rva); }
static bool CallIs(uint32_t at, uint32_t target) {
    return g_base[at] == 0xE8 && at + 5 + *(int32_t*)(g_base + at + 1) == target;
}

static void* AllocNear(uint8_t* base) {         // a page within 2 GB of the game's code, for the jump stub
    for (uintptr_t a = ((uintptr_t)base + 0x4000000) & ~(uintptr_t)0xFFFF; a < (uintptr_t)base + 0x60000000; a += 0x10000) {
        void* p = VirtualAlloc((void*)a, 0x1000, MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
        if (p) return p;
    }
    return nullptr;
}

static const char* CheckGame() {
    __try {
        if (!CallIs(RVA_FRAME_CALL, RVA_NEWFRAME)) {
            if (g_base[RVA_FRAME_CALL] == 0xE8) return "the NewFrame call goes elsewhere (another mod changed it?)";
            return "no NewFrame call where this build has it";
        }
        if (!BytesAre(RVA_SET_NEXT_SIZE, "488b05........488b09838858200000024889887c200000") ||
            RipTarget(RVA_SET_NEXT_SIZE + 3, RVA_SET_NEXT_SIZE + 7) != RVA_GIMGUI)
            return "the game's Dear ImGui is not where this build has it";
        if (!BytesAre(RVA_CREATE_CTX, "488b15........4889cbb9602d0000ff15........") ||
            RipTarget(RVA_CREATE_CTX + 3, RVA_CREATE_CTX + 7) != RVA_ALLOC_USER ||
            RipTarget(RVA_CREATE_CTX + 17, RVA_CREATE_CTX + 21) != RVA_ALLOC_FN)
            return "the game's Dear ImGui allocator is not where this build has it";
        for (const auto& c : kChecks)
            if (!BytesAre(c.rva, c.hex)) return "the site's machine list is not where this build has it";
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "the game's code could not be read";
    }
    return nullptr;
}

// the 5-byte call at rva `at` to `stub`; false (and nothing changed) if it cannot be
static bool Redirect(uint32_t rva, const uint8_t* stub, const char* what) {
    uint8_t* at = g_base + rva;
    int64_t rel = (int64_t)(stub - (at + 5));
    if (rel != (int32_t)rel) {
        Log("%s: the jump stub is out of reach", what);
        return false;
    }
    DWORD old;
    if (!VirtualProtect(at, 5, PAGE_EXECUTE_READWRITE, &old)) {
        Log("%s: cannot write the game's code (0x%lX)", what, GetLastError());
        return false;
    }
    int32_t r32 = (int32_t)rel;
    memcpy(at + 1, &r32, 4);
    VirtualProtect(at, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 5);
    return true;
}

static bool Hook() {
    uint8_t* stub = (uint8_t*)AllocNear(g_base);
    if (!stub) {
        Log("no memory within 2 GB of the game for the jump stub: off");
        return false;
    }
    memset(stub, 0xCC, 0x1000);
    // mov rcx, r14 ; mov rax, FrameHook ; jmp rax   (the main loop's site is in r14; NewFrame takes nothing)
    uint8_t code[] = {0x4C, 0x89, 0xF1, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    void* fn = (void*)&FrameHook;
    memcpy(code + 5, &fn, 8);
    memcpy(stub, code, sizeof code);
    // mov rax, WheelsHook ; jmp rax   (the machine in rcx and the site in rdx, as the game's own step of the wheels)
    uint8_t wheels[] = {0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xE0};
    void* wh = (void*)&WheelsHook;
    memcpy(wheels + 2, &wh, 8);
    memcpy(stub + 0x40, wheels, sizeof wheels);
    DWORD old;
    VirtualProtect(stub, 0x1000, PAGE_EXECUTE_READ, &old);
    FlushInstructionCache(GetCurrentProcess(), stub, 0x1000);
    g_newframe = (void (*)(void))(g_base + RVA_NEWFRAME);
    g_wheels = (void (*)(uintptr_t, uintptr_t))(g_base + RVA_WHEELS);
    if (!Redirect(RVA_FRAME_CALL, stub, "the panel")) return false;
    // mov rcx, rbx ; mov rdx, rsi ; call: the machine and the site handed on. Without it the panel works, the lock not.
    if (BytesAre(RVA_WHEELS_CALL - 6, "4889d94889f2e8") && CallIs(RVA_WHEELS_CALL, RVA_WHEELS))
        PhysLabWheelsHooked = Redirect(RVA_WHEELS_CALL, stub + 0x40, "the diff lock");
    else
        Log("the diff lock: the step of the wheels is not as this build has it (another mod changed it?), no diff lock");
    return true;
}

static void Start() {
    char exe[MAX_PATH];
    GetModuleFileNameA(nullptr, exe, sizeof exe);
    const char* base = strrchr(exe, '\\');
    base = base ? base + 1 : exe;
    if (_stricmp(base, "dirttown.exe") != 0) return;            // another program: XInput only, no log
    g_base = (uint8_t*)GetModuleHandleW(nullptr);
    QueryPerformanceFrequency(&g_qpf);
    WriteDefaultIni();
    Log("Physics Lab %s (standalone, XInput1_4.dll) for Dirt Town %s; the game at %p", HOST_VERSION, GAME_ID, (void*)g_base);
    const char* why = CheckGame();
    if (why) {
        Log("not game %s (%s): off, XInput passed on only. A Physics Lab for this build is needed.", GAME_ID, why);
        return;
    }
    FillApi();
    ReadKeys(true);
    if (!Hook()) return;
    g_on = true;
    PhysLabStart(&g_api);
    Log("frame hooked (the site's NewFrame call)%s; panel keys: %s show / next page / hide, %s tare, %s record; settings in "
        "physics_lab.ini", PhysLabWheelsHooked ? ", wheels' step joined" : "", g_keys[0].text, g_keys[1].text, g_keys[2].text);
}

// ------------------------------------------------------------------------------------------- XInput, passed on
static HMODULE g_xinput;
static INIT_ONCE g_xinput_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK LoadXInput(PINIT_ONCE, PVOID, PVOID*) {
    wchar_t p[MAX_PATH];
    UINT n = GetSystemDirectoryW(p, MAX_PATH);
    if (n && n < MAX_PATH - 20) {
        wcscat_s(p, L"\\XInput1_4.dll");
        g_xinput = LoadLibraryW(p);
    }
    return TRUE;
}
static FARPROC Sys(const char* name) {
    InitOnceExecuteOnce(&g_xinput_once, LoadXInput, nullptr, nullptr);
    return g_xinput ? GetProcAddress(g_xinput, name) : nullptr;
}
#define SYS(var, name) static FARPROC var; if (!var) var = Sys(name)
#define ORD(n) ((const char*)(uintptr_t)(n))

extern "C" {
DWORD WINAPI XInputGetState(DWORD i, void* s) {
    SYS(p, "XInputGetState");
    return p ? ((DWORD(WINAPI*)(DWORD, void*))p)(i, s) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI XInputSetState(DWORD i, void* v) {
    SYS(p, "XInputSetState");
    return p ? ((DWORD(WINAPI*)(DWORD, void*))p)(i, v) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI XInputGetCapabilities(DWORD i, DWORD f, void* c) {
    SYS(p, "XInputGetCapabilities");
    return p ? ((DWORD(WINAPI*)(DWORD, DWORD, void*))p)(i, f, c) : ERROR_DEVICE_NOT_CONNECTED;
}
void WINAPI XInputEnable(BOOL on) {
    SYS(p, "XInputEnable");
    if (p) ((void(WINAPI*)(BOOL))p)(on);
}
DWORD WINAPI XInputGetAudioDeviceIds(DWORD i, LPWSTR r, UINT* rn, LPWSTR c, UINT* cn) {
    SYS(p, "XInputGetAudioDeviceIds");
    return p ? ((DWORD(WINAPI*)(DWORD, LPWSTR, UINT*, LPWSTR, UINT*))p)(i, r, rn, c, cn) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI XInputGetBatteryInformation(DWORD i, BYTE t, void* b) {
    SYS(p, "XInputGetBatteryInformation");
    return p ? ((DWORD(WINAPI*)(DWORD, BYTE, void*))p)(i, t, b) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI XInputGetKeystroke(DWORD i, DWORD r, void* k) {
    SYS(p, "XInputGetKeystroke");
    return p ? ((DWORD(WINAPI*)(DWORD, DWORD, void*))p)(i, r, k) : ERROR_DEVICE_NOT_CONNECTED;
}
// the unnamed ones SDL asks for by number (100 XInputGetStateEx, 108 XInputGetCapabilitiesEx) and their neighbours
DWORD WINAPI PlXInputGetStateEx(DWORD i, void* s) {
    SYS(p, ORD(100));
    return p ? ((DWORD(WINAPI*)(DWORD, void*))p)(i, s) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI PlXInputWaitForGuideButton(DWORD i, DWORD f, void* l) {
    SYS(p, ORD(101));
    return p ? ((DWORD(WINAPI*)(DWORD, DWORD, void*))p)(i, f, l) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI PlXInputCancelGuideButtonWait(DWORD i) {
    SYS(p, ORD(102));
    return p ? ((DWORD(WINAPI*)(DWORD))p)(i) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI PlXInputPowerOffController(DWORD i) {
    SYS(p, ORD(103));
    return p ? ((DWORD(WINAPI*)(DWORD))p)(i) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI PlXInputGetBaseBusInformation(DWORD i, void* b) {
    SYS(p, ORD(104));
    return p ? ((DWORD(WINAPI*)(DWORD, void*))p)(i, b) : ERROR_DEVICE_NOT_CONNECTED;
}
DWORD WINAPI PlXInputGetCapabilitiesEx(DWORD a, DWORD i, DWORD f, void* c) {
    SYS(p, ORD(108));
    return p ? ((DWORD(WINAPI*)(DWORD, DWORD, DWORD, void*))p)(a, i, f, c) : ERROR_DEVICE_NOT_CONNECTED;
}
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD why, LPVOID reserved) {
    (void)reserved;
    if (why == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(inst);
        DWORD n = GetModuleFileNameA(inst, g_dir, sizeof g_dir);
        while (n && g_dir[n - 1] != '\\' && g_dir[n - 1] != '/') n--;
        g_dir[n ? n - 1 : 0] = 0;
        snprintf(g_ini, sizeof g_ini, "%s\\physics_lab.ini", g_dir);
        Start();
    } else if (why == DLL_PROCESS_DETACH && g_log) {
        fclose(g_log);
        g_log = nullptr;
    }
    return TRUE;
}
