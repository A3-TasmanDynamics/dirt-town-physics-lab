// The diff lock's working, apart from the game so it can be tested on its own: a truck's driven wheels joined as its
// inter-axle lock and cross locks join them. physics_lab.c calls LockStep once in every physics step of the truck you
// drive, after the game has set the drive torque on its wheels and before it moves them, and LockSettle right after.
//
// How the real ones work (Australian tandem-drive guides, Volvo FM handbook), and so this one:
//  - it goes in at 40 km/h or less, with no wheel spinning and the load off the driveline (ease off the throttle);
//    until then it waits, switched on;
//  - in, the rear drive axles turn as one piece: no wheel can spin alone, and the truck pushes wide in a turn. A
//    driven front axle is tied to them by its middle only: its own diff stays open, so it still steers;
//  - switched off, it stays in until the wind-up in the shafts is gone (roll straight, ease off). The lock carries only
//    the difference between the wheels, so drive that all of them share does not hold it in;
//  - over 40 km/h it drops out the same way by itself, and goes in again once back at 35 with the switch still on.
#ifndef PHYSLAB_DIFFLOCK_H
#define PHYSLAB_DIFFLOCK_H
#include <math.h>
#include <string.h>

#define LOCK_MAXW 16
#define LOCK_MAX_V (40.0f / 3.6f)       // m/s: over it the lock is out
#define LOCK_BACK_V (35.0f / 3.6f)      // m/s: after dropping out for speed, back in under it
#define LOCK_AIR_S 0.25f                // s: what the air takes to push the collar over

typedef struct {                        // one driven wheel, this step
    int steered;                        // on a steered axle: joined by the axle's middle only
    float inertia, radius;              // kg m^2, m
    float load;                         // N on the ground, of the last step (0: in the air)
    float ground;                       // m/s of the ground under it, along its roll
    float spin, torque;                 // rad/s and N m: read, and changed while the lock is in
} LockWheel;

enum { LOCK_OUT, LOCK_WAIT, LOCK_IN, LOCK_WOUND };          // WOUND: to come out, held in by the load on it
enum { WAIT_NONE, WAIT_AIR, WAIT_SPEED, WAIT_SPIN, WAIT_LOAD };

typedef struct {
    int state, why;
    int fast;                           // dropped out for speed
    float ok_s;                         // how long the way in has been clear
    float shaft[LOCK_MAXW];             // N m the locked shafts pass to each wheel, over the drive's own
    float ran[LOCK_MAXW];               // rad/s each wheel ran off the shaft in the last step (LockSettle took it out)
} Lock;

static float LockMaxF(float a, float b) { return a > b ? a : b; }

// The speed all of them turn at once joined: the spin they have together, shared by inertia.
static float LockSpin(const LockWheel* w, int n) {
    float l = 0, i = 0;
    for (int k = 0; k < n; k++) l += w[k].inertia * w[k].spin, i += w[k].inertia;
    return i > 0 ? l / i : 0;
}

// How far wheel k is off the shaft: a rear wheel by its own spin, a steered one by its axle's middle.
static float LockOff(const LockWheel* w, int n, int k, float shaft) {
    if (!w[k].steered) return w[k].spin - shaft;
    float l = 0, i = 0;
    for (int j = 0; j < n; j++)
        if (w[j].steered) l += w[j].inertia * w[j].spin, i += w[j].inertia;
    return l / i - shaft;
}

static void LockStep(Lock* s, int want, LockWheel* w, int n, float dt) {
    if (n < 2 || n > LOCK_MAXW || !(dt > 0)) {
        memset(s, 0, sizeof *s);
        return;
    }
    float shaft = LockSpin(w, n), off[LOCK_MAXW], ran[LOCK_MAXW];
    float speed = 0, grip = 0, drive = 0, touching = 0;
    for (int k = 0; k < n; k++) {
        off[k] = LockOff(w, n, k, shaft);
        ran[k] = off[k] + s->ran[k];
        s->ran[k] = 0;
        grip += w[k].load * w[k].radius;
        drive += w[k].torque;
        if (w[k].load > 0) speed += w[k].ground, touching += 1;
    }
    speed = fabsf(touching > 0 ? speed / touching : shaft * w[0].radius);
    const float quiet = LockMaxF(800.0f, 0.05f * grip);     // N m: "the load is off"
    if (s->state == LOCK_OUT && want) s->state = LOCK_WAIT, s->ok_s = 0, s->fast = 0;
    if (s->state == LOCK_WAIT && !want) s->state = LOCK_OUT;
    if (s->state == LOCK_OUT) {
        s->why = WAIT_NONE;
        memset(s->shaft, 0, sizeof s->shaft);
        return;
    }
    if (s->state == LOCK_WAIT) {
        const float slip_ok = LockMaxF(0.6f, 0.2f * speed); // m/s: more is a wheel spinning (or two turning apart)
        int spin = 0;
        for (int k = 0; k < n; k++) {
            if (fabsf(off[k]) * w[k].radius > slip_ok) spin = 1;
            if (w[k].load > 0 && fabsf(w[k].spin * w[k].radius - w[k].ground) > slip_ok) spin = 1;
        }
        s->why = speed > (s->fast ? LOCK_BACK_V : LOCK_MAX_V) ? WAIT_SPEED : spin ? WAIT_SPIN
               : fabsf(drive) > quiet ? WAIT_LOAD : WAIT_AIR;
        s->ok_s = s->why == WAIT_AIR ? s->ok_s + dt : 0;
        if (s->ok_s < LOCK_AIR_S) return;
        s->state = LOCK_IN;
        s->fast = 0;
        memset(s->shaft, 0, sizeof s->shaft);
    }
    // In. What each wheel ran off the shaft in the last step is what the shaft must hold back in this one: the torque
    // that does it is kept and added to, so it settles where no wheel runs off at all, whatever its grip.
    s->why = WAIT_NONE;
    float wound = 0;
    for (int k = 0; k < n; k++) {
        s->shaft[k] = 0.98f * s->shaft[k] - 0.6f * w[k].inertia * ran[k] / dt;
        wound = LockMaxF(wound, fabsf(s->shaft[k]));
        w[k].spin -= off[k];
        w[k].torque += s->shaft[k];
    }
    if (speed > LOCK_MAX_V) s->fast = 1;
    if (!want || s->fast) {
        s->state = LOCK_WOUND;
        if (wound <= quiet) {
            s->state = want ? LOCK_WAIT : LOCK_OUT;
            s->why = want ? WAIT_SPEED : WAIT_NONE;
            s->ok_s = 0;
            memset(s->shaft, 0, sizeof s->shaft);
        }
    } else {
        s->state = LOCK_IN;
    }
}

// After the game has moved the wheels: each tyre has pulled at its own wheel, so they are put back on the shaft, and how
// far each ran off is kept for the next step's torque.
static void LockSettle(Lock* s, LockWheel* w, int n) {
    if ((s->state != LOCK_IN && s->state != LOCK_WOUND) || n < 2 || n > LOCK_MAXW) return;
    float shaft = LockSpin(w, n);
    for (int k = 0; k < n; k++) s->ran[k] = LockOff(w, n, k, shaft);
    for (int k = 0; k < n; k++) w[k].spin -= s->ran[k];
}
#endif
