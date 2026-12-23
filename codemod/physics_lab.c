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
//   +0x98 int   the track it carries (-1: a tyre)   +0xA0 int   its drive shaft: the first of the wheels on it (-1: none)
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
#include "difflock.h"

#define MOD "physics_lab"
#define VERSION "0.6.0-beta.2"
#define STRIDE 0x1A0
#define MAXW 24
#define KNOWN_OFF 0xF80              // {data, count, capacity}
#define SCAN_BYTES 0x4000            // how much of a machine is looked through
#define RADII_OFF 0x158              // machine -> each wheel's radius (floats)
#define SLIPV_OFF 0x2F0              // machine -> each wheel's slip in the last step, spin x radius - ground speed (m/s)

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
static void Forget(uintptr_t site);

static void OnTick(uintptr_t site) {
    uintptr_t c = ml->Controlled(site);
    Forget(site);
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
// Physics Lab works the switch itself, from the item of the machine you drive.
// The machine you drive is named "delivered_<item id>" (or "..._<n>" for a second one): its item's file, <id>.toml in a
// mod folder of the game's profile (%APPDATA%\Dirt Town\<profile>\mods\*), the Steam Workshop's (workshop\content\
// 5275590\*, beside the game's folder) or the game's own mods folder, is read once. An item with a [[control]] named
// diff_lock, a toggle, and a [[road_drive]] gets the lock: each press of the control's key (or the ini's "diff lock"
// key) switches it. The game flips the item's own toggle on the same press, so the item's step script can show it. The
// switch is kept for each machine while the game runs and put back each time you get in; a step script that lets the
// toggle go when it starts (the Volvo FMX's) keeps the two in step over a load, when both start off.
//
// The lock is Physics Lab's own (difflock.h): the game's road drive has only its limited_slip, which moves torque to the
// slower wheel and joins nothing. The game steps a machine's wheels in one call each physics step, after its drive has
// set their torque; standalone.cpp calls PhysLabWheels before and after it, which sets the spin and the torque of
// the driven wheels of the machine you drive as joined shafts would. Nothing else of the game is written, and no other
// machine's wheels.
void PhysLabItemKey(const char* key);   // standalone.cpp: the key the "diff lock" setting "item" stands for
extern int PhysLabWheelsHooked;         // standalone.cpp: the wheels' step comes through PhysLabWheels
typedef struct {
    char id[80];
    int has;                         // a diff_lock toggle and a road drive
    char key[24];
} ItemSpec;
static ItemSpec s_cache[32];
static int s_ncache;
static uintptr_t s_m = (uintptr_t)-1; // the machine looked after
static const ItemSpec* s_spec;       // its item, when it has a lock
static int s_on;                     // the switch
static struct { uintptr_t m; int on; char name[64]; } s_mem[32];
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

// 1 when the item file has a diff_lock toggle (its key goes to key) and a road drive.
static int ParseItem(const char* path, char* key, int keyn) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    static char buf[1 << 19];
    size_t n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    enum { OTHER, CONTROL } sec = OTHER;
    int drives = 0, found_ctl = 0;
    char cname[40] = "", ckind[16] = "", ckey[24] = "";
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
                drives++;
                sec = OTHER;
            } else if (!strncmp(line, "[[control]]", 11)) {
                sec = CONTROL;
            } else {
                sec = OTHER;
            }
        } else if (sec != OTHER) {
            char k[40], v[64];
            if (KeyValue(line, k, sizeof k, v, sizeof v)) {
                if (!strcmp(k, "name")) snprintf(cname, sizeof cname, "%s", v);
                else if (!strcmp(k, "kind")) snprintf(ckind, sizeof ckind, "%s", v);
                else if (!strcmp(k, "key")) snprintf(ckey, sizeof ckey, "%s", v);
            }
        }
        line = next;
    }
    if (sec == CONTROL && !strcmp(cname, "diff_lock") && !strcmp(ckind, "toggle")) {
        found_ctl = 1;
        snprintf(key, (size_t)keyn, "%s", ckey);
    }
    return found_ctl && drives;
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
        char key[24];
        if (sp->has || !ParseItem(path, key, sizeof key)) continue;
        sp->has = 1;
        snprintf(sp->key, sizeof sp->key, "%s", key);
        snprintf(first, fn, "%s\\%s\\%s.toml", label, fd.cFileName, id);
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
        ml->Log(MOD, "%s: diff_lock toggle on %s (%s)", name, sp.key[0] ? sp.key : "no key", first);
    ItemSpec* slot = &s_cache[s_ncache < 32 ? s_ncache++ : (int)(GetTickCount64() % 32)];
    *slot = sp;
    return slot;
}

