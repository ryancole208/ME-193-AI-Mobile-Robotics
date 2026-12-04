// gait.h - procedural motions (walk, turn, wave, wiggle) as PURE functions:
//   time in -> 8 joint targets (calibrated joint degrees) out. No hardware calls, so this
//   file also compiles on the Linux side for tests (tests/gait_check.cpp).
//
// Conventions (same as CAL[] and the poses in sketch.ino):
//   joint order   = PCA channel: 0 FL hip, 1 FL knee, 2 FR hip, 3 FR knee,
//                                4 RL hip, 5 RL knee, 6 RR hip, 7 RR knee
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

// ---- geometry (RQD2, 12-03) ----
const float L_UPPER = 42.0f;   // mm, hip axis -> knee axis
const float L_LOWER = 40.0f;   // mm, knee axis -> foot tip   (max reach 82 mm)

const float GAIT_HZ = 50.0f;   // motion targets are recomputed this often (= servo PWM rate)

struct GaitParams {
  float period;   // s, one full gait cycle (every leg steps once) = one "step" for walk/turn
  float stride;   // mm, how far a foot travels per cycle
  float lift;     // mm, foot lift during swing
  float height;   // mm, hip height while walking (home pose of every motion)
  float sway;     // mm, fore/aft body shift before each leg lifts
  float gap;      // 0..1, part of each quarter cycle with all 4 feet down (sway happens here)
  float bias;     // mm, constant fore/aft offset of every foot (+ = feet forward = body/COM BACK).
                  //     The robot is front heavy (RQD2, 12-03), so a + bias moves the COM back
                  //     over the support feet. Part of the home pose, so all motions use it.
  float turnStride; // mm per cycle for each side when turning (skid steer; smaller than walking)
  float turnSway;   // mm, sway while turning (skid-steered feet make the support triangle smaller)
  float waveLean;   // mm, wave: how far the REAR feet move forward under the body (front feet +4)
  float waveFlKnee; // deg, wave: straighten the FL knee by this much while FR is up, so the FL
                    //      foot presses firmly on the floor (RQD2, 12-03: it bent too much)
};
// Defaults (42/40 mm links): P_STAND (hip 15 / knee -30) is ~79 mm high.
// Limits that bind: front knee min -65 -> foot no closer than ~69 mm to the hip (caps
// lift); leg straight at 82 mm (caps stride/2 + sway + bias at this height: ~30 mm at 76).
// motion_check (Bridge) verifies every motion stays inside CAL limits and under 180 deg/s.
// Knee speed is the other limit: near-straight legs need a big knee bend for a small
// lift, so the swing must be long enough to stay under the 180 deg/s slew cap.
// 12-03: period 2.4 / gap 0.3 / lift 8 / height 78 asked the knees for ~340 deg/s;
// these values peak at ~155 deg/s (motion_check). ~8 mm/s forward.
// 12-03 robot test: walk OK (slips - feet being redesigned), turn FELL (front heavy):
// added bias 4, turnStride 16 (was the walk stride 24), turnSway 10 (was 6) - untested.
// The bigger turn sway needs a longer all-feet-down window: period 3.0 -> 3.6, gap 0.15 -> 0.3
// (turn was ~273 deg/s, now ~150). ~6.7 mm/s forward.
//                                period stride lift height sway gap   bias turnStride turnSway
// Test 2 (12-03): turn worked but rocked a lot (fore/aft) -> turn_sway 10 -> 7, bias 4 -> 6.
// Test 3 (12-03): wave + turn work; FL foot lifted during the wave -> waveFlKnee 5.
//                                period stride lift height sway gap   bias turnStride turnSway waveLean waveFlKnee
const GaitParams GAIT_DEFAULT = {3.6f, 24.0f, 6.0f, 76.0f, 6.0f, 0.30f, 6.0f, 16.0f, 7.0f, 18.0f, 5.0f};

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
// Stride, lift and sway ramp up over the first half cycle and down over the last, so
// the motion starts and ends exactly at homeJoints().
inline void walkJoints(const GaitParams &p, float t, float dur, float strideL, float strideR, float swayMm, float j[8]) {
  float ramp = fminf(p.period * 0.5f, dur * 0.5f);
  float a = gSmooth(t / ramp) * gSmooth((dur - t) / ramp);   // 0 at both ends, 1 in between
  float ph = gFrac(t / p.period);
  float sw = (1 - p.gap) / 4;                                  // swing length, fraction of a cycle

  // Sway: + = feet forward relative to the hips = body (centre of mass) BACK.
  // Quarters 1 and 3 lift a front leg -> body back (+); quarters 0 and 2 a rear leg -> forward (-).
  int q = (int)floorf(ph * 4) % 4;
  float w = ph * 4 - floorf(ph * 4);
  float swayNow = (q % 2 == 1) ? swayMm : -swayMm;
  float swayPrev = -swayNow;
  float sway = a * gLerp(swayPrev, swayNow, gSmooth(w / p.gap));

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
    fy[leg] = p.height - lift;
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
const float WAVE_FRONT_Y = 72.0f, WAVE_REAR_Y = 64.0f;   // mm hip height front / rear (rear knee max 75)
const float WAVE_BASE_S = 1.2f, WAVE_LIFT_S = 0.6f, WAVE_ONE_S = 1.1f;
const float WAVE_HIP = 50.0f;                  // FR hip while raised (= CAL max of the front hip)
const float WAVE_KNEE_A = -45.0f, WAVE_KNEE_B = 10.0f;   // lower leg swings between these

inline float waveDuration(int times) { return 2 * WAVE_BASE_S + 2 * WAVE_LIFT_S + times * WAVE_ONE_S; }

inline void waveJoints(const GaitParams &p, float t, int times, float j[8]) {
  float dur = waveDuration(times);
  float home[8], base[8];
  homeJoints(p, home);
  float fx[4] = {p.waveLean + 4, p.waveLean + 4, p.waveLean, p.waveLean};
  float fy[4] = {WAVE_FRONT_Y, WAVE_FRONT_Y, WAVE_REAR_Y, WAVE_REAR_Y};
  feetToJoints(fx, fy, base);
  float lean = gSmooth(t / WAVE_BASE_S) * gSmooth((dur - t) / WAVE_BASE_S);   // home -> base -> home
  base[1] += p.waveFlKnee;                     // FL knee: straighter (front knee is negative)
  for (int i = 0; i < 8; i++) j[i] = gLerp(home[i], base[i], lean);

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
  j[2] = gLerp(base[2], WAVE_HIP, up);         // ch 2/3 = FR hip/knee
  j[3] = gLerp(base[3], knee, up);
}

// ---------------------------------------------------------------- wiggle
// Body shake: left side down / right side up and back (roll), with a little fore/aft
// twist (left feet forward, right feet back). The body first lowers a bit so the
// "up" side has room before the legs are straight.
const float WIGGLE_IN_S = 0.4f, WIGGLE_ONE_S = 0.8f;
const float WIGGLE_DROP_MM = 2.0f, WIGGLE_DZ_MM = 4.0f, WIGGLE_DX_MM = 8.0f;   // low side >= ~70 mm (front knee -65)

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
