// legs_prototype2.h - PROTOTYPE 2 legs: 67.2 / 53.134 mm links (RQD2, 12-07).
// Select with `#define LEGS 2` in sketch.ino. Included by legs.h only.
//
// How these were made from prototype1 (12-07): the new legs are ~1.47x longer (max reach
// 120.3 mm vs 82 mm) with nearly the same upper/lower ratio, so
//   - every HEIGHT (walking height, pose foot heights, wave/pushup/bounce heights, lift)
//     is prototype1 x 1.467 (lift 6 -> 9, rounded), which keeps the joint angles close to
//     the ones tested on the robot;
//   - every FORE/AFT amount (stride, sway, bias, turn stride/sway, wave lean, kick shift,
//     wiggle/nod amplitudes) stays in mm: those depend on the body, which did not change;
//   - timings are unchanged;
//   - the poses are prototype1's foot positions (x same, height x 1.467) through the new IK.
// Why prototype1 numbers fell over with these legs: home height 76 mm needs ~103 deg of
// knee bend with the new links, far past the -65 / +75 knee limits, so every knee was
// clamped and the feet were not where the gait math put them.
// v1 (12-07, height 110) robot test: stand + sit held, but in walk / wiggle / wave / shake_paw
// the REAR-LEFT servo sagged and the robot fell (to the left). Cause: knee torque = leg load x
// sideways distance knee <-> foot ("lever"). Rear knee lever at height 110 was 26.6 mm, the
// old robot's 18.0 (stand at 116 mm, which held: 18.2). v2 (12-07): everything taller.
//   walk/turn: height 110 -> 116 (= stand, rear lever 18.2 = prototype1), lift 9 -> 7,
//              period 3.6 -> 4.2 s (near-straight knees need more time per mm of lift);
//   wave/shake_paw base 105/94 -> 117/110 (rear lever 35 -> 30 mm; prototype1 wave: 32);
//   wiggle dip stays 2 mm, roll 4 -> 3 mm; pushup 101/115 -> 107/118; bounce 101 -> 108;
//   nod 4/2 -> 3/1.5 mm (legs near straight at the top).
// Checked (Python port of the gait math): every motion inside the CAL limits below, peak
// 157 deg/s (wave/kick; walk 151), start/end exactly at home. v2 not yet run on the robot.
#pragma once

// ---- geometry (RQD2, 12-07) ----
const float L_UPPER = 67.2f;     // mm, hip axis -> knee axis
const float L_LOWER = 53.134f;   // mm, knee axis -> foot tip   (max reach 120.3 mm)

// ---- joint calibration (servo_deg = 90 + offset + dir * joint_deg; see sketch.ino) ----
// Offsets + directions: same servos and horns as prototype1 (RQD2, 12-07), copied unchanged.
// Limits: prototype1's, except the knees' bending side widened (RQD2 OK'd widening as needed,
// he checks clearance on the robot): front knee min -65 -> -75, rear knee max 75 -> 80.
// The walk/pushup/bounce front knees reach -66 and the wave rear knees 75.4 at these
// heights. Servo stays inside 15..173 deg at every limit, except the front knee max 75
// (12-07, RQD2's lie_down): front-right knee servo 3 deg, front-left 165 deg.
const JointCal CAL[N_JOINTS] = {
  // offset, dir, min, max          joint index (PCA channel: JOINT_CH in sketch.ino)
  {   8, -1,  -45,  50},         // 0 front-left hip
  {   0, +1,  -75,  75},         // 1 front-left knee  (prototype1 min -65; max 60 before 12-07 lie_down)
  {  -3, +1,  -45,  50},         // 2 front-right hip
  { -12, -1,  -75,  75},         // 3 front-right knee (prototype1 min -65; max 60 before 12-07 lie_down)
  {   7, -1,  -50,  45},         // 4 rear-left hip
  {   3, +1,  -60,  80},         // 5 rear-left knee   (prototype1 max 75; 80 = servo 173 deg)
  {  -9, +1,  -50,  45},         // 6 rear-right hip
  {   7, -1,  -60,  80},         // 7 rear-right knee  (prototype1 max 75)
};

// ---- poses (joint deg; see the poses section in sketch.ino) ----
// Prototype1's foot positions, heights x 1.467, through the new IK. Hip heights in ( ).
// Feet stay under the hips (within ~2 mm) for stand / crouch / sit, as in prototype1.
const Pose P_STAND   = { 14, -30, -14,  30};   // feet under hips (116 mm)
const Pose P_CROUCH  = { 27, -60, -27,  60};   // all legs folded, feet under hips (104 mm)
// Backup before RQD2's hand-tuned sit / lie_down (12-07). To go back, put these numbers in again:
//   P_SIT = {  5, -10, -31,  71};   // front nearly straight (120), rear crouched (99)
//   P_LIE = { 43, -70, -43,  70};   // lowest pose: feet 22 mm out front / back (96 mm)
// 12-07: hand-tuned by RQD2 on the robot with tools/pose_tune.py (saved in tools/poses.json).
// CAL front knee max 60 -> 75 was for the tuned lie_down (+75); kept after reverting it (RQD2).
// RQD2's hand-tuned sit {-20, -10, -25, 71} (12-07) reverted to the original at RQD2's request (12-07, Session 9).
const Pose P_SIT     = {  5, -10, -31,  71};   // front nearly straight (120), rear crouched (99)
// RQD2's lie_down tries (12-07), all reverted: it couldn't get up from them (even rear-first via sit):
//   {43, 75, 23, 70} (rested on the rear knees) -> {43, 75, 23, 65} -> {38, 70, 18, 60}
const Pose P_LIE     = { 43, -70, -43,  70};   // original: lowest pose, feet 22 mm out front / back (96 mm)
const Pose P_BOW     = { 27, -60, -5,   10};   // front crouched (104), rear nearly straight (120)
const Pose P_STRETCH = { 27, -60, -14,  30};   // front low first (104)...
const Pose P_REACH   = { 39, -64, -14,  30};   // ...then front feet slide forward 19 mm (100)

