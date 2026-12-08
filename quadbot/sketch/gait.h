// gait.h - procedural motions (walk, turn, wave, wiggle, shake_paw, pushup, bounce, nod,
// kick) as PURE functions:
//   time in -> 8 joint targets (calibrated joint degrees) out. No hardware calls, so this
//   file has no Arduino dependencies.
//
// Conventions (same as CAL[] and the poses in sketch.ino):
//   joint order   = joint index: 0 FL hip, 1 FL knee, 2 FR hip, 3 FR knee,
//                                4 RL hip, 5 RL knee, 6 RR hip, 7 RR knee (PCA channel: JOINT_CH)
//   joint degrees : + = toward the FRONT; hip 0 = upper leg straight down,
//                   knee 0 = lower leg in line with the upper leg.
//   front knees bend with the knee joint pointing forward  (knee < 0)
//   rear  knees bend with the knee joint pointing backward (knee > 0)
//   foot position : x forward, y down, mm, relative to the hip axis.
//
// The legs only swing fore/aft (no sideways joint), so:
//   - balance during a creep gait comes from shifting the body FORE/AFT ("sway") so the
//     centre of mass is inside the triangle of the three feet on the ground;
//   - turning is skid steering (left and right legs push in opposite directions).
//
// Walking is a placeholder: RQD2's RL policy (MJLab sim) will replace walkJoints() as the
// source of the 8 joint targets for straight walking. The sketch only needs "8 joint
// targets per GAIT_HZ tick", so keep that seam when swapping it.
#pragma once
#include <math.h>
#include "legs.h"          // leg prototype: lengths, GAIT_DEFAULT, motion constants

// Leg lengths L_UPPER / L_LOWER, GAIT_DEFAULT and every motion constant below (WAVE_*, PAW_*,
// WIGGLE_*, PUSH_*, BOUNCE_*, NOD_*, KICK_*) come from the selected legs_prototypeN.h (legs.h).

const float GAIT_HZ = 50.0f;   // motion targets are recomputed this often (= servo PWM rate)


// ---------------------------------------------------------------- helpers
inline float gClamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float gFrac(float v) { return v - floorf(v); }
inline float gSmooth(float s) { s = gClamp(s, 0, 1); return s * s * (3 - 2 * s); }   // 0..1 ease in/out
inline float gLerp(float a, float b, float s) { return a + (b - a) * s; }

// Foot (x, y) -> hip/knee joint degrees. Unreachable points are pulled onto the reachable
// circle (leg straight / folded), so the result is always finite; CAL limits clamp later.
inline void legIK(bool front, float x, float y, float &hipDeg, float &kneeDeg) {
  float d = sqrtf(x * x + y * y);
  d = gClamp(d, fabsf(L_UPPER - L_LOWER) + 1.0f, L_UPPER + L_LOWER - 0.01f);
  float phi = atan2f(x, y);                                       // foot direction from vertical
  float alpha = acosf(gClamp((L_UPPER * L_UPPER + d * d - L_LOWER * L_LOWER) / (2 * L_UPPER * d), -1, 1));
  float bend = (float)M_PI - acosf(gClamp((L_UPPER * L_UPPER + L_LOWER * L_LOWER - d * d) / (2 * L_UPPER * L_LOWER), -1, 1));
  float h = front ? phi + alpha : phi - alpha;
  float k = front ? -bend : bend;
  hipDeg = h * 57.29578f;
  kneeDeg = k * 57.29578f;
}

inline bool legIsFront(int leg) { return leg < 2; }        // legs: 0 FL, 1 FR, 2 RL, 3 RR
inline bool legIsLeft(int leg) { return leg == 0 || leg == 2; }

// 4 feet -> 8 joints
inline void feetToJoints(const float fx[4], const float fy[4], float j[8]) {
  for (int leg = 0; leg < 4; leg++) legIK(legIsFront(leg), fx[leg], fy[leg], j[2 * leg], j[2 * leg + 1]);
}

