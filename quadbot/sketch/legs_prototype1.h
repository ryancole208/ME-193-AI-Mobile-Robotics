// legs_prototype1.h - PROTOTYPE 1 legs: 42 / 40 mm links (saved 12-07, RQD2).
// The numbers the robot used in Sessions 3-6 (12-03..12-05), unchanged: all poses, walk,
// turn, wave, wiggle tested on the robot; pushup/bounce/nod/kick/shake_paw checked with
// motion_check only. Select with `#define LEGS 1` in sketch.ino. Included by legs.h only.
#pragma once

// ---- geometry (RQD2, 12-03) ----
const float L_UPPER = 42.0f;   // mm, hip axis -> knee axis
const float L_LOWER = 40.0f;   // mm, knee axis -> foot tip   (max reach 82 mm)

// ---- joint calibration (servo_deg = 90 + offset + dir * joint_deg; see sketch.ino) ----
// Offsets: calibrate.py offset, 12-03 evening (FL horns refitted first). Only the offsets
// come from tools/calibration.json - its limits are the old defaults, the ones here are wider.
const JointCal CAL[N_JOINTS] = {
  // offset, dir, min, max          joint index (PCA channel: JOINT_CH below)
  {   8, -1,  -45,  50},         // 0 front-left hip   (max was 45; 50 for lie_down, 12-03)
  {   0, +1,  -65,  60},         // 1 front-left knee  (min was -60; -65 for lie_down, 12-03)
  {  -3, +1,  -45,  50},         // 2 front-right hip  (max was 45; 50 for lie_down, 12-03)
  { -12, -1,  -65,  60},         // 3 front-right knee (min was -60; -65 for lie_down, 12-03) - offset > half a tooth: horn probably 1 tooth off
  {   7, -1,  -50,  45},         // 4 rear-left hip    (min was -45; -50 for lie_down, 12-03)
  {   3, +1,  -60,  75},         // 5 rear-left knee   (max was 60; 75 for a deeper sit, 12-03)
  {  -9, +1,  -50,  45},         // 6 rear-right hip   (min was -45; -50 for lie_down, 12-03)
  {   7, -1,  -60,  75},         // 7 rear-right knee  (max was 60; 75 for a deeper sit, 12-03)
};

// ---- poses (joint deg; see the poses section in sketch.ino) ----
// FIRST GUESSES (Session 3a) - tune on the real robot.
// v2 (12-03): every weight-bearing leg keeps knee = -2 x hip (foot under the hip), so
// the hips carry almost no torque - v1 sit had the rear feet behind the hips and the
// MG90S rear hips could not lift the body back up. Lowest such pose within the limits
// is hip 30 / knee 60 (crouch).
const Pose P_STAND   = { 15, -30, -15,  30};   // slight bend, feet under hips
const Pose P_CROUCH  = { 30, -60, -30,  60};   // all legs folded, feet under hips
const Pose P_SIT     = {  5, -10, -35,  70};   // front nearly straight, rear crouched
                                               // (orig 12-03: {5, -10, -30, 60}; rear knee +10, then rear hips +5 for a clearer sit)
const Pose P_LIE     = { 50, -65, -50,  65};   // lowest pose; rear-LEFT hip gets +5 trim (setPoseTargets)
                                               // (orig 12-03: P_LIE = P_CROUCH = {30, -60, -30, 60};
                                               //  then {40, -60, -40, 60}; then this)
const Pose P_BOW     = { 30, -60, -5,   10};   // front crouched, rear nearly straight
const Pose P_STRETCH = { 30, -60, -15,  30};   // front low first...
const Pose P_REACH   = { 45, -60, -15,  30};   // ...then front feet slide forward

// ---- gait defaults ----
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
const float GAIT_HEIGHT_MIN = 60.0f, GAIT_HEIGHT_MAX = 81.0f;   // gait_set height range (mm)

// ---- motion constants (what they do: see gait.h) ----
const float WAVE_FRONT_Y = 72.0f, WAVE_REAR_Y = 64.0f;   // mm hip height front / rear (rear knee max 75)
const float WAVE_BASE_S = 1.2f, WAVE_LIFT_S = 0.6f, WAVE_ONE_S = 1.1f;
const float WAVE_HIP = 50.0f;                  // FR hip while raised (= CAL max of the front hip)
const float WAVE_KNEE_A = -45.0f, WAVE_KNEE_B = 10.0f;   // lower leg swings between these
const float PAW_HIP_A = 50.0f, PAW_HIP_B = 38.0f, PAW_KNEE = -5.0f;
const float PAW_ONE_S = 0.5f;
const int   PAW_SHAKES = 3;
const float WIGGLE_IN_S = 0.4f, WIGGLE_ONE_S = 0.8f;
const float WIGGLE_DROP_MM = 2.0f, WIGGLE_DZ_MM = 4.0f, WIGGLE_DX_MM = 8.0f;   // low side >= ~70 mm (front knee -65)
const float PUSH_DOWN_S = 0.6f, PUSH_HOLD_S = 0.3f, PUSH_UP_S = 0.6f, PUSH_PAUSE_S = 0.2f;
const float PUSH_FRONT_Y = 70.0f, PUSH_REAR_Y = 79.0f;
const float BOUNCE_ONE_S = 0.6f, BOUNCE_LOW_Y = 70.0f;
const float NOD_ONE_S = 1.0f, NOD_EDGE_S = 0.3f, NOD_FRONT_MM = 4.0f, NOD_REAR_MM = 2.0f;   // front 5 mm peaked at 168 deg/s (legs near straight at the top)
const float KICK_SHIFT_MM = 12.0f;
const float KICK_BASE_S = 0.8f, KICK_LIFT_S = 0.5f, KICK_ONE_S = 1.0f;
const float KICK_TUCK_HIP = -10.0f, KICK_TUCK_KNEE = 65.0f;   // foot up ~18 mm, under the body
const float KICK_OUT_HIP = -45.0f, KICK_OUT_KNEE = 15.0f;     // leg out backward (rear hip min -50)