// ---- gait defaults ----
// v1 (12-07): {3.6, 24, 9, 110, ...} - rear-left knee sagged (see top). v2: height 116 = stand,
// lift 7, period 4.2 s (~5.7 mm/s). Lower = more knee torque; above 116 the walk needs
// > 180 deg/s at the knees (motion_check). Lift 8 also fits at period 4.8.
// v3 (12-08): rear legs dragged - bias +6 (prototype1 front-heavy fix) cancelled the forward sway
// before each rear step. bias 6 -> 0, sway 6 -> 10, turnSway 7 -> 10. v2 was
//   {4.2f, 24.0f, 7.0f, 116.0f, 6.0f, 0.30f, 6.0f, 16.0f, 7.0f, 18.0f, 5.0f}.
// Support-triangle margin (COM at the hip midpoint), first / steady rear step: -2.7 / 0.7 mm -> 5.7 / 6.4 mm
// (with gait.h's faster sway ramp-in). bias is in homeJoints() too: all motions now start with feet under the hips.
// v4 (12-08, tuned live on the robot by RQD2, walks without slipping): v3 balanced fore/aft but the rear
// feet scraped and the robot rolled toward a lifted LEFT leg (FR, then RR, unloaded and slid). It stands
// ~1.2 deg left side down (imu_watch, both directions on the floor). period 4.2 -> 5.0, lift 7 -> 9,
// sway 10 -> 13, bias 0 -> -1, new roll 2 (right feet 2 mm higher during walk/turn: body leans right).
// v3 was {4.2f, 24.0f, 7.0f, 116.0f, 10.0f, 0.30f, 0.0f, 16.0f, 10.0f, 18.0f, 5.0f} (roll 0).
// Port: steady margins FL/FR/RL/RR 4.6/5.0/5.7/6.1 mm (COM 2.4 mm left assumed); MCU motion_check peak 172 deg/s.
//                                period stride lift height sway gap   bias turnStride turnSway waveLean waveFlKnee roll
const GaitParams GAIT_DEFAULT = {5.0f, 24.0f, 9.0f, 116.0f, 13.0f, 0.30f, -1.0f, 16.0f, 10.0f, 18.0f, 5.0f, 2.0f};
const float GAIT_HEIGHT_MIN = 106.0f, GAIT_HEIGHT_MAX = 116.0f;   // gait_set height range (mm)

// ---- motion constants (what they do: see gait.h) ----
const float WAVE_FRONT_Y = 117.0f, WAVE_REAR_Y = 110.0f; // mm hip height front / rear (v1 105 / 94; prototype1 72 / 64)
const float WAVE_BASE_S = 1.2f, WAVE_LIFT_S = 0.6f, WAVE_ONE_S = 1.1f;
const float WAVE_HIP = 50.0f;                  // FR hip while raised (= CAL max of the front hip)
const float WAVE_KNEE_A = -45.0f, WAVE_KNEE_B = 10.0f;   // lower leg swings between these
const float PAW_HIP_A = 50.0f, PAW_HIP_B = 38.0f, PAW_KNEE = -5.0f;
const float PAW_ONE_S = 0.5f;
const int   PAW_SHAKES = 3;
const float WIGGLE_IN_S = 0.4f, WIGGLE_ONE_S = 0.8f;
const float WIGGLE_DROP_MM = 2.0f, WIGGLE_DZ_MM = 3.0f, WIGGLE_DX_MM = 8.0f;   // roll 4 -> 3 mm (v2: legs near straight at 116)
const float PUSH_DOWN_S = 0.6f, PUSH_HOLD_S = 0.3f, PUSH_UP_S = 0.6f, PUSH_PAUSE_S = 0.2f;
const float PUSH_FRONT_Y = 107.0f, PUSH_REAR_Y = 118.0f;   // v1 101 / 115; prototype1 70 / 79
const float BOUNCE_ONE_S = 0.6f, BOUNCE_LOW_Y = 108.0f;    // v1 101; prototype1 70
const float NOD_ONE_S = 1.0f, NOD_EDGE_S = 0.3f, NOD_FRONT_MM = 3.0f, NOD_REAR_MM = 1.5f;   // v1 4 / 2 (legs near straight at 116)
const float KICK_SHIFT_MM = 12.0f;             // body shift: same as prototype1
const float KICK_BASE_S = 0.8f, KICK_LIFT_S = 0.5f, KICK_ONE_S = 1.0f;
const float KICK_TUCK_HIP = -10.0f, KICK_TUCK_KNEE = 65.0f;   // foot up ~19 mm at height 116, under the body
const float KICK_OUT_HIP = -45.0f, KICK_OUT_KNEE = 15.0f;     // leg out backward, foot ~22 mm up (rear hip min -50)
