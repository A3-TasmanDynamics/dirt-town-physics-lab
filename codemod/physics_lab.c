// Physics Lab: finds the wheels of the machine you drive for the panel (lab.cpp), and works the diff lock of a truck
// whose item has one. standalone.cpp starts it (PhysLabStart) and gives it the game's tick, keys and log.
//
// What the game keeps (0.2.0 build 8bc760ee0dcf, read live 2026-12-21): every machine object holds a list {data, count,
// capacity} of wheel records 0x1A0 bytes each, at machine + 0xF80, the game's own machines and format 2 mods alike.
// Per record:
//   +0x10 Vec3  attach point in the item frame (x left, y up, z forward; a bogie's wheels move with the beam)
//   +0x20 Vec3  suspension direction (item frame)
//   +0x80 float suspension_min       +0x84 suspension_max
//   +0x88 float wheel inertia plus the driveline it is geared to (kg m^2)
//   +0x8C float brake torque of this wheel (Nm)   +0x90 max steer angle (rad)
//   +0xAC float drive torque on this wheel now (Nm)   +0xB0 brake applied (0..1)
//   +0xB4 float steer angle (rad, + = left)   +0xB8 spin (rad/s, + = rolling forward)   +0xBC turned angle (rad)
//   +0xC0 float suspension length (m)   +0xC4 its rate (m/s)   +0xCC suspension force (N)
//   +0xD0 float longitudinal friction impulse of the last step (N s, + = pushes forward)
//   +0xD4 float lateral friction impulse of the last step (N s, + = pushes left)
//   +0xE0 Vec3  ground normal (world)   +0x120 double[3] contact point (world)
// The list is found again by its shape when it is not at that offset, and every read is guarded, so a machine laid out
// another way only gives "no wheel list" in the log: it never takes the game down.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include "modloader.h"

#define MOD "physics_lab"
#define VERSION "0.6.0-beta.1"
#define STRIDE 0x1A0
#define MAXW 24
#define KNOWN_OFF 0xF80              // {data, count, capacity}
#define SCAN_BYTES 0x4000            // how much of a machine is looked through
#define SPEC_SCAN 0x800              // how far into a table it points at the drive's figures are looked for

static const MLApi* ml;
void LabInit(const MLApi* api);                                   // lab.cpp
void LabTick(uintptr_t site, uintptr_t machine, int wheel_off, const char* name);
static uintptr_t g_machine;          // the machine you drive (0: none)
static int g_off = -1;               // where its wheel list is (-1: not looked, -2: none)
static char g_name[64];
static unsigned char g_rec[MAXW * STRIDE];

static float F(const unsigned char* r, int o) { float f; memcpy(&f, r + o, 4); return f; }