// The pose every motion starts and ends in: feet under the hips (+ bias) at walking height.
inline void homeJoints(const GaitParams &p, float j[8]) {
  float fx[4] = {p.bias, p.bias, p.bias, p.bias}, fy[4] = {p.height, p.height, p.height, p.height};
  feetToJoints(fx, fy, j);
}

// ---------------------------------------------------------------- walk / turn (creep gait)
// Leg order: RL, FL, RR, FR (lateral sequence) - front and rear alternate, so the body
// sways back (before a front leg lifts) and forward (before a rear leg lifts).
// Each quarter cycle: first `gap` of it all 4 feet are down and the body sways,
// then one leg swings while the other 3 push the body along.
const int SWING_QUARTER[4] = {1, 3, 0, 2};   // FL, FR, RL, RR -> quarter it swings in

inline float walkDuration(const GaitParams &p, int cycles) { return p.period * cycles; }

// strideL / strideR: mm per cycle for the left / right legs (+ = body moves forward).
//   walk forward: (+s, +s)  backward: (-s, -s)  turn right: (+s, -s)  turn left: (-s, +s)
// swayMm: p.sway for walking, p.turnSway for turning.
// Stride and lift ramp up over the first half cycle, sway and roll over the first all-feet-down window
// (12-08); all four ramp down over the last half cycle, so the motion starts and ends exactly
// at homeJoints().
inline void walkJoints(const GaitParams &p, float t, float dur, float strideL, float strideR, float swayMm, float j[8]) {
  float ramp = fminf(p.period * 0.5f, dur * 0.5f);
  float a = gSmooth(t / ramp) * gSmooth((dur - t) / ramp);   // 0 at both ends, 1 in between
  // Sway ramps in during the first all-feet-down window (not over half a cycle like the stride),
  // so the body is already shifted forward when RL (the first leg) lifts. Ramp-down unchanged.
  // (12-08: with `a` the first rear step had almost no sway -> rear legs dragged.)
  float swayRampIn = fmaxf(p.gap * p.period * 0.25f, 0.02f);
  float aSway = gSmooth(t / swayRampIn) * gSmooth((dur - t) / ramp);
  float ph = gFrac(t / p.period);
  float sw = (1 - p.gap) / 4;                                  // swing length, fraction of a cycle

  // Sway: + = feet forward relative to the hips = body (centre of mass) BACK.
  // Quarters 1 and 3 lift a front leg -> body back (+); quarters 0 and 2 a rear leg -> forward (-).
  int q = (int)floorf(ph * 4) % 4;
  float w = ph * 4 - floorf(ph * 4);
  float swayNow = (q % 2 == 1) ? swayMm : -swayMm;
  float swayPrev = -swayNow;
  float sway = aSway * gLerp(swayPrev, swayNow, gSmooth(w / p.gap));

  float fx[4], fy[4];
  for (int leg = 0; leg < 4; leg++) {
    float s = a * (legIsLeft(leg) ? strideL : strideR);
    float u = gFrac(ph - (SWING_QUARTER[leg] + p.gap) / 4);    // time since this leg's swing started
    float x, lift = 0;
    if (u < sw) {                                              // swing: back -> front, foot up
      float k = u / sw;
      x = -s / 2 + s * (0.5f - 0.5f * cosf((float)M_PI * k));
      lift = a * p.lift * sinf((float)M_PI * k);
    } else {                                                   // stance: front -> back, foot down
      float k = (u - sw) / (1 - sw);
      x = s / 2 - s * k;
    }
    fx[leg] = x + sway + p.bias;
    fy[leg] = p.height - lift - (legIsLeft(leg) ? 0 : aSway * p.roll);   // roll: right side lower, same envelope as sway
  }
  feetToJoints(fx, fy, j);
}