// A machine that has left the site takes its state with it: the game gives its memory to the next one delivered, which
// would else start with the lock of the one before (seen 2026-12-23: a 6x4 removed, an 8x4 in its place came up locked).
int PhysLabOnSite(uintptr_t site, uintptr_t m);   // standalone.cpp: is it in the site's machine list
static void Forget(uintptr_t site) {
    for (int i = 0; i < s_nmem;) {
        char now[64];
        if (PhysLabOnSite(site, s_mem[i].m) && ml->MachineName(s_mem[i].m, now, sizeof now) && !strcmp(now, s_mem[i].name)) i++;
        else s_mem[i] = s_mem[--s_nmem];
    }
}
static int Recall(uintptr_t m) {
    for (int i = 0; i < s_nmem; i++)
        if (s_mem[i].m == m) return s_mem[i].on;
    return 0;
}
static void Remember(uintptr_t m, int on, const char* name) {
    for (int i = 0; i < s_nmem; i++)
        if (s_mem[i].m == m) {
            s_mem[i].on = on;
            return;
        }
    int i = s_nmem < 32 ? s_nmem++ : (int)(GetTickCount64() % 32);
    s_mem[i].m = m;
    s_mem[i].on = on;
    snprintf(s_mem[i].name, sizeof s_mem[i].name, "%s", name);
}

// What the game's step (PhysLabWheels) and the tick (DiffTick) share, under s_lock_lock.
static SRWLOCK s_lock_lock = SRWLOCK_INIT;
static uintptr_t s_lock_m;           // the machine whose wheels are joined (0: none)
static int s_lock_want;              // its switch
static Lock s_lock;
static int s_lock_n = -1;            // how many driven wheels it was given in the last step (-1: no step yet)
static int s_lock_fault;
static struct { float base, wrote; } s_lock_t[LOCK_MAXW];    // each wheel's torque before and after us, last step

static void LockMachine(uintptr_t m, int want) {
    AcquireSRWLockExclusive(&s_lock_lock);
    if (m != s_lock_m) {
        memset(&s_lock, 0, sizeof s_lock);
        memset(s_lock_t, 0, sizeof s_lock_t);
        s_lock_n = -1;
    }
    s_lock_m = m;
    s_lock_want = want;
    ReleaseSRWLockExclusive(&s_lock_lock);
}

static float* FloatsAt(uintptr_t m, int off) { return *(float**)(m + off); }