static int SafeCopy(void* dst, uintptr_t src, size_t n) {
    if (src < 0x10000) return 0;
    __try {
        memcpy(dst, (const void*)src, n);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static int PlausibleRecord(const unsigned char* r) {
    float px = F(r, 0x10), py = F(r, 0x14), pz = F(r, 0x18);
    float dx = F(r, 0x20), dy = F(r, 0x24), dz = F(r, 0x28);
    float mn = F(r, 0x80), mx = F(r, 0x84), inert = F(r, 0x88), brake = F(r, 0x8C), steer = F(r, 0x90);
    float dl = dx * dx + dy * dy + dz * dz;
    if (!(fabsf(px) < 60 && fabsf(py) < 60 && fabsf(pz) < 60)) return 0;
    if (memcmp(r + 0x18, r + 0x1C, 4) != 0) return 0;          // a Jolt Vec3 keeps z in w too
    if (!(dl > 0.9f && dl < 1.1f)) return 0;
    if (!(mn >= -0.01f && mx >= mn && mx < 5)) return 0;
    if (!(inert > 0 && inert < 1e7f)) return 0;
    if (!(brake >= 0 && brake < 1e8f)) return 0;
    if (!(steer >= 0 && steer < 1.6f)) return 0;
    return 1;
}

// The wheel list at machine + off: its first record and count, or 0.
static int ReadList(uintptr_t m, int off, uintptr_t* first) {
    uintptr_t v[3];
    if (!SafeCopy(v, m + off, sizeof v)) return 0;
    if (!v[0] || (v[0] & 15)) return 0;
    if (v[1] < 1 || v[1] > MAXW || v[2] < v[1] || v[2] > 64) return 0;
    *first = v[0];
    return (int)v[1];
}

static int CopyWheels(uintptr_t m, int off, unsigned char* dst) {
    uintptr_t first;
    int n = ReadList(m, off, &first);
    if (!n || !SafeCopy(dst, first, (size_t)n * STRIDE)) return 0;
    return n;
}

static int ListAt(uintptr_t m, int off) {
    int n = CopyWheels(m, off, g_rec);
    for (int i = 0; i < n; i++)
        if (!PlausibleRecord(g_rec + i * STRIDE)) return 0;
    return n;
}

static int FindList(uintptr_t m) {
    if (ListAt(m, KNOWN_OFF)) return KNOWN_OFF;
    for (int off = 0; off < SCAN_BYTES; off += 8)
        if (off != KNOWN_OFF && ListAt(m, off)) return off;
    return -2;
}

// What Controlled() gives may hold the machine rather than be it: then the machine is one of its first pointers.
static uintptr_t g_via;              // the object Controlled() gave, when the machine was found through it
static int g_via_off;

static uintptr_t ResolveMachine(uintptr_t c, int* off) {
    *off = FindList(c);
    g_via = 0;
    if (*off >= 0) return c;
    uintptr_t q[0x80];
    if (!SafeCopy(q, c, sizeof q)) return c;
    for (int i = 0; i < 0x80; i++) {
        uintptr_t p = q[i];
        if (p < 0x10000 || (p & 7) || p > 0x7FFFFFFFFFFFull) continue;
        if (ListAt(p, KNOWN_OFF)) {
            *off = KNOWN_OFF;
            g_via = c;
            g_via_off = i * 8;
            return p;
        }
    }
    return c;
}

static uintptr_t g_controlled;       // what Controlled() gave last
static void DiffTick(uintptr_t m, int off, const char* name);   // below: the diff lock

static void OnTick(uintptr_t site) {
    uintptr_t c = ml->Controlled(site);
    if (c != g_controlled) {
        g_controlled = c;
        g_off = -1;
        g_name[0] = 0;
        g_machine = 0;
        if (c) {
            if (!ml->MachineName(c, g_name, sizeof g_name)) g_name[0] = 0;
            int off;
            uintptr_t m = ResolveMachine(c, &off);
            uintptr_t vt = 0;
            SafeCopy(&vt, m, sizeof vt);
            uintptr_t base = (uintptr_t)ml->game;
            unsigned long long rva = vt >= base && vt < base + 0x4000000 ? vt - base : 0;
            g_machine = m;
            g_off = off;
            if (g_off >= 0) {
                int n = ListAt(m, g_off);
                if (g_via)
                    ml->Log(MOD, "%s: %d wheels (list at +0x%X); the machine is at +0x%X of what Controlled() gives (%p, "
                            "vtable rva 0x%llX)", g_name, n, g_off, g_via_off, (void*)m, rva);
                else
                    ml->Log(MOD, "%s: %d wheels (list at +0x%X) (machine %p, vtable rva 0x%llX)", g_name, n, g_off, (void*)m,
                            rva);
            } else {
                ml->Log(MOD, "%s: no wheel list (machine %p, vtable rva 0x%llX; looked for 0x%X-byte records at +0..+0x%X and "
                        "one pointer further)", g_name[0] ? g_name : "on foot", (void*)c, rva, STRIDE, SCAN_BYTES);
            }
        }
    }
    if (g_machine && g_off >= 0 && !CopyWheels(g_machine, g_off, g_rec)) {
        ml->Log(MOD, "%s: wheel list gone", g_name);
        g_off = -2;
    }
    LabTick(site, g_machine, g_off, g_name);
    DiffTick(g_machine, g_off, g_name);
}

// ---- the diff lock
static int SafeWrite(uintptr_t dst, const void* src, size_t n) {
    if (dst < 0x10000) return 0;
    __try {
        memcpy((void*)dst, src, n);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static int Near(float a, float b) { return fabsf(a - b) <= 1e-4f * fmaxf(1.0f, fabsf(b)); }

// The pair (ratio, slip or locked) at table + off.
static int PairAt(uintptr_t t, int off, float ratio, float slip, float locked) {
    float v[2];
    if (!SafeCopy(v, t + off, sizeof v)) return 0;
    return Near(v[0], ratio) && (Near(v[1], slip) || Near(v[1], locked));
}

// Where the machine's drive reads its limited_slip: in a table the machine points at, right after differential_ratio.
static uintptr_t FindSlip(uintptr_t m, float ratio, float slip, float locked, int* where) {
    static uintptr_t q[SCAN_BYTES / 8];
    static unsigned char tb[SPEC_SCAN];
    if (!SafeCopy(q, m, sizeof q)) return 0;
    for (int i = 0; i < SCAN_BYTES / 8; i++) {
        uintptr_t p = q[i];
        if (p < 0x10000 || (p & 7) || p > 0x7FFFFFFFFFFFull) continue;
        if (!SafeCopy(tb, p, sizeof tb)) continue;
        for (int o = 0; o + 8 <= SPEC_SCAN; o += 4) {
            float v[2];
            memcpy(v, tb + o, sizeof v);
            if (Near(v[0], ratio) && (Near(v[1], slip) || Near(v[1], locked))) {
                *where = i * 8;
                return p + o + 4;
            }
        }
    }
    return 0;
}

// Physics Lab works the switch itself, from the item of the machine you drive.
// The machine you drive is named "delivered_<item id>" (or "..._<n>" for a second one): its item's file, <id>.toml in a
// mod folder of the game's profile (%APPDATA%\Dirt Town\<profile>\mods\*), the Steam Workshop's (workshop\content\
// 5275590\*, beside the game's folder) or the game's own mods folder, is read once. An item with a [[control]] named
// diff_lock, a toggle, and a [[road_drive]] with differential_ratio and limited_slip gets the lock: the drive table is
// found by that pair (FindSlip), and each press of the control's key (or the ini's "diff lock" key)
// swaps the drive's limited_slip between the item's own and LOCKED_SLIP. The game flips the item's own toggle on the
// same press, so the item's step script can show it. The state is kept for each machine while the game runs and put
// back each time you get in; a step script that lets the toggle go when it starts (the Volvo FMX's) keeps the two in
// step over a load, when both start off.
void PhysLabItemKey(const char* key);   // standalone.cpp: the key the "diff lock" setting "item" stands for
#define LOCKED_SLIP 1.05f
#define MAXPAIR 3
typedef struct {
    char id[80];
    int has;                         // a diff_lock toggle and a road drive with both figures
    int npair;
    float ratio[MAXPAIR], slip[MAXPAIR];  // one pair a file found (the profile's copy and the Workshop's may differ)
    char key[24];
} ItemSpec;
static ItemSpec s_cache[32];
static int s_ncache;
static uintptr_t s_m = (uintptr_t)-1; // the machine looked after
static const ItemSpec* s_spec;       // its item, when the lock is ready
static uintptr_t s_addr;             // its drive's limited_slip
static float s_ratio, s_slip;        // the pair found there
static int s_on;
static struct { uintptr_t m; int on; } s_mem[32];
static int s_nmem;
static SRWLOCK s_ui_lock = SRWLOCK_INIT;
static char s_toast[160], s_state[160];
static ULONGLONG s_toast_t;

static void Toast(const char* fmt, ...) {
    char t[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(t, sizeof t, fmt, ap);
    va_end(ap);
    AcquireSRWLockExclusive(&s_ui_lock);
    snprintf(s_toast, sizeof s_toast, "%s", t);
    s_toast_t = GetTickCount64();
    ReleaseSRWLockExclusive(&s_ui_lock);
}

static void SetState(const char* t) {
    AcquireSRWLockExclusive(&s_ui_lock);
    snprintf(s_state, sizeof s_state, "%s", t);
    ReleaseSRWLockExclusive(&s_ui_lock);
}

// for lab.cpp: the toast of the last switch (1 while one is under 4 s old) and the state line for the panel
int PhysLabDiffToast(char* out, int n, double* age) {
    AcquireSRWLockShared(&s_ui_lock);
    double a = s_toast_t ? (double)(GetTickCount64() - s_toast_t) / 1000.0 : 1e9;
    int show = s_toast[0] && a < 4.0;
    if (show) snprintf(out, (size_t)n, "%s", s_toast);
    ReleaseSRWLockShared(&s_ui_lock);
    *age = a;
    return show;
}
int PhysLabDiffState(char* out, int n) {
    AcquireSRWLockShared(&s_ui_lock);
    snprintf(out, (size_t)n, "%s", s_state);
    ReleaseSRWLockShared(&s_ui_lock);
    return out[0] != 0;
}

// "key = value" on a line: the value as text (quotes taken off) in val; 0 if the line is no such pair
static int KeyValue(const char* line, char* key, int kn, char* val, int vn) {
    const char* p = line;
    int i = 0;
    while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p >= '0' && *p <= '9') || *p == '_') {
        if (i < kn - 1) key[i++] = *p;
        p++;
    }
    key[i] = 0;
    if (!i) return 0;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '=') return 0;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    i = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && i < vn - 1) val[i++] = *p++;
    } else {
        while (*p && *p != '#' && *p != '\r' && *p != '\n' && i < vn - 1) val[i++] = *p++;
        while (i && (val[i - 1] == ' ' || val[i - 1] == '\t')) i--;
    }
    val[i] = 0;
    return 1;
}