// ---------------------------------------------------------------- wave
// v3 (12-03, RQD2: v2 still fell onto FR). Balance on FL + RL + RR needs the centre of
// mass BEHIND the line FL foot -> RR foot. With the feet under the hips (v1/v2) that line
// runs through the middle of the body and the front-heavy robot tips forward. So, with all
// four feet down, slide them FORWARD under the body (front waveLean+4, rear waveLean) and
// crouch the rear: the body moves back and tilts back, the line moves ahead of the COM.
// Then raise FR (hip to its max), wave the lower leg, put it down, back to home.

inline float waveDuration(int times) { return 2 * WAVE_BASE_S + 2 * WAVE_LIFT_S + times * WAVE_ONE_S; }

// Lean-back base shared by wave and shake_paw: home -> base over WAVE_BASE_S, back to home
// over the last WAVE_BASE_S of `dur`. Also returns `base` (the FR joints are lifted from it).
inline void waveBaseJoints(const GaitParams &p, float t, float dur, float j[8], float base[8]) {
  float home[8];
  homeJoints(p, home);
  float fx[4] = {p.waveLean + 4, p.waveLean + 4, p.waveLean, p.waveLean};
  float fy[4] = {WAVE_FRONT_Y, WAVE_FRONT_Y, WAVE_REAR_Y, WAVE_REAR_Y};
  feetToJoints(fx, fy, base);
  float lean = gSmooth(t / WAVE_BASE_S) * gSmooth((dur - t) / WAVE_BASE_S);   // home -> base -> home
  base[1] += p.waveFlKnee;                     // FL knee: straighter (front knee is negative)
  for (int i = 0; i < 8; i++) j[i] = gLerp(home[i], base[i], lean);
}

inline void waveJoints(const GaitParams &p, float t, int times, float j[8]) {
  float dur = waveDuration(times);
  float base[8];
  waveBaseJoints(p, t, dur, j, base);

  float t0 = WAVE_BASE_S;                      // lift starts
  float t1 = t0 + WAVE_LIFT_S;                 // waving starts
  float t2 = t1 + times * WAVE_ONE_S;          // lowering starts
  float t3 = t2 + WAVE_LIFT_S;                 // FR is down again
  if (t <= t0 || t >= t3) return;
  float knee = WAVE_KNEE_A;
  if (t > t1 && t < t2) {                      // waving: A -> B -> A per wave
    float k = gFrac((t - t1) / WAVE_ONE_S);
    knee = gLerp(WAVE_KNEE_A, WAVE_KNEE_B, 0.5f - 0.5f * cosf(2 * (float)M_PI * k));
  }
  float up = t < t1 ? gSmooth((t - t0) / WAVE_LIFT_S) : (t > t2 ? 1 - gSmooth((t - t2) / WAVE_LIFT_S) : 1);
  j[2] = gLerp(base[2], WAVE_HIP, up);         // joints 2/3 = FR hip/knee
  j[3] = gLerp(base[3], knee, up);
}

// ---------------------------------------------------------------- shake_paw (12-05)
// Same lean-back base as wave, then FR is held out FORWARD with a nearly straight leg
// (hip 50 = CAL max, knee -5: paw ~60 mm ahead, ~17 mm up) and the hip shakes 50 <-> 38
// three times like a handshake. Wave lifts the same leg from the same base, so balance is
// the tested case. No count argument.

inline float pawDuration() { return 2 * WAVE_BASE_S + 2 * WAVE_LIFT_S + PAW_SHAKES * PAW_ONE_S; }