// The driven wheels of m into w, their records into recs; how many (0: none to join, or not wheels as this build keeps
// them). s_lock.ran is what LockSettle took out of their spin since the game last worked out their slip.
static int DrivenWheels(uintptr_t m, LockWheel* w, unsigned char** recs) {
    uintptr_t first = 0;
    int all = ReadList(m, KNOWN_OFF, &first), n = 0, shaft = -1, fixed = 0;
    const float *radii = FloatsAt(m, RADII_OFF), *slip = FloatsAt(m, SLIPV_OFF);
    for (int i = 0; i < all && radii && slip; i++) {
        unsigned char* r = (unsigned char*)first + i * STRIDE;
        int track = *(int*)(r + 0x98), on = *(int*)(r + 0xA0);
        if (track >= 0 || on < 0 || n >= LOCK_MAXW) continue;
        if (shaft < 0) shaft = on;
        if (on != shaft) continue;
        LockWheel* k = &w[n];
        k->steered = F(r, 0x90) > 0;
        k->inertia = F(r, 0x88);
        k->radius = radii[i];
        k->load = fmaxf(0, F(r, 0xCC));
        k->spin = F(r, 0xB8);
        k->torque = F(r, 0xAC);
        k->ground = (k->spin + s_lock.ran[n]) * k->radius - slip[i];
        if (!(k->inertia > 0 && k->inertia < 1e7f && k->radius > 0.05f && k->radius < 5 && fabsf(k->spin) < 1000 &&
              fabsf(k->torque) < 1e8f && fabsf(k->ground) < 500 && k->load < 1e8f)) return 0;
        fixed += !k->steered;
        recs[n++] = r;
    }
    return fixed >= 2 ? n : 0;
}

static int Joined(void) { return s_lock.state == LOCK_IN || s_lock.state == LOCK_WOUND; }

// Before the game moves the wheels.
static void JoinWheels(uintptr_t m) {
    LockWheel w[LOCK_MAXW];
    unsigned char* r[LOCK_MAXW];
    int n = s_lock_n = DrivenWheels(m, w, r), same = 1;
    if (!n) return;
    for (int k = 0; k < n; k++) same &= w[k].torque == s_lock_t[k].wrote;
    if (same)                            // the drive did not set them again: ours are still in them
        for (int k = 0; k < n; k++) w[k].torque = s_lock_t[k].base;
    for (int k = 0; k < n; k++) s_lock_t[k].base = w[k].torque;
    LockStep(&s_lock, s_lock_want, w, n, 1.0f / 60);
    for (int k = 0; k < n; k++) {
        s_lock_t[k].wrote = w[k].torque;
        if (!Joined()) {
            if (same) *(float*)(r[k] + 0xAC) = w[k].torque;
            continue;
        }
        if (!isfinite(w[k].spin) || !isfinite(w[k].torque)) continue;
        *(float*)(r[k] + 0xAC) = w[k].torque;
        *(float*)(r[k] + 0xB8) = w[k].spin;
    }
}

// After it has: the wheels end the step as they turn, together.
static void SettleWheels(uintptr_t m) {
    LockWheel w[LOCK_MAXW];
    unsigned char* r[LOCK_MAXW];
    if (!Joined()) return;
    int n = DrivenWheels(m, w, r);
    if (!n || n != s_lock_n) return;
    LockSettle(&s_lock, w, n);
    for (int k = 0; k < n; k++)
        if (isfinite(w[k].spin)) *(float*)(r[k] + 0xB8) = w[k].spin;
}

// From standalone.cpp, around the game's step of a machine's wheels (once a physics step, every machine of a mod):
// after = 0 before it, 1 after it.
void PhysLabWheels(uintptr_t m, int after) {
    if (!m || m != s_lock_m) return;     // a stale read costs one step at most
    AcquireSRWLockExclusive(&s_lock_lock);
    if (m == s_lock_m && !s_lock_fault) {
        __try {
            if (after) SettleWheels(m);
            else JoinWheels(m);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            s_lock_fault = 1;
        }
    }
    ReleaseSRWLockExclusive(&s_lock_lock);
}

static const char* WaitText(int why) {
    return why == WAIT_SPEED ? "slow down, it goes in at 40 km/h or less"
         : why == WAIT_SPIN  ? "wheels spinning, let them stop"
         : why == WAIT_LOAD  ? "ease off the throttle"
                             : "going in";
}