// The figures the lock needs from an item file: 1 when it has them all.
static int ParseItem(const char* path, float* ratio, float* slip, char* key, int keyn) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    static char buf[1 << 19];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    enum { OTHER, DRIVE, CONTROL } sec = OTHER;
    int drives = 0, found_ctl = 0;
    char cname[40] = "", ckind[16] = "", ckey[24] = "";
    float r = 0, sl = 0;
    key[0] = 0;
    for (char* line = buf; line && *line;) {
        char* next = strchr(line, '\n');
        if (next) *next++ = 0;
        while (*line == ' ' || *line == '\t') line++;
        if (line[0] == '[') {
            if (sec == CONTROL && !strcmp(cname, "diff_lock") && !strcmp(ckind, "toggle")) {
                found_ctl = 1;
                snprintf(key, (size_t)keyn, "%s", ckey);
            }
            cname[0] = ckind[0] = ckey[0] = 0;
            if (!strncmp(line, "[[road_drive]]", 14)) {
                sec = drives++ ? OTHER : DRIVE;
            } else if (!strncmp(line, "[[control]]", 11)) {
                sec = CONTROL;
            } else {
                sec = OTHER;
            }
        } else if (sec != OTHER) {
            char k[40], v[64];
            if (KeyValue(line, k, sizeof k, v, sizeof v)) {
                if (sec == DRIVE && !strcmp(k, "differential_ratio")) r = (float)atof(v);
                else if (sec == DRIVE && !strcmp(k, "limited_slip")) sl = (float)atof(v);
                else if (sec == CONTROL && !strcmp(k, "name")) snprintf(cname, sizeof cname, "%s", v);
                else if (sec == CONTROL && !strcmp(k, "kind")) snprintf(ckind, sizeof ckind, "%s", v);
                else if (sec == CONTROL && !strcmp(k, "key")) snprintf(ckey, sizeof ckey, "%s", v);
            }
        }
        line = next;
    }
    if (sec == CONTROL && !strcmp(cname, "diff_lock") && !strcmp(ckind, "toggle")) {
        found_ctl = 1;
        snprintf(key, (size_t)keyn, "%s", ckey);
    }
    *ratio = r;
    *slip = sl;
    return found_ctl && r > 0 && sl >= 1.0f && sl <= 10.0f;
}