inline void pawJoints(const GaitParams &p, float t, float j[8]) {
  float dur = pawDuration();
  float base[8];
  waveBaseJoints(p, t, dur, j, base);
  float t0 = WAVE_BASE_S, t1 = t0 + WAVE_LIFT_S, t2 = t1 + PAW_SHAKES * PAW_ONE_S, t3 = t2 + WAVE_LIFT_S;
  if (t <= t0 || t >= t3) return;
  float hip = PAW_HIP_A;
  if (t > t1 && t < t2) {                      // shaking: A -> B -> A
    float k = gFrac((t - t1) / PAW_ONE_S);
    hip = gLerp(PAW_HIP_A, PAW_HIP_B, 0.5f - 0.5f * cosf(2 * (float)M_PI * k));
  }
  float up = t < t1 ? gSmooth((t - t0) / WAVE_LIFT_S) : (t > t2 ? 1 - gSmooth((t - t2) / WAVE_LIFT_S) : 1);
  j[2] = gLerp(base[2], hip, up);              // joints 2/3 = FR hip/knee
  j[3] = gLerp(base[3], PAW_KNEE, up);
}

// ---------------------------------------------------------------- wiggle
// Body shake: left side down / right side up and back (roll), with a little fore/aft
// twist (left feet forward, right feet back). The body first lowers a bit so the
// "up" side has room before the legs are straight.

inline float wiggleDuration(int times) { return 2 * WIGGLE_IN_S + times * WIGGLE_ONE_S; }

inline void wiggleJoints(const GaitParams &p, float t, int times, float j[8]) {
  float dur = wiggleDuration(times);
  float env = gSmooth(t / WIGGLE_IN_S) * gSmooth((dur - t) / WIGGLE_IN_S);
  float s = (t > WIGGLE_IN_S && t < dur - WIGGLE_IN_S) ? sinf(2 * (float)M_PI * (t - WIGGLE_IN_S) / WIGGLE_ONE_S) : 0;
  float fx[4], fy[4];
  for (int leg = 0; leg < 4; leg++) {
    float side = legIsLeft(leg) ? 1.0f : -1.0f;
    fx[leg] = p.bias + side * WIGGLE_DX_MM * s;
    fy[leg] = p.height - env * WIGGLE_DROP_MM + side * WIGGLE_DZ_MM * s;
  }
  feetToJoints(fx, fy, j);
}

// ---------------------------------------------------------------- pushup / bounce / nod (12-05)
// All four feet stay down under the hips (+ bias); only foot heights change, so these never
// need a balance shift. Lowest height ~70 mm: the front knee min (-65) keeps a foot >= ~69 mm
// from its hip. Widening that limit would make all three deeper.

// pushup: front body down (front feet 76 -> 70 mm), rear up a little (-> 79 mm) so the body
// tilts nose-down, hold, back up, short pause. Slower and deeper than nod.
const float PUSH_ONE_S = PUSH_DOWN_S + PUSH_HOLD_S + PUSH_UP_S + PUSH_PAUSE_S;

inline float pushupDuration(int times) { return times * PUSH_ONE_S; }

inline void pushupJoints(const GaitParams &p, float t, int times, float j[8]) {
  float k = fminf(t, pushupDuration(times) - 0.001f);
  k = k - PUSH_ONE_S * floorf(k / PUSH_ONE_S);             // time inside this pushup
  float s = 0;                                              // 0 = home, 1 = down
  if (k < PUSH_DOWN_S) s = gSmooth(k / PUSH_DOWN_S);
  else if (k < PUSH_DOWN_S + PUSH_HOLD_S) s = 1;
  else if (k < PUSH_DOWN_S + PUSH_HOLD_S + PUSH_UP_S) s = 1 - gSmooth((k - PUSH_DOWN_S - PUSH_HOLD_S) / PUSH_UP_S);
  if (t >= pushupDuration(times)) s = 0;
  float fx[4] = {p.bias, p.bias, p.bias, p.bias};
  float fy[4] = {gLerp(p.height, PUSH_FRONT_Y, s), gLerp(p.height, PUSH_FRONT_Y, s),
                 gLerp(p.height, PUSH_REAR_Y, s),  gLerp(p.height, PUSH_REAR_Y, s)};
  feetToJoints(fx, fy, j);
}

// bounce: whole body dips (all feet 76 -> 70 mm) and comes back up, once per BOUNCE_ONE_S.

inline float bounceDuration(int times) { return times * BOUNCE_ONE_S; }