static void DiffTick(uintptr_t m, int off, const char* name) {
    static int state, why, told, dead;
    static ULONGLONG since;
    ULONGLONG now = GetTickCount64();
    if (m != s_m) {
        s_m = m;
        s_spec = 0;
        s_on = 0;
        state = LOCK_OUT;
        why = told = dead = 0;
        since = now;
        SetState("");
        const ItemSpec* sp = m && off == KNOWN_OFF && name && name[0] ? ItemFor(name) : 0;
        PhysLabItemKey(sp && sp->has ? sp->key : "");
        if (sp && sp->has && !PhysLabWheelsHooked) {
            ml->Log(MOD, "%s: no diff lock, the game's step of the wheels could not be joined (see the start of this log)", name);
            SetState("Diff lock: not available (physics_lab.log)");
        } else if (sp && sp->has) {
            s_spec = sp;
            s_on = Recall(m);
            SetState("Diff lock off");
            ml->Log(MOD, "%s: diff lock ready, switch %s", name, s_on ? "on, as it was left" : "off");
        }
        LockMachine(s_spec ? m : 0, s_on);
        ml->KeyPressed(MOD, "diff lock");    // a press from before getting in is not this machine's
        return;
    }
    if (!s_spec) return;
    if (ml->KeyPressed(MOD, "diff lock")) {
        s_on = !s_on;
        Remember(m, s_on, name);
        LockMachine(m, s_on);
        ml->Log(MOD, "%s: diff lock switched %s", name, s_on ? "on" : "off");
        since = now;
        told = 0;
    }
    AcquireSRWLockShared(&s_lock_lock);
    int st = s_lock.state, wy = s_lock.why, fast = s_lock.fast, n = s_lock_n, fault = s_lock_fault;
    ReleaseSRWLockShared(&s_lock_lock);
    if (fault || n == 0) {
        if (!dead) {
            dead = 1;
            ml->Log(MOD, "%s: no diff lock: %s", name, fault ? "a fault while joining the wheels, off until the game restarts"
                                                             : "its driven wheels were not found");
            SetState("Diff lock: not available (physics_lab.log)");
        }
        return;
    }
    if (st != state || wy != why) {
        if (st != state) {
            if (st == LOCK_IN) {
                ml->Log(MOD, "%s: diff lock in, %d driven wheels joined", name, n);
                Toast("DIFF LOCK ON");
            } else if (state == LOCK_IN || state == LOCK_WOUND) {
                if (st == LOCK_OUT) Toast("Diff lock off");
                if (st == LOCK_WAIT) Toast("Diff lock out: over 40 km/h");
                if (st != LOCK_WOUND) ml->Log(MOD, "%s: diff lock out%s", name, st == LOCK_WAIT ? " (over 40 km/h)" : "");
            }
            told = st == LOCK_WAIT && (state == LOCK_IN || state == LOCK_WOUND);
        }
        state = st;
        why = wy;
        since = now;
        char t[160];
        if (st == LOCK_IN) snprintf(t, sizeof t, "Diff lock ON: %d driven wheels joined", n);
        else if (st == LOCK_WOUND) snprintf(t, sizeof t, "Diff lock ON: %s", fast ? "over 40 km/h, coming out" : "wound up, roll straight and ease off to let it out");
        else if (st == LOCK_WAIT) snprintf(t, sizeof t, "Diff lock waiting: %s", WaitText(wy));
        else snprintf(t, sizeof t, "Diff lock off");
        SetState(t);
    }
    if (!told && now - since > 500 && ((st == LOCK_WAIT && wy != WAIT_AIR) || (st == LOCK_WOUND && !s_on))) {
        told = 1;                            // half a second on: say what it waits for, once
        if (st == LOCK_WAIT) Toast("Diff lock waiting: %s", WaitText(wy));
        else Toast("Diff lock wound up: roll straight, ease off");
    }
}

// The start, from standalone.cpp.
void PhysLabStart(const MLApi* api) {
    ml = api;
    int tick = ml->Subscribe(MOD, ML_TICK, (void*)&OnTick);
    LabInit(ml);
    ml->Log(MOD, "%s: tick %s, game %s; the diff lock is worked from the key of the driven item's diff_lock toggle", VERSION,
            tick ? "on" : "NOT AVAILABLE", ml->game_id);
}
