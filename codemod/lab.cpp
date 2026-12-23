// Physics Lab's own panel: whatever machine you drive, read from the game itself, drawn with the game's Dear ImGui on
// every frame (standalone.cpp calls it). Nothing here comes from a vehicle's files, so it is the same for the game's own machines,
// mods, wheeled, tracked or articulated ones.
//
// What it reads (game 0.2.0, 8bc760ee0dcf):
//  - the wheel list {data, count, capacity} at machine + 0xF80 (physics_lab.c finds it; the field layout is described
//    there). Every wheeled class seen keeps one: truck, hooklift, feeder, walker and the format 2 machines.
//  - the machine's Jolt bodies (Jolt 5.6, double precision): Body +0x00 centre of mass (double[4], w = z), +0x20
//    rotation, +0x58 MotionProperties*, +0x60 user data, +0x80 BodyID, +0x88 motion type (2 dynamic);
//    MotionProperties +0x00 linear and +0x10 angular velocity, +0x20 inverse inertia, +0x58 inverse mass.
//    The body list (PhysicsSystem + 0x10: Jolt's Array<Body*> = size, capacity, elements; a BodyID's low 23 bits are
//    its slot) is looked for from the site, then the machine's bodies by user data or by the BodyIDs it holds.
// Every read is guarded; what cannot be found shows as "-" and a log line, never a fault in the game.
#define WIN32_LEAN_AND_MEAN
#define _CRT_SECURE_NO_WARNINGS
#include <windows.h>
#include "paper.h"
#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#define MOD "physics_lab"
#define STRIDE 0x1A0
#define MAXW 24
#define MAXB 12
#define G 9.81
#define TELEMETRY_DIR "physics_lab_telemetry"   // beside the DLL, in the game's folder

extern "C" void LabInit(const MLApi* api);
extern "C" void LabTick(uintptr_t site, uintptr_t machine, int wheel_off, const char* name);

static const MLApi* ml;

// ------------------------------------------------------------------------------------------------- guarded reads
static int Rd(void* dst, uintptr_t src, size_t n) {
    if (src < 0x10000 || src > 0x7FFFFFFFFFFFull) return 0;
    __try {
        memcpy(dst, (const void*)src, n);
        return 1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Committed, readable and no guard page (guard pages belong to thread stacks: touching one would break that stack).
static int Readable(uintptr_t p, size_t n) {
    if (p < 0x10000 || p > 0x7FFFFFFFFFFFull) return 0;
    MEMORY_BASIC_INFORMATION mbi;
    uintptr_t end = p + n;
    while (p < end) {
        if (!VirtualQuery((void*)p, &mbi, sizeof mbi)) return 0;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) || !(mbi.Protect & 0xEE)) return 0;
        p = (uintptr_t)mbi.BaseAddress + mbi.RegionSize;
    }
    return 1;
}

static float F4(const unsigned char* r, int o) { float f; memcpy(&f, r + o, 4); return f; }
static double D8(const unsigned char* r, int o) { double d; memcpy(&d, r + o, 8); return d; }
static uintptr_t U8(const unsigned char* r, int o) { uintptr_t u; memcpy(&u, r + o, 8); return u; }

// --------------------------------------------------------------------------------------------------------- vectors
struct V3 {
    double x, y, z;
};
static V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static V3 operator*(V3 a, double s) { return {a.x * s, a.y * s, a.z * s}; }
static double Dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static V3 Cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
static double Len(V3 a) { return sqrt(Dot(a, a)); }
static V3 Norm(V3 a) {
    double l = Len(a);
    return l > 1e-9 ? a * (1.0 / l) : V3{0, 0, 0};
}
static V3 QRot(const float q[4], V3 v) {     // Jolt Quat: x, y, z, w
    double x = q[0], y = q[1], z = q[2], w = q[3];
    double tx = 2 * (y * v.z - z * v.y), ty = 2 * (z * v.x - x * v.z), tz = 2 * (x * v.y - y * v.x);
    return {v.x + w * tx + y * tz - z * ty, v.y + w * ty + z * tx - x * tz, v.z + w * tz + x * ty - y * tx};
}
static double Ema(double prev, double now, double tau) { return prev + (now - prev) * (1.0 - exp(-(1.0 / 60.0) / tau)); }
static V3 EmaV(V3 p, V3 n, double tau) { return {Ema(p.x, n.x, tau), Ema(p.y, n.y, tau), Ema(p.z, n.z, tau)}; }
static double Deg(double r) { return r * 57.29577951308232; }

// ------------------------------------------------------------------------------------------------------ Jolt bodies
struct JBody {
    uintptr_t a, user;
    uint32_t id;
    int motion;
    V3 pos, v, w, inertia;
    float q[4];
    double mass;
};

static int ReadJBody(uintptr_t a, JBody* o) {
    unsigned char b[0xA0];
    if (a & 15 || !Rd(b, a, sizeof b)) return 0;
    double d[4];
    memcpy(d, b, 32);
    for (int i = 0; i < 3; i++)
        if (!std::isfinite(d[i]) || fabs(d[i]) > 1e6) return 0;
    if (d[3] != d[2]) return 0;
    float q[4];
    memcpy(q, b + 0x20, 16);
    double qn = (double)q[0] * q[0] + (double)q[1] * q[1] + (double)q[2] * q[2] + (double)q[3] * q[3];
    if (!(fabs(qn - 1) < 1e-3)) return 0;
    for (int i = 0; i < 3; i++) {
        float lo = F4(b, 0x30 + 4 * i), hi = F4(b, 0x40 + 4 * i);
        if (!std::isfinite(lo) || !std::isfinite(hi) || lo > hi) return 0;
    }
    int motion = b[0x88];
    if (motion > 2 || U8(b, 0x50) < 0x10000) return 0;
    o->a = a;
    o->pos = {d[0], d[1], d[2]};
    memcpy(o->q, q, sizeof q);
    o->user = U8(b, 0x60);
    memcpy(&o->id, b + 0x80, 4);
    o->motion = motion;
    o->mass = 0;
    o->v = o->w = o->inertia = {0, 0, 0};
    if (motion == 2) {
        unsigned char mp[0x60];
        if (!Rd(mp, U8(b, 0x58), sizeof mp)) return 0;
        float inv = F4(mp, 0x58);
        if (!(inv > 1e-8f && inv < 10.0f)) return 0;
        o->mass = 1.0 / inv;
        o->v = {F4(mp, 0), F4(mp, 4), F4(mp, 8)};
        o->w = {F4(mp, 0x10), F4(mp, 0x14), F4(mp, 0x18)};
        float ii[3] = {F4(mp, 0x20), F4(mp, 0x24), F4(mp, 0x28)};
        o->inertia = {ii[0] > 0 ? 1.0 / ii[0] : 0, ii[1] > 0 ? 1.0 / ii[1] : 0, ii[2] > 0 ? 1.0 / ii[2] : 0};
    }
    return 1;
}

static uintptr_t g_elems;             // the body list (0: not found)
static uint64_t g_bsize;
static char g_blist_how[96] = "not looked for";

static int BodyById(uint32_t id, JBody* o) {
    uint64_t idx = id & 0x7FFFFF;
    if (!g_elems || idx >= g_bsize) return 0;
    uintptr_t p;
    if (!Rd(&p, g_elems + idx * 8, 8) || (p & 1)) return 0;
    return ReadJBody(p, o) && o->id == id;
}