inline void bounceJoints(const GaitParams &p, float t, int times, float j[8]) {
  float dur = bounceDuration(times);
  float s = t >= dur ? 0 : 0.5f - 0.5f * cosf(2 * (float)M_PI * t / BOUNCE_ONE_S);   // 0 -> 1 -> 0
  float y = gLerp(p.height, BOUNCE_LOW_Y, s);
  float fx[4] = {p.bias, p.bias, p.bias, p.bias}, fy[4] = {y, y, y, y};
  feetToJoints(fx, fy, j);
}

// nod: "yes" - body pitches nose down then nose up around home (front +-NOD_FRONT_MM,
// rear opposite +-NOD_REAR_MM), smooth start/end envelope.

inline float nodDuration(int times) { return times * NOD_ONE_S; }

inline void nodJoints(const GaitParams &p, float t, int times, float j[8]) {
  float dur = nodDuration(times);
  float env = gSmooth(t / NOD_EDGE_S) * gSmooth((dur - t) / NOD_EDGE_S);
  float s = t >= dur ? 0 : env * sinf(2 * (float)M_PI * t / NOD_ONE_S);   // + = nose down
  float fx[4] = {p.bias, p.bias, p.bias, p.bias};
  float fy[4] = {p.height - NOD_FRONT_MM * s, p.height - NOD_FRONT_MM * s,
                 p.height + NOD_REAR_MM * s,  p.height + NOD_REAR_MM * s};
  feetToJoints(fx, fy, j);
}

// ---------------------------------------------------------------- kick (12-05)
// Like a dog kicking dirt back with the rear-RIGHT leg. With RR up the robot stands on
// FL + FR + RL; the centre of mass must be in FRONT of the FR -> RL diagonal (which runs
// through the middle of the body), so first all four feet slide back KICK_SHIFT_MM (= body
// forward, like the walk's sway before a rear leg lifts, only bigger). Then RR tucks up
// under the body, kicks out backward (hip toward its min, knee nearly straight) and tucks
// again, `times` times; then it goes down and the body shifts back to home.

inline float kickDuration(int times) { return 2 * KICK_BASE_S + 2 * KICK_LIFT_S + times * KICK_ONE_S; }

inline void kickJoints(const GaitParams &p, float t, int times, float j[8]) {
  float dur = kickDuration(times);
  float home[8], base[8];
  homeJoints(p, home);
  float x = p.bias - KICK_SHIFT_MM;
  float fx[4] = {x, x, x, x}, fy[4] = {p.height, p.height, p.height, p.height};
  feetToJoints(fx, fy, base);
  float shift = gSmooth(t / KICK_BASE_S) * gSmooth((dur - t) / KICK_BASE_S);
  for (int i = 0; i < 8; i++) j[i] = gLerp(home[i], base[i], shift);

  float t0 = KICK_BASE_S, t1 = t0 + KICK_LIFT_S, t2 = t1 + times * KICK_ONE_S, t3 = t2 + KICK_LIFT_S;
  if (t <= t0 || t >= t3) return;
  float hip = KICK_TUCK_HIP, knee = KICK_TUCK_KNEE;
  if (t > t1 && t < t2) {                      // kicking: tuck -> out -> tuck
    float k = 0.5f - 0.5f * cosf(2 * (float)M_PI * gFrac((t - t1) / KICK_ONE_S));
    hip = gLerp(KICK_TUCK_HIP, KICK_OUT_HIP, k);
    knee = gLerp(KICK_TUCK_KNEE, KICK_OUT_KNEE, k);
  }
  float up = t < t1 ? gSmooth((t - t0) / KICK_LIFT_S) : (t > t2 ? 1 - gSmooth((t - t2) / KICK_LIFT_S) : 1);
  j[6] = gLerp(base[6], hip, up);              // joints 6/7 = RR hip/knee
  j[7] = gLerp(base[7], knee, up);
}