// <id>.toml in each folder under root (root\*\<id>.toml), read into the spec. The first one found is named in `first`
// as "<label>\<folder>\<id>.toml": the log never holds a full path (it has the Windows user and the Steam account
// in it), since players post their logs.
static void ScanFolders(const char* root, const char* label, const char* id, ItemSpec* sp, char* first, size_t fn) {
    char pat[MAX_PATH];
    snprintf(pat, sizeof pat, "%s\\*", root);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
        char path[MAX_PATH];
        snprintf(path, sizeof path, "%s\\%s\\%s.toml", root, fd.cFileName, id);
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) continue;
        float r, sl;
        char key[24];
        if (!ParseItem(path, &r, &sl, key, sizeof key)) continue;
        if (!sp->has) {
            sp->has = 1;
            snprintf(sp->key, sizeof sp->key, "%s", key);
            snprintf(first, fn, "%s\\%s\\%s.toml", label, fd.cFileName, id);
        }
        int dup = 0;
        for (int i = 0; i < sp->npair; i++) dup |= Near(sp->ratio[i], r) && Near(sp->slip[i], sl);
        if (!dup && sp->npair < MAXPAIR) {
            sp->ratio[sp->npair] = r;
            sp->slip[sp->npair] = sl;
            sp->npair++;
        }
    } while (FindNextFileA(h, &fd));
    FindClose(h);
}