// A Jolt Array<Body*>: size, capacity, elements, where slot i holds the body whose BodyID index is i.
static int IsBodyArray(uint64_t size, uint64_t cap, uintptr_t elems) {
    if (size < 8 || size > cap || cap > 4000000 || (elems & 7) || !Readable(elems, (size_t)size * 8)) return 0;
    int good = 0;
    uint64_t step = size / 48 ? size / 48 : 1;
    for (uint64_t i = 0; i < size; i += step) {
        uintptr_t p;
        if (!Rd(&p, elems + i * 8, 8)) return 0;
        if (p & 1) continue;                 // a free slot
        JBody b;
        if (!ReadJBody(p, &b) || (b.id & 0x7FFFFF) != i) return 0;
        good++;
    }
    return good >= 4;
}

static int TryArrayAt(const unsigned char* buf, size_t n, size_t o, uintptr_t where, const char* how) {
    if (o + 24 > n) return 0;
    uint64_t size, cap;
    uintptr_t el;
    memcpy(&size, buf + o, 8);
    memcpy(&cap, buf + o + 8, 8);
    memcpy(&el, buf + o + 16, 8);
    if (size < 8 || size > cap || cap > 4000000 || el < 0x10000 || (el & 7)) return 0;
    if (!IsBodyArray(size, cap, el)) return 0;
    g_elems = el;
    g_bsize = size;
    snprintf(g_blist_how, sizeof g_blist_how, "%s (%llu slots)", how, (unsigned long long)size);
    (void)where;
    return 1;
}

// The site holds the PhysicsSystem itself or a pointer to it (or to an object it is a member of).
static void FindBodyList(uintptr_t site) {
    static unsigned char sb[0x40000];
    size_t got = 0;
    while (got < sizeof sb && Rd(sb + got, site + got, 0x1000)) got += 0x1000;
    char how[96];
    for (size_t o = 0; o + 24 <= got; o += 8) {
        snprintf(how, sizeof how, "site+0x%zX", o);
        if (TryArrayAt(sb, got, o, site + o, how)) return;
    }
    static unsigned char in[0x400];
    for (size_t o = 0; o + 8 <= got; o += 8) {
        uintptr_t p = U8(sb, (int)o);
        if (p < 0x10000 || p > 0x7FFFFFFFFFFFull || (p & 7) || !Readable(p, sizeof in) || !Rd(in, p, sizeof in)) continue;
        for (size_t o2 = 0; o2 + 24 <= sizeof in; o2 += 8) {
            snprintf(how, sizeof how, "site+0x%zX -> +0x%zX", o, o2);
            if (TryArrayAt(in, sizeof in, o2, p + o2, how)) return;
        }
    }
    snprintf(g_blist_how, sizeof g_blist_how, "not found from the site");
}

// ------------------------------------------------------------------------------------------- per-machine state
struct WheelState {
    V3 prev_c, vel;
    bool has_prev;
    double r_sum, r_n, radius;
    double fz, fx, fy;                   // smoothed
    double tare_fz, tare_len;
};

struct WheelView {
    float ax, ay, az, fz, fx, fy, rpm, vlong, vlat, kappa, alpha, steer, mu, travel, drive, brake, radius, dfz, dlen;
    bool has_kappa, has_alpha, has_mu, touching, has_tare;
    int line, side;
    char label[8];
};

struct BodyView {
    float mass, x, y, z, speed, ix, iy, iz;
    unsigned id;
};

struct Snap {
    bool valid, on_foot, driving;             // driving: in a machine, whether or not its data was found
    char name[64], status[160], frame_src[48], bodies_src[96];
    int nw, nb, nlines;
    WheelView w[MAXW];
    BodyView b[MAXB];
    float line_kn[MAXW], line_z[MAXW];
    float mass, on_wheels, com_x, com_y, com_z, h, load_x, load_z;
    bool has_mass, has_com, has_frame, has_load;
    float speed, fwd_speed, long_g, lat_g, vert_g, pitch, roll, yaw, radius, alpha_f, alpha_r;
    bool has_alpha_fr;
    float front_pct, left_pct, ltr, grip_max, tractive, p_wheels, fx_sum, fy_sum;
    float pk_lat, pk_long_pos, pk_long_neg, pk_ltr, pk_min_pct, pk_load, pk_speed;
    bool tare, recording;
    float tare_age;
    char rec_file[96];
    int page;
};

static SRWLOCK g_snap_lock = SRWLOCK_INIT;
static Snap g_snap;
static int g_page = -1;                  // 0 loads, 1 motion, 2 wheels, 3 bodies; -1 hidden (as it starts: the panel key shows it)
static bool g_right = true;
static const char* kPages[4] = {"Loads", "Motion", "Wheels", "Bodies"};

static uintptr_t g_m;                    // the machine the state below belongs to
static WheelState g_ws[MAXW];
static uintptr_t g_body_ptr[MAXB];
static uint32_t g_body_id[MAXB];
static int g_nb;
static int g_find_wait;                  // ticks until the next look for bodies
static V3 g_vel, g_acc, g_prev_vel, g_cc_prev;
static bool g_has_prev_vel, g_has_cc_prev;
static double g_still, g_tare_t, g_clock, g_yaw_prev, g_yaw_rate;
static bool g_tare, g_has_yaw_prev;
static Snap g_pk;                        // only the peak fields are used
static FILE* g_rec;
static int g_rec_tick;
static double g_rec_t0;
static char g_rec_file[96];
static char g_dir[MAX_PATH];

static void ResetPeaks() {
    g_pk.pk_lat = g_pk.pk_long_pos = g_pk.pk_long_neg = g_pk.pk_ltr = g_pk.pk_load = g_pk.pk_speed = 0;
    g_pk.pk_min_pct = 100;
}

static void StopRecording() {
    if (g_rec) {
        fclose(g_rec);
        g_rec = nullptr;
        ml->Log(MOD, "recording stopped: %s", g_rec_file);
    }
}

static void ResetMachine(uintptr_t m) {
    StopRecording();
    g_m = m;
    memset(g_ws, 0, sizeof g_ws);
    g_nb = 0;
    g_find_wait = 0;
    g_has_prev_vel = g_has_cc_prev = g_has_yaw_prev = false;
    g_vel = g_acc = {0, 0, 0};
    g_still = 0;
    g_tare = false;
    g_yaw_rate = 0;
    ResetPeaks();
}