static void LookUp(const char* id, ItemSpec* sp, char* first, size_t fn) {
    char root[MAX_PATH], app[MAX_PATH];
    if (GetEnvironmentVariableA("APPDATA", app, sizeof app)) {      // the game's profiles: Dirt Town\<profile>\mods
        char pat[MAX_PATH];
        snprintf(pat, sizeof pat, "%s\\Dirt Town\\*", app);
        WIN32_FIND_DATAA fd;
        HANDLE h = FindFirstFileA(pat, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
                snprintf(root, sizeof root, "%s\\Dirt Town\\%s\\mods", app, fd.cFileName);
                ScanFolders(root, "profile mods", id, sp, first, fn);
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
    char dir[MAX_PATH];                                             // this DLL's folder, the game's
    HMODULE self = 0;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&LookUp, &self);
    DWORD n = GetModuleFileNameA(self, dir, sizeof dir);
    while (n && dir[n - 1] != '\\' && dir[n - 1] != '/') n--;
    dir[n ? n - 1 : 0] = 0;
    snprintf(root, sizeof root, "%s\\..\\..\\workshop\\content\\5275590", dir);
    ScanFolders(root, "Workshop", id, sp, first, fn);
    snprintf(root, sizeof root, "%s\\mods", dir);
    ScanFolders(root, "game mods", id, sp, first, fn);
}

// The item of a machine by its name, read once and kept.
static const ItemSpec* ItemFor(const char* name) {
    char ids[2][80];
    int nid = 0;
    const char* a = !strncmp(name, "delivered_", 10) ? name + 10 : name;
    snprintf(ids[nid++], sizeof ids[0], "%s", a);
    const char* us = strrchr(a, '_');
    if (us && us[1]) {
        const char* d = us + 1;
        while (*d >= '0' && *d <= '9') d++;
        if (!*d && us > a) snprintf(ids[nid++], sizeof ids[0], "%.*s", (int)(us - a), a);
    }
    for (int i = 0; i < s_ncache; i++)
        if (!strcmp(s_cache[i].id, ids[0])) return &s_cache[i];
    ItemSpec sp;
    memset(&sp, 0, sizeof sp);
    snprintf(sp.id, sizeof sp.id, "%s", ids[0]);
    char first[MAX_PATH] = "";
    for (int i = 0; i < nid && !sp.has; i++) LookUp(ids[i], &sp, first, sizeof first);
    if (sp.has)
        ml->Log(MOD, "%s: diff_lock toggle on %s, differential_ratio %.3g, limited_slip %.3g (%s%s)", name,
                sp.key[0] ? sp.key : "no key", sp.ratio[0], sp.slip[0], first, sp.npair > 1 ? ", and other copies" : "");
    ItemSpec* slot = &s_cache[s_ncache < 32 ? s_ncache++ : (int)(GetTickCount64() % 32)];
    *slot = sp;
    return slot;
}

static int Recall(uintptr_t m) {
    for (int i = 0; i < s_nmem; i++)
        if (s_mem[i].m == m) return s_mem[i].on;
    return 0;
}
static void Remember(uintptr_t m, int on) {
    for (int i = 0; i < s_nmem; i++)
        if (s_mem[i].m == m) {
            s_mem[i].on = on;
            return;
        }
    int i = s_nmem < 32 ? s_nmem++ : (int)(GetTickCount64() % 32);
    s_mem[i].m = m;
    s_mem[i].on = on;
}

static int FindDrive(uintptr_t m, const ItemSpec* sp, int* where) {
    for (int i = 0; i < sp->npair; i++) {
        uintptr_t a = FindSlip(m, sp->ratio[i], sp->slip[i], LOCKED_SLIP, where);
        if (a) {
            s_addr = a;
            s_ratio = sp->ratio[i];
            s_slip = sp->slip[i];
            return 1;
        }
    }
    s_addr = 0;
    return 0;
}

// the drive's limited_slip to the state's; 1 if it holds it
static int PutSlip(const char* name) {
    float v = s_on ? LOCKED_SLIP : s_slip, was = 0;
    SafeCopy(&was, s_addr, sizeof was);
    if (!Near(was, v) && !SafeWrite(s_addr, &v, sizeof v)) return 0;
    if (!Near(was, v)) ml->Log(MOD, "%s: limited_slip %.3g -> %.3g (diff lock %s)", name, was, v, s_on ? "on" : "off");
    char st[160];
    snprintf(st, sizeof st, "Diff lock %s: limited_slip %.2f", s_on ? "ON" : "off", v);
    SetState(st);
    return 1;
}

static void DiffTick(uintptr_t m, int off, const char* name) {
    if (m != s_m) {
        s_m = m;
        s_spec = 0;
        s_addr = 0;
        s_on = 0;
        SetState("");
        const ItemSpec* sp = m && off >= 0 && name && name[0] ? ItemFor(name) : 0;
        PhysLabItemKey(sp && sp->has ? sp->key : "");
        if (sp && sp->has) {
            int where = -1;
            if (FindDrive(m, sp, &where)) {
                s_spec = sp;
                s_on = Recall(m);
                PutSlip(name);
                ml->Log(MOD, "%s: diff lock ready (limited_slip through machine +0x%X), %s", name, where,
                        s_on ? "on, as it was left" : "off");
            } else {
                ml->Log(MOD, "%s: its item has a diff_lock toggle, but no drive table with differential_ratio %.3g and "
                        "limited_slip %.3g was found through the machine", name, sp->ratio[0], sp->slip[0]);
                SetState("Diff lock: this build's drive table not found (physics_lab.log)");
            }
        }
        ml->KeyPressed(MOD, "diff lock");    // a press from before getting in is not this machine's
        return;
    }
    if (!ml->KeyPressed(MOD, "diff lock") || !s_spec) return;
    if (!PairAt(s_addr - 4, 0, s_ratio, s_slip, LOCKED_SLIP)) {   // the table moved: look again
        int where = -1;
        if (!FindDrive(m, s_spec, &where)) {
            ml->Log(MOD, "%s: the drive table is gone", name);
            Toast("Diff lock: the drive table is gone");
            SetState("Diff lock: the drive table is gone");
            s_spec = 0;
            return;
        }
    }
    s_on = !s_on;
    Remember(m, s_on);
    if (PutSlip(name))
        Toast(s_on ? "DIFF LOCK ON" : "Diff lock off");
    else
        Toast("Diff lock: the drive table could not be written");
}

// The start, from standalone.cpp.
void PhysLabStart(const MLApi* api) {
    ml = api;
    int tick = ml->Subscribe(MOD, ML_TICK, (void*)&OnTick);
    LabInit(ml);
    ml->Log(MOD, "%s: tick %s, game %s; the diff lock is worked from the key of the driven item's diff_lock toggle", VERSION,
            tick ? "on" : "NOT AVAILABLE", ml->game_id);
}