// The machine's bodies: those whose user data is the machine, else the dynamic bodies whose BodyIDs it holds.
static void FindMachineBodies(uintptr_t m, V3 ref, const char* name, char* how, size_t hn) {
    g_nb = 0;
    int by_user = 0, by_id = 0;
    if (!g_elems) {
        snprintf(how, hn, "no body list (%s)", g_blist_how);
        return;
    }
    for (uint64_t i = 0; i < g_bsize && g_nb < MAXB; i++) {
        uintptr_t p;
        if (!Rd(&p, g_elems + i * 8, 8) || (p & 1) || p < 0x10000) continue;
        unsigned char hb[0x90];
        if (!Rd(hb, p, sizeof hb) || hb[0x88] != 2) continue;
        uintptr_t u = U8(hb, 0x60);
        if (u != m && !(u > m && u < m + 0x8000)) continue;
        JBody b;
        if (!ReadJBody(p, &b)) continue;
        g_body_ptr[g_nb] = p;
        g_body_id[g_nb++] = b.id;
        by_user++;
    }
    if (!g_nb) {
        static unsigned char mb[0x8000];
        size_t got = 0;
        while (got < sizeof mb && Rd(mb + got, m + got, 0x1000)) got += 0x1000;
        for (size_t o = 0; o + 4 <= got && g_nb < MAXB; o += 4) {
            uint32_t id;
            memcpy(&id, mb + o, 4);
            if (id & 0x80000000u || (id & 0x7FFFFF) >= g_bsize) continue;
            JBody b;
            if (!BodyById(id, &b) || b.motion != 2 || Len(b.pos - ref) > 30) continue;
            bool dup = false;
            for (int k = 0; k < g_nb; k++) dup |= g_body_id[k] == id;
            if (dup) continue;
            g_body_ptr[g_nb] = b.a;
            g_body_id[g_nb++] = id;
            by_id++;
        }
    }
    if (by_user)
        snprintf(how, hn, "%d by user data", by_user);
    else if (by_id)
        snprintf(how, hn, "%d by the BodyIDs it holds", by_id);
    else
        snprintf(how, hn, "none found");
    char list[200] = "";
    for (int k = 0; k < g_nb; k++) {
        JBody b;
        if (ReadJBody(g_body_ptr[k], &b)) {
            char one[64];
            snprintf(one, sizeof one, "%s%.0f kg (user 0x%llX)", k ? ", " : "", b.mass, (unsigned long long)b.user);
            strncat(list, one, sizeof list - strlen(list) - 1);
        }
    }
    static uintptr_t logged_m;
    static int logged_nb = -1;
    if (m != logged_m || g_nb != logged_nb) {
        ml->Log(MOD, "%s: bodies %s%s%s; body list %s", name, how, g_nb ? ": " : "", list, g_blist_how);
        logged_m = m;
        logged_nb = g_nb;
    }
}

static void Recorder(const Snap& s) {
    if (!g_rec) return;
    if (++g_rec_tick % 3) return;        // 20 a second
    fprintf(g_rec, "%.2f,%.2f,%.3f,%.3f,%.3f,%.2f,%.2f,%.2f,%.3f,%.3f,%.1f,%.1f,%.3f,%.1f,%.1f,%.1f", g_clock - g_rec_t0,
            s.speed * 3.6, s.long_g, s.lat_g, s.vert_g, s.pitch, s.roll, s.yaw, s.mass / 1000, s.on_wheels / 1000,
            s.front_pct, s.left_pct, s.ltr, s.fx_sum / 1000, s.fy_sum / 1000, s.p_wheels / 1000);
    for (int i = 0; i < s.nw; i++) {
        const WheelView& w = s.w[i];
        fprintf(g_rec, ",%.2f,%.2f,%.2f,%.0f,%.1f,%.2f,%.0f,%.2f", w.fz / 1000, w.fx / 1000, w.fy / 1000, w.rpm,
                w.has_kappa ? 100 * w.kappa : NAN, w.has_alpha ? w.alpha : NAN, w.travel, w.steer);
    }
    fputc('\n', g_rec);
}

static void StartRecording(const Snap& s) {
    SYSTEMTIME t;
    GetLocalTime(&t);
    char dir[MAX_PATH + 16];
    snprintf(dir, sizeof dir, "%s\\" TELEMETRY_DIR, g_dir);
    CreateDirectoryA(dir, nullptr);
    char safe[64];
    snprintf(safe, sizeof safe, "%s", s.name);
    for (char* c = safe; *c; c++)
        if (!((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') || (*c >= '0' && *c <= '9') || *c == '_')) *c = '_';
    snprintf(g_rec_file, sizeof g_rec_file, "%s_%04d%02d%02d_%02d%02d%02d.csv", safe, t.wYear, t.wMonth, t.wDay, t.wHour,
             t.wMinute, t.wSecond);
    char path[MAX_PATH + 128];
    snprintf(path, sizeof path, "%s\\%s", dir, g_rec_file);
    if (fopen_s(&g_rec, path, "w") || !g_rec) {
        g_rec = nullptr;
        ml->Log(MOD, "cannot write %s\\%s", TELEMETRY_DIR, g_rec_file);   // no full path in the log
        return;
    }
    fprintf(g_rec, "t,speed_kmh,long_g,lat_g,vert_g,pitch_deg,roll_rdown_deg,yaw_dps,mass_t,on_wheels_t,front_pct,left_pct,"
                   "ltr,fx_sum_kN,fy_sum_kN,p_wheels_kW");
    for (int i = 0; i < s.nw; i++) {
        const char* l = s.w[i].label;
        fprintf(g_rec, ",%s_fz_kN,%s_fx_kN,%s_fy_kN,%s_rpm,%s_slip_pct,%s_slip_deg,%s_susp_pct,%s_steer_deg", l, l, l, l, l,
                l, l, l);
    }
    fputc('\n', g_rec);
    g_rec_tick = 0;
    g_rec_t0 = g_clock;
    ml->Log(MOD, "recording %s: %s\\%s", s.name, TELEMETRY_DIR, g_rec_file);
}

static char g_key_panel[16], g_key_tare[16], g_key_rec[16];

static void RefreshKeys() {
    char* keys[3] = {g_key_panel, g_key_tare, g_key_rec};
    const char* names[3] = {"panel", "tare", "record"};
    for (int i = 0; i < 3; i++)
        if (!ml->KeyName(MOD, names[i], keys[i], 16) || !keys[i][0]) snprintf(keys[i], 16, "off");
}

// ------------------------------------------------------------------------------------------------------- one tick
extern "C" void LabTick(uintptr_t site, uintptr_t m, int off, const char* name) {
    static unsigned char rec[MAXW * STRIDE];
    static Snap s;
    static int list_tries, list_wait, key_wait;
    const double dt = 1.0 / 60.0;
    g_clock += dt;
    if (!g_elems && site && list_tries < 6 && list_wait-- <= 0) {
        list_tries++;
        list_wait = 600;
        FindBodyList(site);
        if (g_elems || list_tries == 1 || list_tries == 6) ml->Log(MOD, "Jolt body list: %s", g_blist_how);
    }
    if (key_wait-- <= 0) {
        key_wait = 300;
        RefreshKeys();
    }
    if (ml->KeyPressed(MOD, "panel")) g_page = g_page >= 3 ? -1 : g_page + 1;
    bool want_tare = ml->KeyPressed(MOD, "tare") != 0;
    bool want_rec = ml->KeyPressed(MOD, "record") != 0;
    if (m != g_m) ResetMachine(m);
    memset(&s, 0, sizeof s);
    s.page = g_page;
    snprintf(s.name, sizeof s.name, "%s", name && name[0] ? name : "?");
    if (!m) {
        snprintf(s.status, sizeof s.status, "not driving");
    }
    // the wheels
    uintptr_t v[3] = {0, 0, 0};
    int n = 0;
    if (m && off >= 0 && Rd(v, m + off, sizeof v) && v[0]) {
        n = v[1] <= MAXW && v[2] >= v[1] ? (int)v[1] : 0;   // {data, count, capacity}
        if (n && !Rd(rec, v[0], (size_t)n * STRIDE)) n = 0;
    }
    s.on_foot = strncmp(s.name, "walker", 6) == 0;
    // the frame: forward, left, up of the machine in the world
    V3 cc = {0, 0, 0};
    for (int i = 0; i < n; i++) cc = cc + V3{D8(rec + i * STRIDE, 0x120), D8(rec + i * STRIDE, 0x128), D8(rec + i * STRIDE, 0x130)};
    if (n) cc = cc * (1.0 / n);
    double mean_ax = 0, mean_az = 0;
    for (int i = 0; i < n; i++) {
        mean_ax += F4(rec + i * STRIDE, 0x10);
        mean_az += F4(rec + i * STRIDE, 0x18);
    }
    if (n) {
        mean_ax /= n;
        mean_az /= n;
    }
    // bodies
    if (m && !s.on_foot) {
        bool lost = false;
        for (int k = 0; k < g_nb; k++) {
            JBody b;
            if (!ReadJBody(g_body_ptr[k], &b) || b.id != g_body_id[k]) lost = true;
        }
        if (lost) g_nb = 0, g_find_wait = 0;
        if (!g_nb && g_find_wait-- <= 0) {
            V3 ref = cc;
            if (!n) {
                double p[3];
                if (ml->PlayerPos(site, p)) ref = {p[0], p[1], p[2]};
            }
            FindMachineBodies(m, ref, s.name, s.bodies_src, sizeof s.bodies_src);
            g_find_wait = 300;
        }
    }
    JBody bodies[MAXB];
    int nb = 0;
    for (int k = 0; k < g_nb; k++)
        if (ReadJBody(g_body_ptr[k], &bodies[nb])) nb++;
    static char bodies_src[96];
    if (s.bodies_src[0]) snprintf(bodies_src, sizeof bodies_src, "%s", s.bodies_src);
    snprintf(s.bodies_src, sizeof s.bodies_src, "%s", nb ? bodies_src : (g_elems ? "none found" : g_blist_how));
    // machine mass, centre of mass, velocity
    double mass = 0;
    V3 com = {0, 0, 0}, vel = {0, 0, 0};
    int main_b = -1;
    for (int k = 0; k < nb; k++) {
        mass += bodies[k].mass;
        com = com + bodies[k].pos * bodies[k].mass;
        vel = vel + bodies[k].v * bodies[k].mass;
        if (main_b < 0 || bodies[k].mass > bodies[main_b].mass) main_b = k;
    }
    if (mass > 0) {
        com = com * (1.0 / mass);
        vel = vel * (1.0 / mass);
    }
    V3 fwd = {0, 0, 1}, left = {1, 0, 0}, up = {0, 1, 0};
    bool frame = false;
    if (main_b >= 0) {
        fwd = QRot(bodies[main_b].q, {0, 0, 1});
        left = QRot(bodies[main_b].q, {1, 0, 0});
        up = QRot(bodies[main_b].q, {0, 1, 0});
        frame = true;
        snprintf(s.frame_src, sizeof s.frame_src, "heaviest body");
    } else if (n >= 3) {
        // from the wheels: front contacts less rear contacts, left less right
        double zmax = -1e9, zmin = 1e9;
        for (int i = 0; i < n; i++) {
            double z = F4(rec + i * STRIDE, 0x18);
            zmax = z > zmax ? z : zmax;
            zmin = z < zmin ? z : zmin;
        }
        V3 fr = {0, 0, 0}, rr = {0, 0, 0}, lt = {0, 0, 0}, rt = {0, 0, 0};
        int nf = 0, nr = 0, nl = 0, nrt = 0;
        for (int i = 0; i < n; i++) {
            const unsigned char* r = rec + i * STRIDE;
            V3 c = {D8(r, 0x120), D8(r, 0x128), D8(r, 0x130)};
            double z = F4(r, 0x18), x = F4(r, 0x10);
            if (z > zmax - 0.3) fr = fr + c, nf++;
            if (z < zmin + 0.3) rr = rr + c, nr++;
            if (x > 0.05) lt = lt + c, nl++;
            if (x < -0.05) rt = rt + c, nrt++;
        }
        if (nf && nr && nl && nrt && zmax - zmin > 0.5) {
            fwd = Norm(fr * (1.0 / nf) - rr * (1.0 / nr));
            V3 l0 = lt * (1.0 / nl) - rt * (1.0 / nrt);
            up = Norm(Cross(fwd, l0));
            left = Cross(up, fwd);
            frame = true;
            snprintf(s.frame_src, sizeof s.frame_src, "wheel contacts");
        }
    }
    if (!frame) snprintf(s.frame_src, sizeof s.frame_src, "none");
    s.has_frame = frame;
    // velocity and acceleration: the bodies' centre of mass, else the wheel contacts' middle
    if (mass <= 0 && n) {
        if (g_has_cc_prev) vel = (cc - g_cc_prev) * (1.0 / dt);
        g_cc_prev = cc;
        g_has_cc_prev = true;
        g_vel = EmaV(g_vel, vel, 0.15);
        vel = g_vel;
    }
    if (g_has_prev_vel) g_acc = EmaV(g_acc, (vel - g_prev_vel) * (1.0 / dt), 0.08);
    g_prev_vel = vel;
    g_has_prev_vel = true;
    V3 sf = g_acc + V3{0, G, 0};         // specific force: what the seat feels
    s.speed = (float)Len(vel);
    s.fwd_speed = (float)Dot(vel, fwd);
    s.long_g = (float)(Dot(sf, fwd) / G);
    s.lat_g = (float)(Dot(sf, left) / G);
    s.vert_g = (float)(Dot(sf, up) / G);
    s.pitch = (float)Deg(asin(fmax(-1.0, fmin(1.0, fwd.y))));
    s.roll = (float)Deg(asin(fmax(-1.0, fmin(1.0, left.y))));
    if (main_b >= 0) {
        g_yaw_rate = Ema(g_yaw_rate, Dot(bodies[main_b].w, up), 0.1);
    } else if (frame) {
        double hd = atan2(fwd.x, fwd.z);
        if (g_has_yaw_prev) {
            double d = hd - g_yaw_prev;
            while (d > 3.14159265) d -= 6.2831853;
            while (d < -3.14159265) d += 6.2831853;
            g_yaw_rate = Ema(g_yaw_rate, -d / dt, 0.15);
        }
        g_yaw_prev = hd;
        g_has_yaw_prev = true;
    }
    s.yaw = (float)Deg(g_yaw_rate);
    s.radius = (fabs(g_yaw_rate) > 0.01 && s.speed > 0.5) ? (float)(s.speed / fabs(g_yaw_rate)) : 0;
    s.mass = (float)mass;
    s.has_mass = mass > 0;
    if (mass > 0 && n && frame) {
        V3 d = com - cc;                 // from the wheels' ground contacts
        s.com_x = (float)(mean_ax + Dot(d, left));
        s.com_z = (float)(mean_az + Dot(d, fwd));
        s.h = (float)Dot(d, up);
        s.has_com = true;
    }
    // bodies table
    s.nb = nb;
    for (int k = 0; k < nb; k++) {
        BodyView& bv = s.b[k];
        bv.mass = (float)bodies[k].mass;
        V3 d = bodies[k].pos - (n ? cc : com);
        bv.x = (float)((n ? mean_ax : 0) + Dot(d, left));
        bv.y = (float)Dot(d, up);
        bv.z = (float)((n ? mean_az : 0) + Dot(d, fwd));
        bv.speed = (float)Len(bodies[k].v);
        bv.ix = (float)bodies[k].inertia.x;
        bv.iy = (float)bodies[k].inertia.y;
        bv.iz = (float)bodies[k].inertia.z;
        bv.id = bodies[k].id;
    }
    // wheels
    s.nw = n;
    double sum_fz = 0, sum_l = 0, sum_r = 0, fzx = 0, fzz = 0, zf = -1e9, zr = 1e9;
    V3 fsum = {0, 0, 0};
    double p_wheels = 0, tractive = 0, grip_max = 0;
    for (int i = 0; i < n; i++) {
        const unsigned char* r = rec + i * STRIDE;
        WheelState& ws = g_ws[i];
        WheelView& w = s.w[i];
        w.ax = F4(r, 0x10);
        w.ay = F4(r, 0x14);
        w.az = F4(r, 0x18);
        double steer = F4(r, 0xB4), spin = F4(r, 0xB8), len = F4(r, 0xC0), mn = F4(r, 0x80), mx = F4(r, 0x84);
        double fz = F4(r, 0xCC), fx = F4(r, 0xD0) * 60.0, fy = F4(r, 0xD4) * 60.0;
        ws.fz = Ema(ws.fz, fz, 0.1);
        ws.fx = Ema(ws.fx, fx, 0.1);
        ws.fy = Ema(ws.fy, fy, 0.1);
        w.fz = (float)ws.fz;
        w.fx = (float)ws.fx;
        w.fy = (float)ws.fy;
        w.touching = fz > 1;
        w.steer = (float)Deg(steer);
        w.rpm = (float)(spin * 60.0 / 6.283185307);
        w.travel = mx > mn ? (float)(100.0 * (mx - len) / (mx - mn)) : 0;
        w.drive = F4(r, 0xAC);
        w.brake = F4(r, 0xB0);
        // the contact point's ground speed, in the wheel's own (steered) axes
        V3 c = {D8(r, 0x120), D8(r, 0x128), D8(r, 0x130)};
        if (ws.has_prev) ws.vel = EmaV(ws.vel, (c - ws.prev_c) * (1.0 / dt), 0.1);
        ws.prev_c = c;
        ws.has_prev = true;
        V3 wf = fwd * cos(steer) + left * sin(steer);
        V3 wl = Cross(up, wf);
        double vl = Dot(ws.vel, wf), vt = Dot(ws.vel, wl);
        w.vlong = (float)vl;
        w.vlat = (float)vt;
        if (frame && fabs(vl) > 1.0 && fz > 1) {
            w.alpha = (float)Deg(atan2(vt, fabs(vl)));
            w.has_alpha = true;
        }
        // the rolling radius, learned while the wheel rolls free (no brake, little force along it)
        if (frame && fabs(vl) > 1.5 && fabs(spin) > 1 && w.brake < 0.01f && fabs(fx) < 0.04 * fz && fz > 1 && vl * spin > 0) {
            ws.r_sum += vl / spin;
            ws.r_n += 1;
            if (ws.r_n >= 30) ws.radius = ws.r_sum / ws.r_n;
            if (ws.r_n > 600) ws.r_sum *= 0.5, ws.r_n *= 0.5;
        }
        w.radius = (float)ws.radius;
        if (ws.radius > 0 && fabs(vl) > 0.5 && fz > 1) {
            w.kappa = (float)((spin * ws.radius - vl) / fmax(fabs(vl), 0.5));
            w.has_kappa = true;
        }
        if (fz > 100) {
            w.mu = (float)(sqrt(fx * fx + fy * fy) / fz);
            w.has_mu = true;
            grip_max = fmax(grip_max, w.mu);
        }
        fsum = fsum + wf * fx + wl * fy;
        p_wheels += w.drive * spin;
        tractive += fx;
        sum_fz += ws.fz;
        if (w.ax > 0.05f) sum_l += ws.fz;
        if (w.ax < -0.05f) sum_r += ws.fz;
        fzx += ws.fz * w.ax;
        fzz += ws.fz * w.az;
        zf = fmax(zf, w.az);
        zr = fmin(zr, w.az);
        w.side = w.ax > 0.05f ? 1 : (w.ax < -0.05f ? -1 : 0);
        if (g_tare) {
            w.dfz = (float)(ws.fz - ws.tare_fz);
            w.dlen = (float)((ws.tare_len - len) * 1000.0);
            w.has_tare = true;
        }
    }
    // axle lines, front to back
    int order[MAXW];
    for (int i = 0; i < n; i++) order[i] = i;
    for (int i = 1; i < n; i++)
        for (int j = i; j > 0 && s.w[order[j]].az > s.w[order[j - 1]].az; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    int nl = 0;
    float last_z = 1e9f;
    for (int k = 0; k < n; k++) {
        WheelView& w = s.w[order[k]];
        if (nl == 0 || last_z - w.az > 0.35f) {
            s.line_z[nl] = w.az;
            s.line_kn[nl] = 0;
            nl++;
            last_z = w.az;
        }
        w.line = nl;
        s.line_kn[nl - 1] += w.fz / 1000.0f;
    }
    s.nlines = nl;
    for (int i = 0; i < n; i++) {
        WheelView& w = s.w[i];
        int same = 0, idx = 0;
        for (int j = 0; j < n; j++)
            if (s.w[j].line == w.line && s.w[j].side == w.side) {
                if (j < i) idx++;
                same++;
            }
        if (same > 1)
            snprintf(w.label, sizeof w.label, "%d%c%d", w.line, w.side > 0 ? 'L' : (w.side < 0 ? 'R' : 'C'), idx + 1);
        else
            snprintf(w.label, sizeof w.label, "%d%c", w.line, w.side > 0 ? 'L' : (w.side < 0 ? 'R' : 'C'));
    }
    s.on_wheels = (float)(sum_fz / G);
    if (sum_fz > 1) {
        s.has_load = true;
        s.load_x = (float)(fzx / sum_fz);
        s.load_z = (float)(fzz / sum_fz);
        s.front_pct = zf - zr > 0.3 ? (float)(100.0 * (s.load_z - zr) / (zf - zr)) : 0;
        s.left_pct = (float)(100.0 * sum_l / fmax(1.0, sum_l + sum_r));
        s.ltr = (float)((sum_l - sum_r) / fmax(1.0, sum_l + sum_r));
    }
    s.grip_max = (float)grip_max;
    s.tractive = (float)tractive;
    s.p_wheels = (float)p_wheels;
    s.fx_sum = (float)Dot(fsum, fwd);
    s.fy_sum = (float)Dot(fsum, left);
    // front and rear slip angles (first and last axle lines)
    double af = 0, ar = 0;
    int naf = 0, nar = 0;
    for (int i = 0; i < n; i++) {
        if (!s.w[i].has_alpha) continue;
        if (s.w[i].line == 1) af += s.w[i].alpha, naf++;
        if (s.w[i].line == nl && nl > 1) ar += s.w[i].alpha, nar++;
    }
    if (naf && nar) {
        s.alpha_f = (float)(af / naf);
        s.alpha_r = (float)(ar / nar);
        s.has_alpha_fr = true;
    }
    // tare: asked for, or by itself after 6 s standing still
    g_still = s.speed < 0.05f ? g_still + dt : 0;
    if (want_tare || (!g_tare && g_still > 6 && n)) {
        for (int i = 0; i < n; i++) {
            g_ws[i].tare_fz = g_ws[i].fz;
            g_ws[i].tare_len = F4(rec + i * STRIDE, 0xC0);
        }
        g_tare = n > 0;
        g_tare_t = g_clock;
        ResetPeaks();
        if (n) ml->Log(MOD, "%s: tare %s", s.name, want_tare ? "asked for" : "after standing still");
    }
    s.tare = g_tare;
    s.tare_age = (float)(g_clock - g_tare_t);
    // peaks
    if (n || nb) {
        g_pk.pk_lat = fmaxf(g_pk.pk_lat, fabsf(s.lat_g));
        g_pk.pk_long_pos = fmaxf(g_pk.pk_long_pos, s.long_g);
        g_pk.pk_long_neg = fminf(g_pk.pk_long_neg, s.long_g);
        g_pk.pk_ltr = fmaxf(g_pk.pk_ltr, fabsf(s.ltr));
        g_pk.pk_speed = fmaxf(g_pk.pk_speed, s.speed);
        for (int i = 0; i < n && sum_fz > 1; i++) {
            g_pk.pk_min_pct = fminf(g_pk.pk_min_pct, (float)(100.0 * s.w[i].fz * n / sum_fz));
            g_pk.pk_load = fmaxf(g_pk.pk_load, s.w[i].fz);
        }
    }
    s.pk_lat = g_pk.pk_lat;
    s.pk_long_pos = g_pk.pk_long_pos;
    s.pk_long_neg = g_pk.pk_long_neg;
    s.pk_ltr = g_pk.pk_ltr;
    s.pk_min_pct = g_pk.pk_min_pct;
    s.pk_load = g_pk.pk_load;
    s.pk_speed = g_pk.pk_speed;
    s.valid = m && !s.on_foot && (n || nb);
    s.driving = m && !s.on_foot;
    snprintf(s.status, sizeof s.status, "%d wheels, %d bodies (%s), frame from %s", n, nb, s.bodies_src, s.frame_src);
    // recording
    if (want_rec) {
        if (g_rec)
            StopRecording();
        else if (s.valid)
            StartRecording(s);
    }
    Recorder(s);
    s.recording = g_rec != nullptr;
    snprintf(s.rec_file, sizeof s.rec_file, "%s", g_rec ? g_rec_file : "");
    AcquireSRWLockExclusive(&g_snap_lock);
    g_snap = s;
    ReleaseSRWLockExclusive(&g_snap_lock);
}

// ------------------------------------------------------------------------------------------------------- drawing

static void Txt(ImU32 col, const char* fmt, ...) {
    char b[256];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    paper::Font f(paper::fLabel, paper::kLabel * 0.9f);
    ImGui::PushStyleColor(ImGuiCol_Text, col);
    ImGui::TextUnformatted(b);
    ImGui::PopStyleColor();
}
#define INK paper::kInk
#define MUTED paper::kMuted
#define RED paper::kRed

static const char* Sgn(char* b, size_t n, double v, int places) {
    snprintf(b, n, "%+.*f", places, v);
    return b;
}

static void DrawLoads(const Snap& s) {
    const float k = paper::S();
    char a[32], b[32];
    if (s.has_load) {
        Txt(INK, "On the wheels %.2f t%s", s.on_wheels / 1000, s.has_mass ? "" : "   (bodies not found)");
        if (s.has_mass) Txt(INK, "Bodies %.2f t   centre of mass %.2f m up", s.mass / 1000, s.has_com ? s.h : 0.0f);
        Txt(INK, "Front/rear %.0f/%.0f   left/right %.0f/%.0f   load transfer %s", s.front_pct, 100 - s.front_pct,
            s.left_pct, 100 - s.left_pct, Sgn(a, sizeof a, s.ltr, 2));
    } else if (s.has_mass) {
        Txt(INK, "Bodies %.2f t; no wheel loads to show", s.mass / 1000);
    }
    // the plan: wheels from above, forward up the page
    if (s.nw) {
        float xmin = 1e9f, xmax = -1e9f, zmin = 1e9f, zmax = -1e9f;
        for (int i = 0; i < s.nw; i++) {
            xmin = fminf(xmin, s.w[i].ax);
            xmax = fmaxf(xmax, s.w[i].ax);
            zmin = fminf(zmin, s.w[i].az);
            zmax = fmaxf(zmax, s.w[i].az);
        }
        float full = ImGui::GetContentRegionAvail().x, H = 250 * k;
        float spanx = fmaxf(2.0f, xmax - xmin + 1.4f), spanz = fmaxf(2.0f, zmax - zmin + 1.6f);
        float sc = fminf((full * 0.55f) / spanx, (H - 30 * k) / spanz);
        ImVec2 p = ImGui::GetCursorScreenPos();
        float cx = p.x + full * 0.5f, cy = p.y + H * 0.5f;
        float mx = (xmin + xmax) * 0.5f, mz = (zmin + zmax) * 0.5f;
        auto at = [&](float x, float z) { return ImVec2(cx - (x - mx) * sc, cy - (z - mz) * sc); };
        ImDrawList* dl = ImGui::GetWindowDrawList();
        ImVec2 o0 = at(xmax + 0.45f, zmax + 0.6f), o1 = at(xmin - 0.45f, zmin - 0.6f);
        dl->AddRect(o0, o1, paper::Col(INK, 0.35f), 0, 0, paper::Px(1.5f));
        ImVec2 tip = at(mx, zmax + 0.95f);
        dl->AddTriangleFilled(ImVec2(tip.x, tip.y - 6 * k), ImVec2(tip.x - 6 * k, tip.y + 4 * k), ImVec2(tip.x + 6 * k, tip.y + 4 * k),
                              paper::Col(INK, 0.5f));
        float mean = s.on_wheels * (float)G / fmaxf(1.0f, (float)s.nw);
        paper::Font f(paper::fMonoBold, paper::kMono * 0.8f);
        for (int i = 0; i < s.nw; i++) {
            const WheelView& w = s.w[i];
            float rw = 0.22f, rl = w.radius > 0.1f ? w.radius : 0.5f;
            ImVec2 a0 = at(w.ax + rw, w.az + rl), a1 = at(w.ax - rw, w.az - rl);
            float share = mean > 1 ? w.fz / mean : 0;
            bool lift = w.fz < 0.02f * mean;
            ImU32 fill = lift ? paper::Col(RED, 0.85f) : paper::Col(INK, fminf(0.95f, 0.15f + 0.45f * share));
            dl->AddRectFilled(a0, a1, fill);
            paper::Frame(dl, a0, a1, paper::Px(1.5f), INK);
            char t[32];
            snprintf(t, sizeof t, lift ? "%s LIFT" : "%s %.0f", w.label, w.fz / 1000);
            ImVec2 ts = ImGui::CalcTextSize(t);
            float tx = w.side >= 0 ? a0.x - ts.x - 5 * k : a1.x + 5 * k;
            dl->AddText(ImVec2(tx, (a0.y + a1.y) * 0.5f - ts.y * 0.5f), lift ? RED : INK, t);
        }
        if (s.has_load) {
            ImVec2 c = at(s.load_x, s.load_z);
            dl->AddCircle(c, 7 * k, RED, 16, paper::Px(2));
        }
        if (s.has_com) {
            ImVec2 c = at(s.com_x, s.com_z);
            dl->AddCircleFilled(c, 4.5f * k, RED, 16);
        }
        ImGui::Dummy(ImVec2(full, H));
        paper::Dim("kN per wheel; dark = more than its share, red = lifting. Ring: where the wheel loads balance. "
                   "Dot: the bodies' centre of mass.");
    }
    paper::Sub("Axle lines (kN, share)");
    if (s.nlines) {
        char line[256] = "";
        float tot = 0;
        for (int i = 0; i < s.nlines; i++) tot += s.line_kn[i];
        for (int i = 0; i < s.nlines && i < 10; i++) {
            char one[40];
            snprintf(one, sizeof one, "%s%d: %.0f (%.0f%%)", i ? "   " : "", i + 1, s.line_kn[i],
                     tot > 0 ? 100 * s.line_kn[i] / tot : 0);
            strncat(line, one, sizeof line - strlen(line) - 1);
        }
        Txt(INK, "%s", line);
    }
    char lt[32];
    paper::Gauge("Front %", s.front_pct / 100, (snprintf(a, sizeof a, "%.0f", s.front_pct), a), paper::Col(INK, 0.75f));
    paper::Gauge("Left %", s.left_pct / 100, (snprintf(b, sizeof b, "%.0f", s.left_pct), b), paper::Col(INK, 0.75f));
    paper::Gauge("Transfer", (s.ltr + 1) / 2, Sgn(lt, sizeof lt, s.ltr, 2), paper::Col(fabsf(s.ltr) > 0.8f ? RED : INK, 0.75f));
    paper::Gauge("Grip used", s.grip_max, (snprintf(a, sizeof a, "%.2f", s.grip_max), a), paper::Col(s.grip_max > 0.95f ? RED : INK, 0.75f));
    if (s.tare) {
        float worst = 0;
        for (int i = 0; i < s.nw; i++) worst = fmaxf(worst, fabsf(s.w[i].dfz));
        Txt(MUTED, "Since tare (%.0f s ago): biggest load change %.1f kN", s.tare_age, worst / 1000);
    }
    Txt(MUTED, "Peaks: transfer %.2f   lightest wheel %.0f%% of its share   heaviest %.0f kN", s.pk_ltr, s.pk_min_pct,
        s.pk_load / 1000);
}

static void DrawMotion(const Snap& s) {
    const float k = paper::S();
    char a[32], b[32], c[32], d[32];
    Txt(INK, "Speed %.1f km/h (forward %s)", s.speed * 3.6f, Sgn(a, sizeof a, s.fwd_speed * 3.6, 1));
    Txt(INK, "G-force: long %s   lat %s   vert %.2f", Sgn(a, sizeof a, s.long_g, 2), Sgn(b, sizeof b, s.lat_g, 2), s.vert_g);
    Txt(INK, "Pitch %.1f deg nose %s   roll %.1f deg %s down", fabsf(s.pitch), s.pitch >= 0 ? "up" : "down", fabsf(s.roll),
        s.roll >= 0 ? "right" : "left");
    Txt(INK, "Yaw %s deg/s   path radius %s", Sgn(a, sizeof a, s.yaw, 1),
        s.radius > 0 ? (snprintf(b, sizeof b, "%.0f m", s.radius), b) : "-");
    if (s.has_alpha_fr) {
        float bal = -(s.alpha_f - s.alpha_r) * (s.yaw > 0 ? 1 : -1);
        Txt(INK, "Slip angle front %s  rear %s deg   %s", Sgn(a, sizeof a, s.alpha_f, 1), Sgn(b, sizeof b, s.alpha_r, 1),
            fabsf(s.yaw) > 1.5f ? (snprintf(c, sizeof c, "%s %.1f deg", bal >= 0 ? "understeer" : "oversteer", fabsf(bal)), c)
                                : "drive a steady corner for the balance");
    }
    if (s.has_mass && s.nw)
        Txt(INK, "Tyre forces long %s  lat %s kN   mass x g-force %s / %s kN", Sgn(a, sizeof a, s.fx_sum / 1000, 1),
            Sgn(b, sizeof b, s.fy_sum / 1000, 1), Sgn(c, sizeof c, s.mass * s.long_g * G / 1000, 1),
            Sgn(d, sizeof d, s.mass * s.lat_g * G / 1000, 1));
    // the g-g circle
    float full = ImGui::GetContentRegionAvail().x, H = 170 * k, R = 70 * k;
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 o(p.x + full * 0.5f, p.y + H * 0.5f);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddCircle(o, R, paper::Col(INK, 0.5f), 48, paper::Px(1.5f));
    dl->AddCircle(o, R * 0.5f, paper::Col(INK, 0.25f), 48, paper::Px(1));
    dl->AddLine(ImVec2(o.x - R, o.y), ImVec2(o.x + R, o.y), paper::Col(INK, 0.25f));
    dl->AddLine(ImVec2(o.x, o.y - R), ImVec2(o.x, o.y + R), paper::Col(INK, 0.25f));
    float gx = fmaxf(-1.3f, fminf(1.3f, s.lat_g)), gy = fmaxf(-1.3f, fminf(1.3f, s.long_g));
    dl->AddCircleFilled(ImVec2(o.x - gx * R, o.y - gy * R), 5 * k, RED, 16);
    {
        paper::Font f(paper::fLabel, paper::kSmall);
        dl->AddText(ImVec2(o.x + R + 6 * k, o.y - 8 * k), MUTED, "1 g");
        dl->AddText(ImVec2(o.x - 22 * k, o.y - R - 18 * k), MUTED, "accel");
        dl->AddText(ImVec2(o.x - 20 * k, o.y + R + 2 * k), MUTED, "brake");
    }
    ImGui::Dummy(ImVec2(full, H));
    paper::Gauge("Speed", s.speed * 3.6f / 60.0f, (snprintf(a, sizeof a, "%.0f km/h", s.speed * 3.6f), a), paper::Col(INK, 0.75f), 100);
    Txt(MUTED, "Peaks: lateral %.2f g   long %+.2f / %+.2f g   speed %.0f km/h", s.pk_lat, s.pk_long_pos, s.pk_long_neg,
        s.pk_speed * 3.6f);
}

static void Cell(const char* fmt, ...) {
    char b[64];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    ImGui::TableNextColumn();
    ImGui::TextUnformatted(b);
}

static void DrawWheels(const Snap& s) {
    if (!s.nw) {
        Txt(INK, "No wheel list on this machine.");
        return;
    }
    paper::Font f(paper::fMono, paper::kMono * 0.78f);
    const char* head[] = {"wheel", "kN", "d.tare", "rpm", "slip%", "slip\xC2\xB0", "Fx", "Fy", "mu", "susp%", "steer", "drive", "brk"};
    if (ImGui::BeginTable("##w", 13, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_PadOuterX)) {
        for (const char* h : head) {
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, MUTED);
            ImGui::TextUnformatted(h);
            ImGui::PopStyleColor();
        }
        for (int i = 0; i < s.nw; i++) {
            const WheelView& w = s.w[i];
            Cell("%s", w.label);
            Cell("%.1f", w.fz / 1000);
            if (w.has_tare) Cell("%+.1f", w.dfz / 1000); else Cell("-");
            Cell("%.0f", w.rpm);
            if (w.has_kappa) Cell("%+.0f", 100 * w.kappa); else Cell("-");
            if (w.has_alpha) Cell("%+.1f", w.alpha); else Cell("-");
            Cell("%+.1f", w.fx / 1000);
            Cell("%+.1f", w.fy / 1000);
            if (w.has_mu) Cell("%.2f", w.mu); else Cell("-");
            Cell("%.0f", w.travel);
            Cell("%+.1f", w.steer);
            Cell("%.1f", w.drive / 1000);
            Cell("%.0f", 100 * w.brake);
        }
        ImGui::EndTable();
    }
    float r = 0;
    int nr = 0;
    for (int i = 0; i < s.nw; i++)
        if (s.w[i].radius > 0) r += s.w[i].radius, nr++;
    char tr[48];
    paper::Dim(nr ? (snprintf(tr, sizeof tr, "Rolling radius %.3f m (learned while coasting)", r / nr), tr)
                  : "Slip % needs the rolling radius: coast straight above 6 km/h for a few seconds");
    paper::Dim("kN load (d.tare: change since tare), Fx/Fy tyre force kN (+ forward / left), mu: force / load,");
    paper::Dim("susp%: travel used (100 = bump stop), drive kNm on the wheel, brk: brake applied %.");
    Txt(INK, "Tractive force %.1f kN   power into the wheels %.0f kW", s.tractive / 1000, s.p_wheels / 1000);
}

static void DrawBodies(const Snap& s) {
    if (!s.nb) {
        Txt(INK, "Bodies: %s", s.bodies_src);
        paper::Note("Mass, centre of mass and the machine's own motion come from the game's physics bodies. Without "
                    "them, speed and g-forces come from the wheel contacts (rougher).");
        return;
    }
    Txt(INK, "%d bodies, %.2f t (%s)", s.nb, s.mass / 1000, s.bodies_src);
    if (s.has_com)
        Txt(INK, "Centre of mass x %+.2f (left)  z %+.2f (forward)  %.2f m above the ground", s.com_x, s.com_z, s.h);
    paper::Font f(paper::fMono, paper::kMono * 0.8f);
    const char* head[] = {"body", "kg", "share", "x", "y up", "z", "m/s", "Ixx", "Iyy", "Izz"};
    if (ImGui::BeginTable("##b", 10, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_PadOuterX)) {
        for (const char* h : head) {
            ImGui::TableNextColumn();
            ImGui::PushStyleColor(ImGuiCol_Text, MUTED);
            ImGui::TextUnformatted(h);
            ImGui::PopStyleColor();
        }
        for (int i = 0; i < s.nb; i++) {
            const BodyView& b = s.b[i];
            Cell("%d", i + 1);
            Cell("%.0f", b.mass);
            Cell("%.0f%%", s.mass > 0 ? 100 * b.mass / s.mass : 0);
            Cell("%+.2f", b.x);
            Cell("%.2f", b.y);
            Cell("%+.2f", b.z);
            Cell("%.1f", b.speed);
            Cell("%.0f", b.ix);
            Cell("%.0f", b.iy);
            Cell("%.0f", b.iz);
        }
        ImGui::EndTable();
    }
    paper::Dim("x/z in the machine's frame from the wheels' middle; y above the ground; I: inertia kg m2 (body axes).");
}

extern "C" int PhysLabDiffToast(char* out, int n, double* age);   // physics_lab.c: the diff lock
extern "C" int PhysLabDiffState(char* out, int n);

// The diff lock's switch, on a paper slip at the top of the screen for three seconds, fading over a fourth: drawn
// whether the panel shows or not, since the game's own toast says only what its switch asks.
static void DrawDiffToast() {
    char t[160];
    double age = 0;
    if (!PhysLabDiffToast(t, sizeof t, &age)) return;
    MLImGui g;
    if (!ml->ImGui(&g)) return;
    paper::Begin(g);
    const float k = paper::S();
    ImVec2 disp = ImGui::GetIO().DisplaySize;
    float a = age < 3.0 ? 1.0f : (float)(4.0 - age);
    ImGui::SetNextWindowPos(ImVec2(disp.x * 0.5f, 70 * k), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                          ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking;
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, a < 0 ? 0.0f : a);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22 * k, 16 * k));
    if (ImGui::Begin("##physics_lab_diff", nullptr, fl)) {
        paper::Sheet();
        ImGui::Dummy(ImVec2(0, 6 * k));
        {
            paper::Font f(paper::fBlack, paper::kSection * 1.15f);
            ImGui::PushStyleColor(ImGuiCol_Text, !strncmp(t, "DIFF LOCK ON", 12) ? paper::kRed : paper::kInk);
            ImGui::TextUnformatted(t);
            ImGui::PopStyleColor();
        }
        paper::Dim("Physics Lab");
    }
    ImGui::End();
    ImGui::PopStyleVar(2);
}

static void OnFrame(uintptr_t site) {
    (void)site;
    DrawDiffToast();
    static Snap s;
    AcquireSRWLockShared(&g_snap_lock);
    s = g_snap;
    ReleaseSRWLockShared(&g_snap_lock);
    if (s.page < 0 || (!s.valid && !s.recording && !s.driving)) return;
    MLImGui g;
    if (!ml->ImGui(&g)) return;
    paper::Begin(g);
    const float k = paper::S();
    ImVec2 disp = ImGui::GetIO().DisplaySize;
    float W = 600 * k;
    ImGui::SetNextWindowPos(ImVec2(g_right ? disp.x - W - 20 * k : 20 * k, 120 * k), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(ImVec2(W, 0), ImVec2(W, disp.y - 140 * k));
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                          ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoFocusOnAppearing |
                          ImGuiWindowFlags_NoNav | ImGuiWindowFlags_AlwaysAutoResize |
                          ImGuiWindowFlags_NoDocking;
    if (ImGui::Begin("##physics_lab_panel", nullptr, fl)) {
        paper::Sheet();
        ImGui::Dummy(ImVec2(0, 4 * k));
        {
            paper::Font f(paper::fBlack, paper::kTitle * 0.85f);
            char t[96];
            snprintf(t, sizeof t, "PHYSICS LAB  %s", kPages[s.page < 0 ? 0 : s.page]);
            ImGui::TextUnformatted(t);
        }
        Txt(INK, "%s", s.name);
        paper::Dim(s.status);
        {
            char dl[160];
            if (PhysLabDiffState(dl, sizeof dl)) Txt(!strncmp(dl, "Diff lock ON", 12) ? RED : INK, "%s", dl);
        }
        paper::Rule();
        if (!s.valid && !s.recording) {
            Txt(RED, "No wheels or physics bodies found on this machine.");
            paper::Dim("The game keeps them somewhere this build of Physics Lab does not look yet. physics_lab.log beside "
                       "the game says what was tried.");
        } else {
            switch (s.page) {
                case 0: DrawLoads(s); break;
                case 1: DrawMotion(s); break;
                case 2: DrawWheels(s); break;
                default: DrawBodies(s); break;
            }
        }
        paper::Rule();
        char keys[200];
        snprintf(keys, sizeof keys, "[%s] next page / hide   [%s] tare   [%s] %s", g_key_panel, g_key_tare, g_key_rec,
                 s.recording ? "stop recording" : "record");
        paper::Dim(keys);
        if (s.recording) {
            char rf[160];
            snprintf(rf, sizeof rf, "RECORDING  " TELEMETRY_DIR "\\%s", s.rec_file);
            Txt(RED, "%s", rf);
        }
    }
    ImGui::End();
}

extern "C" void LabInit(const MLApi* api) {
    ml = api;
    HMODULE self = nullptr;
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       (LPCSTR)&LabInit, &self);
    DWORD n = GetModuleFileNameA(self, g_dir, sizeof g_dir);
    while (n && g_dir[n - 1] != '\\' && g_dir[n - 1] != '/') n--;
    g_dir[n ? n - 1 : 0] = 0;
    RefreshKeys();
    char side[16] = "";
    ml->Setting(MOD, "panel side", side, sizeof side);
    g_right = !(side[0] == 'l' || side[0] == 'L');
    ResetPeaks();
    int fr = ml->Subscribe(MOD, ML_FRAME, (void*)&OnFrame);
    ml->Log(MOD, "panel: frame %s; keys %s (pages / hide), %s (tare), %s (record); %s side", fr ? "on" : "NOT AVAILABLE",
            g_key_panel, g_key_tare, g_key_rec, g_right ? "right" : "left");
}
