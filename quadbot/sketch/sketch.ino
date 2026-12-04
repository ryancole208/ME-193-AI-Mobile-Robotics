// Quadbot - MCU side. Session 3: calibrated joint layer (clamp + slew + staggered enable).
//
// Joint API (calibrated, clamped, slew-limited - use these for all motion):
//   joints_enable()     -> staggered turn-on of limp joints at their targets (boot: neutral)
//   set_joint(j, deg)   -> move joint j (0-7 = channel) toward deg, clamped to limits
//   set_slew(deg_per_s) -> joint speed limit (default 60, max 180)
//   joints_state()      -> "moving=yes|no j0=.. ... j7=.."
//   skill(name)         -> start stand / sit / lie_down / bow / stretch (non-blocking)
//   skill_state()       -> "running <name>" | "idle posture=<..>"
//
// Pipeline API (python/mcu.py BridgeMCU; Session 3 task 6):
//   run_skill(name, arg, n) -> "started <name>" | "error: ..."   non-blocking; Python polls skill_state
//       poses: stand sit lie_down bow stretch
//       walk (arg forward|backward, n steps 1-10)   turn (arg left|right, n steps 1-10)
//       wave (n 1-3)   wiggle (n 1-3)   show_text (arg = text, max 20 chars; LED matrix)
//   halt()                  -> stop the running skill, freeze in place, then sit (no-op if all limp)
//   get_state()             -> JSON {"posture","moving","skill","imu","pitch","roll","upright"}
// Heartbeat (safety rule 6): any of the calls above, skill/skill_state/joints_state/set_joint or
// ping counts as "Python alive". Moving and nothing heard for > 5 s -> sit.
//
// Motion tuning / checks (sketch/gait.h):
//   gait_get()            -> current gait parameters
//   gait_set(name, value) -> period (s) | stride | lift | height | sway | bias | turn_stride | turn_sway | wave_lean (mm)
//                            | wave_fl_knee (deg)
//                            | gap (0-1) | reset; not while moving
//   motion_check(name, n) -> runs a motion's math WITHOUT moving: per-joint range vs CAL limits,
//                            max joint speed vs the 180 deg/s cap, start/end vs home
//
// Diagnostics below bypass the calibration (raw servo degrees) and release that joint:
//
// Bridge functions (all via provide_safe, so they run in loop() and can use I2C):
//   ping(int n)        -> "pong n=<n> t=<millis>"      Bridge round-trip test
//   hw_status()        -> I2C scan + PCA9685/MPU-6050 found?
//   get_imu()          -> "pitch=.. roll=.." (accelerometer only; filter comes in Session 3)
//   servo_test(int ch) -> starts a slow sweep 90 -> 60 -> 120 -> 90 deg on one channel,
//                         then HOLDS 90 deg (used by tools/mount_servos.py to fit horns)
//   servo_busy()       -> "yes" while a sweep is running, else "no"
//   servo_off(int ch)  -> that channel full-off (servo limp)
//   servos_all_off()   -> every channel full-off, any sweep cancelled
//
// PCA9685 and MPU-6050 are driven with raw register writes over Wire (header SDA/SCL),
// so no third-party library has to work on the Zephyr core.
// At boot every servo output is OFF (limp) - nothing moves until Python asks.

#include <Arduino_RouterBridge.h>
#include <Wire.h>
#include "gait.h"          // walk / turn / wave / wiggle math (pure functions)
#include "matrix_text.h"   // non-blocking scrolling text on the LED matrix

#define I2C Wire              // header SDA/SCL: PCA9685. Qwiic connector would be Wire1.
#define IMU_BUS Wire2         // A4 (SDA) / A5 (SCL): MPU-6050 on its own bus (12-03: on the shared
                              // header bus it ACKed writes but ignored them; never woke up)
#define USE_MPU 1             // 0 = never touch the MPU-6050
const uint8_t MPU_ADDR = 0x68;

// Types used in function signatures must be declared before the first function
// (the Arduino build inserts prototypes there). Used in the poses section.
struct Pose { int8_t fh, fk, rh, rk; };          // front (hip, knee), rear (hip, knee), joint deg
struct Keyframe { const Pose *pose; uint16_t holdMs; };
struct Skill { const char *name; Keyframe kf[4]; uint8_t n; };
enum MotionKind { MO_NONE, MO_WALK, MO_TURN, MO_WAVE, MO_WIGGLE };   // motions section

// The MPU-6050 address lives on IMU_BUS, everything else on the header bus.
TwoWire &busFor(uint8_t addr) { return addr == MPU_ADDR ? IMU_BUS : I2C; }

// ---------------------------------------------------------------- PCA9685
const uint8_t PCA_ADDR = 0x57;         // replacement board (Session 3) has A0,A1,A2,A4 set. First board was 0x40.
bool pcaOk = false;

bool i2cWrite(uint8_t addr, uint8_t reg, uint8_t val) {
  TwoWire &w = busFor(addr);
  w.beginTransmission(addr);
  w.write(reg);
  w.write(val);
  return w.endTransmission() == 0;
}

// Probe with a 1-byte write (register pointer 0x00 - harmless for PCA9685 and MPU-6050).
// (A real write is a safer presence test than a zero-length one on the Zephyr driver.)
bool i2cProbe(uint8_t addr) {
  TwoWire &w = busFor(addr);
  w.beginTransmission(addr);
  w.write(0x00);
  return w.endTransmission() == 0;
}

// 50 Hz: prescale = round(25 MHz / (4096 * 50)) - 1 = 121 (internal oscillator, +-~5%)
bool pcaBegin() {
  if (!i2cProbe(PCA_ADDR)) return false;
  i2cWrite(PCA_ADDR, 0x00, 0x10);        // MODE1: sleep (prescale can only change while asleep)
  i2cWrite(PCA_ADDR, 0xFE, 121);         // PRE_SCALE
  i2cWrite(PCA_ADDR, 0x01, 0x04);        // MODE2: totem-pole outputs
  i2cWrite(PCA_ADDR, 0xFA, 0x00);        // ALL_LED_ON  = 0
  i2cWrite(PCA_ADDR, 0xFB, 0x00);
  i2cWrite(PCA_ADDR, 0xFC, 0x00);        // ALL_LED_OFF = full-off bit -> all servos limp
  i2cWrite(PCA_ADDR, 0xFD, 0x10);
  i2cWrite(PCA_ADDR, 0x00, 0x20);        // MODE1: wake, register auto-increment
  delay(1);                              // oscillator start-up (needs 500 us)
  return true;
}

// Pulse width in microseconds on one channel (period = 20000 us = 4096 ticks).
void pcaPulseUs(uint8_t ch, uint16_t us) {
  uint16_t off = (uint32_t)us * 4096UL / 20000UL;
  I2C.beginTransmission(PCA_ADDR);
  I2C.write(0x06 + 4 * ch);              // LEDn_ON_L
  I2C.write(0); I2C.write(0);            // ON at tick 0
  I2C.write(off & 0xFF); I2C.write(off >> 8);
  I2C.endTransmission();
}

// Channel full-off (no pulses -> servo goes limp).
void pcaOff(uint8_t ch) {
  I2C.beginTransmission(PCA_ADDR);
  I2C.write(0x06 + 4 * ch);              // LEDn_ON_L
  I2C.write(0); I2C.write(0);
  I2C.write(0); I2C.write(0x10);         // LEDn_OFF_H bit 4 = full-off
  I2C.endTransmission();
}

// Angle -> pulse. 600-2400 us over 0-180 deg, 1500 us = 90 deg  [VERIFY per servo]
uint16_t degToUs(float deg) {
  deg = constrain(deg, 0.0f, 180.0f);
  return (uint16_t)(600.0f + deg * 10.0f);
}

// ---------------------------------------------------------------- MPU-6050
bool mpuOk = false;

int i2cReadReg(int addr, int reg);      // defined further down

// Reset + wake, then READ BACK PWR_MGMT_1: true only if the chip is really awake.
// (Session 3: a single wake write at boot did not take - the chip stayed in sleep
// (0x6B = 0x40) and every accel register read 0. Reset first, like silly-walk-sim.)
bool mpuBegin() {
  if (!i2cProbe(MPU_ADDR)) return false;
  i2cWrite(MPU_ADDR, 0x6B, 0x80);        // PWR_MGMT_1: device reset
  delay(100);
  // After a reset the chip ignores I2C for a while (>100 ms seen): keep trying the
  // wake write until it reads back, up to ~1 s.
  bool awake = false;
  for (int i = 0; i < 50 && !awake; i++) {
    i2cWrite(MPU_ADDR, 0x6B, 0x01);      // PWR_MGMT_1: wake, gyro-X PLL clock
    delay(20);
    awake = i2cReadReg(MPU_ADDR, 0x6B) == 0x01;
  }
  if (!awake) return false;
  i2cWrite(MPU_ADDR, 0x1A, 0x03);        // CONFIG: ~44 Hz low-pass
  i2cWrite(MPU_ADDR, 0x1C, 0x00);        // ACCEL_CONFIG: +-2 g
  return true;
}

// True if the MPU-6050 is awake; re-initialises it if it was reset/asleep.
bool mpuReady() {
  if (!USE_MPU) return false;
  if (mpuOk && i2cReadReg(MPU_ADDR, 0x6B) == 0x01) return true;
  mpuOk = mpuBegin();
  return mpuOk;
}

// Accelerometer-only pitch/roll in degrees (fine while standing still).
bool mpuPitchRoll(float &pitch, float &roll) {
  IMU_BUS.beginTransmission(MPU_ADDR);
  IMU_BUS.write(0x3B);                   // ACCEL_XOUT_H
  if (IMU_BUS.endTransmission(false) != 0) return false;
  if (IMU_BUS.requestFrom(MPU_ADDR, (uint8_t)6) != 6) return false;
  int16_t ax = (IMU_BUS.read() << 8) | IMU_BUS.read();
  int16_t ay = (IMU_BUS.read() << 8) | IMU_BUS.read();
  int16_t az = (IMU_BUS.read() << 8) | IMU_BUS.read();
  roll  = atan2f(ay, az) * 57.2958f;
  pitch = atan2f(-ax, sqrtf((float)ay * ay + (float)az * az)) * 57.2958f;
  return true;
}

// ---------------------------------------------------------------- servo sweep test
// Non-blocking: loop() moves the angle toward the next target at a limited speed.
const float SWEEP_TARGETS[] = {90, 60, 120, 90};
const int   N_TARGETS = 4;
const float SLEW_DEG_PER_S = 30;         // slow on purpose
int   sweepCh = -1;                      // -1 = no test running
int   sweepIdx = 0;
float sweepDeg = 90;
unsigned long lastStepMs = 0;

void sweepUpdate() {
  if (sweepCh < 0 || millis() - lastStepMs < 20) return;   // 50 Hz update
  lastStepMs = millis();
  float target = SWEEP_TARGETS[sweepIdx];
  float maxStep = SLEW_DEG_PER_S * 0.02f;
  float err = target - sweepDeg;
  sweepDeg += constrain(err, -maxStep, maxStep);
  pcaPulseUs(sweepCh, degToUs(sweepDeg));
  if (fabsf(target - sweepDeg) < 0.01f) {
    Monitor.print("sweep reached "); Monitor.println(target);
    if (++sweepIdx >= N_TARGETS) sweepCh = -1;  // done; servo holds 90 deg
  }
}

// ---------------------------------------------------------------- joints (calibrated)
// Every motion goes through here (the diagnostics above/below are the only exception).
//   servo_deg = 90 + offset + direction * joint_deg
//   joint_deg = 0: hip = upper leg straight down, knee = lower leg in line with it (straight leg)
//   (spec said knee 0 = 90 deg bend; the real horns give a straight leg at 90 - Session 3a)
//   joint_deg > 0: hip/knee swings the leg/foot toward the FRONT of the robot
// Every target is clamped to [min_deg, max_deg]; every joint moves at most
// slewDegPerS (caps current peaks on the AAA pack).
// Table from tools/calibrate.py quick (Session 3a, 12-03): offsets 0, default limits.
struct JointCal { int8_t offset, dir, minDeg, maxDeg; };
const int N_JOINTS = 8;
// Offsets: calibrate.py offset, 12-03 evening (FL horns refitted first). Only the offsets
// come from tools/calibration.json - its limits are the old defaults, the ones here are wider.
const JointCal CAL[N_JOINTS] = {
  // offset, dir, min, max          ch joint
  {   8, -1,  -45,  50},         // 0 front-left hip   (max was 45; 50 for lie_down, 12-03)
  {   0, +1,  -65,  60},         // 1 front-left knee  (min was -60; -65 for lie_down, 12-03)
  {  -3, +1,  -45,  50},         // 2 front-right hip  (max was 45; 50 for lie_down, 12-03)
  { -12, -1,  -65,  60},         // 3 front-right knee (min was -60; -65 for lie_down, 12-03) - offset > half a tooth: horn probably 1 tooth off
  {   7, -1,  -50,  45},         // 4 rear-left hip    (min was -45; -50 for lie_down, 12-03)
  {   3, +1,  -60,  75},         // 5 rear-left knee   (max was 60; 75 for a deeper sit, 12-03)
  {  -9, +1,  -50,  45},         // 6 rear-right hip   (min was -45; -50 for lie_down, 12-03)
  {   7, -1,  -60,  75},         // 7 rear-right knee  (max was 60; 75 for a deeper sit, 12-03)
};
const float SLEW_DEFAULT = 60;         // deg/s
const float SLEW_MAX = 180;            // deg/s, hard cap for anything that asks for faster
const unsigned long ENABLE_GAP_MS = 250; // staggered enable: one servo every 250 ms

float jointCur[N_JOINTS];              // joint deg currently commanded
float jointTgt[N_JOINTS];              // joint deg we are moving toward
float jointRate[N_JOINTS];             // deg/s for the current move (pose moves: synchronized)
bool  jointOn[N_JOINTS] = {false};     // false = limp (no pulses)
float slewDegPerS = SLEW_DEFAULT;
int   enableNext = -1;                 // staggered enable in progress: next joint index, -1 = none
unsigned long enableLastMs = 0, jointLastMs = 0;

float clampJoint(int j, float deg) {
  return constrain(deg, (float)CAL[j].minDeg, (float)CAL[j].maxDeg);
}

void writeJoint(int j) {
  float servo = 90.0f + CAL[j].offset + CAL[j].dir * jointCur[j];
  pcaPulseUs(j, degToUs(servo));
}

// Set a target (clamped). Has no effect on the output until the joint is enabled.
void setJointTarget(int j, float deg) {
  jointTgt[j] = clampJoint(j, deg);
  jointRate[j] = slewDegPerS;          // single-joint move: full speed limit
}

// After setting several targets: scale each joint's speed so they all ARRIVE TOGETHER
// (the joint with the longest way goes at slewDegPerS). Keeps knee = -2 x hip true
// during the whole move, so the foot stays under the hip.
void syncJointRates() {
  float maxD = 0;
  for (int j = 0; j < N_JOINTS; j++) maxD = max(maxD, fabsf(jointTgt[j] - jointCur[j]));
  for (int j = 0; j < N_JOINTS; j++)
    jointRate[j] = maxD > 0 ? slewDegPerS * fabsf(jointTgt[j] - jointCur[j]) / maxD : slewDegPerS;
}

// Limp joint j and stop tracking it (used by the off/diagnostic functions too).
void releaseJoint(int j) {
  if (j >= 0 && j < N_JOINTS) jointOn[j] = false;
}

int skillIdxCancel();                  // defined with the skills
void releaseAllJoints() {
  enableNext = -1;
  skillIdxCancel();
  for (int j = 0; j < N_JOINTS; j++) { jointOn[j] = false; pcaOff(j); }
}

// Called from loop(): staggered enable, then slew every enabled joint toward its target.
void jointsUpdate() {
  unsigned long now = millis();
  // Staggered enable: an enabled servo jumps from wherever it was to its target, so
  // turn them on one at a time to spread the current spikes.
  if (enableNext >= 0 && now - enableLastMs >= ENABLE_GAP_MS) {
    int j = enableNext;
    jointCur[j] = jointTgt[j];         // unknown real position: start at the target
    jointOn[j] = true;
    writeJoint(j);
    enableLastMs = now;
    do { enableNext++; } while (enableNext < N_JOINTS && jointOn[enableNext]);  // skip joints already on
    if (enableNext >= N_JOINTS) enableNext = -1;
  }
  if (now - jointLastMs < 20) return;  // 50 Hz, same as the servo PWM
  float dt = (now - jointLastMs) / 1000.0f;
  jointLastMs = now;
  if (dt > 0.1f) dt = 0.1f;            // after a long pause, don't take one big step
  for (int j = 0; j < N_JOINTS; j++) {
    if (!jointOn[j] || jointCur[j] == jointTgt[j]) continue;
    float maxStep = max(jointRate[j], 1.0f) * dt;    // never stall on a tiny rate
    jointCur[j] += constrain(jointTgt[j] - jointCur[j], -maxStep, maxStep);
    writeJoint(j);
  }
}

bool jointsMoving() {
  if (enableNext >= 0) return true;
  for (int j = 0; j < N_JOINTS; j++)
    if (jointOn[j] && jointCur[j] != jointTgt[j]) return true;
  return false;
}

// ---------------------------------------------------------------- poses + keyframe skills
// A pose = the 8 joint angles, written as 4 numbers: front (hip, knee), rear (hip, knee).
// Left and right get the same joint degrees (the CAL directions handle the mirroring).
// Signs: + = toward the front. Knees bend in opposite directions front/rear ("< >"
// knees), which keeps each foot under its hip: hip h, knee -2h puts the foot back
// under the hip if upper and lower leg are about the same length.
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
// Rear-left hip trim for lie_down only: at -50 that foot floated ~1 mm, so it got
// 5 deg less rotation (-45). Didn't help (12-03) -> 0, legs symmetric again; RQD2 is
// refitting the RL hip horn instead (may be off by a tooth). Was: 5.
const int8_t LIE_RL_HIP_TRIM = 0;
const Pose P_BOW     = { 30, -60, -5,   10};   // front crouched, rear nearly straight
const Pose P_STRETCH = { 30, -60, -15,  30};   // front low first...
const Pose P_REACH   = { 45, -60, -15,  30};   // ...then front feet slide forward

void setPoseTargets(const Pose &p) {
  for (int leg = 0; leg < 4; leg++) {            // FL, FR, RL, RR
    bool front = leg < 2;
    setJointTarget(2 * leg,     front ? p.fh : p.rh);
    setJointTarget(2 * leg + 1, front ? p.fk : p.rk);
  }
  if (&p == &P_LIE) setJointTarget(4, p.rh + LIE_RL_HIP_TRIM);   // ch 4 = rear-left hip
  syncJointRates();
}

// A skill = up to 4 keyframes: go to the pose (at the slew limit), then hold holdMs.
const Skill SKILLS[] = {
  {"stand",    {{&P_STAND, 0}}, 1},
  {"sit",      {{&P_SIT, 0}}, 1},
  {"lie_down", {{&P_LIE, 0}}, 1},
  {"bow",      {{&P_BOW, 800}, {&P_STAND, 0}}, 2},
  {"stretch",  {{&P_STRETCH, 0}, {&P_REACH, 1500}, {&P_STRETCH, 0}, {&P_STAND, 0}}, 4},
};
const int N_SKILLS = sizeof(SKILLS) / sizeof(SKILLS[0]);

int skillIdx = -1;                     // running skill, -1 = none
int kfIdx = 0;
bool kfHolding = false;
unsigned long kfHoldStart = 0;
String posture = "limp";               // last pose reached (stand/sit/lie_down) - for get_state later

// Called from loop(): advance the running skill when the joints reach each keyframe.
void skillUpdate() {
  if (skillIdx < 0 || jointsMoving()) return;
  const Skill &sk = SKILLS[skillIdx];
  if (!kfHolding) { kfHolding = true; kfHoldStart = millis(); }
  if (millis() - kfHoldStart < sk.kf[kfIdx].holdMs) return;
  kfHolding = false;
  if (++kfIdx >= sk.n) {               // done
    const Pose *last = sk.kf[sk.n - 1].pose;
    posture = last == &P_SIT ? "sitting" : last == &P_LIE ? "lying" : "standing";
    Monitor.println(String("skill done: ") + sk.name);
    skillIdx = -1;
    return;
  }
  setPoseTargets(*sk.kf[kfIdx].pose);
}

int skillIdxCancel() { skillIdx = -1; posture = "limp"; return 0; }

// Start a skill by name (non-blocking). Limp joints are enabled (staggered) first.
String startSkill(const String &name) {
  for (int i = 0; i < N_SKILLS; i++) {
    if (name != SKILLS[i].name) continue;
    if (!pcaReady()) return "error: PCA9685 missing";
    sweepCh = -1;
    skillIdx = i; kfIdx = 0; kfHolding = false;
    setPoseTargets(*SKILLS[i].kf[0].pose);
    for (int j = 0; j < N_JOINTS; j++)
      if (!jointOn[j]) { enableNext = j; enableLastMs = millis() - ENABLE_GAP_MS; break; }
    return "started " + name;
  }
  return "error: unknown skill " + name;
}

// ---------------------------------------------------------------- motions: walk / turn / wave / wiggle
// The math is in gait.h (time -> 8 joint targets). Here: first move to the home pose
// (synchronized, at the normal slew limit, enabling limp joints), then every 1/GAIT_HZ s
// set the 8 targets (rate = SLEW_MAX so the servos track the motion; CAL clamps as always),
// and finally go back to the stand pose. Walking is a placeholder for RQD2's RL policy,
// which will plug in as another source of the same 8 targets per tick.
const char *MOTION_NAMES[] = {"", "walk", "turn", "wave", "wiggle"};
GaitParams gait = GAIT_DEFAULT;
MotionKind moKind = MO_NONE;
bool moPrep = false;                   // still moving to the home pose
int moReps = 1;
float moSign = 1;                      // walk: +1 forward / -1 backward; turn: +1 right / -1 left
float moDur = 0;
unsigned long moStartMs = 0, moLastTickMs = 0;

float motionDuration(MotionKind k, int reps) {
  if (k == MO_WALK || k == MO_TURN) return walkDuration(gait, reps);
  if (k == MO_WAVE) return waveDuration(reps);
  if (k == MO_WIGGLE) return wiggleDuration(reps);
  return 0;
}

// 8 joint targets of motion k at time t (s).
void motionTargets(MotionKind k, float sign, int reps, float dur, float t, float j[8]) {
  switch (k) {
    case MO_WALK: {                                                // both sides the same way
      float s = sign * gait.stride;
      walkJoints(gait, t, dur, s, s, gait.sway, j); break;
    }
    case MO_TURN: {                                                // right turn: left side pushes forward
      float s = sign * gait.turnStride;
      walkJoints(gait, t, dur, s, -s, gait.turnSway, j); break;
    }
    case MO_WAVE:   waveJoints(gait, t, reps, j); break;
    case MO_WIGGLE: wiggleJoints(gait, t, reps, j); break;
    default:        homeJoints(gait, j);
  }
}

MotionKind motionByName(const String &name) {
  for (int i = 1; i < 5; i++) if (name == MOTION_NAMES[i]) return (MotionKind)i;
  return MO_NONE;
}

// Parse arg/n for motion k. Returns "" if fine, else the error text.
String motionArgs(MotionKind k, const String &arg, int &n, float &sign) {
  sign = 1;
  if (k == MO_WALK) {
    if (arg == "backward") sign = -1;
    else if (arg != "forward") return "error: walk direction must be forward or backward";
  }
  if (k == MO_TURN) {
    if (arg == "left") sign = -1;
    else if (arg != "right") return "error: turn direction must be left or right";
  }
  n = constrain(n, 1, (k == MO_WALK || k == MO_TURN) ? 10 : 3);
  return "";
}

String startMotion(MotionKind k, const String &arg, int n) {
  float sign;
  String err = motionArgs(k, arg, n, sign);
  if (err.length()) return err;
  if (!pcaReady()) return "error: PCA9685 missing";
  sweepCh = -1;
  skillIdx = -1;
  moKind = k; moReps = n; moSign = sign; moDur = motionDuration(k, n); moPrep = true;
  float h[8];
  homeJoints(gait, h);
  for (int j = 0; j < N_JOINTS; j++) setJointTarget(j, h[j]);
  syncJointRates();
  for (int j = 0; j < N_JOINTS; j++)
    if (!jointOn[j]) { enableNext = j; enableLastMs = millis() - ENABLE_GAP_MS; break; }
  return String("started ") + MOTION_NAMES[k];
}

void motionStop() { moKind = MO_NONE; moPrep = false; }

// Called from loop().
void motionUpdate() {
  if (moKind == MO_NONE) return;
  unsigned long now = millis();
  if (moPrep) {                        // wait until the home pose is reached
    if (jointsMoving()) return;
    moPrep = false;
    moStartMs = now;
    moLastTickMs = now - 1000;
  }
  if (now - moLastTickMs < (unsigned long)(1000 / GAIT_HZ)) return;
  moLastTickMs = now;
  float t = (now - moStartMs) / 1000.0f;
  bool done = t >= moDur;
  if (done) t = moDur;
  float j[8];
  motionTargets(moKind, moSign, moReps, moDur, t, j);
  for (int i = 0; i < N_JOINTS; i++) {
    setJointTarget(i, j[i]);
    jointRate[i] = SLEW_MAX;           // follow the motion; it is designed to stay under this
  }
  if (done) {
    Monitor.println(String("motion done: ") + MOTION_NAMES[moKind]);
    motionStop();
    startSkill("stand");               // small synchronized move from home to P_STAND
  }
}

// ---------------------------------------------------------------- pipeline: halt + heartbeat
const unsigned long HEARTBEAT_MS = 5000;  // safety rule 6: Python silent this long while moving -> sit
unsigned long lastPythonMs = 0;
void heartbeat() { lastPythonMs = millis(); }

bool anyJointOn() {
  for (int j = 0; j < N_JOINTS; j++) if (jointOn[j]) return true;
  return false;
}

// Stop where we are (targets = current position), then sit at the slew limit.
// Joints that are limp stay limp (enabling them would make them jump).
String haltAndSit(const char *why) {
  Monitor.println(String("HALT: ") + why);
  sweepCh = -1;
  skillIdx = -1;
  motionStop();
  if (textBusy()) textStop();
  if (!anyJointOn()) { enableNext = -1; return "halted (all limp)"; }
  for (int j = 0; j < N_JOINTS; j++) jointTgt[j] = jointCur[j];
  enableNext = -1;                     // don't turn on more joints
  bool allOn = true;
  for (int j = 0; j < N_JOINTS; j++) allOn &= jointOn[j];
  if (!allOn) return "halted (some joints limp, not sitting)";
  startSkill("sit");
  return "halted, sitting";
}

void heartbeatUpdate() {
  bool moving = skillIdx >= 0 || moKind != MO_NONE || jointsMoving();
  if (!moving) return;
  if (skillIdx >= 0 && String(SKILLS[skillIdx].name) == "sit") return;   // already the safe action
  if (millis() - lastPythonMs > HEARTBEAT_MS) {
    haltAndSit("heartbeat lost");
    lastPythonMs = millis();           // don't re-trigger every loop
  }
}

// ---------------------------------------------------------------- Bridge functions
// If the PCA9685 was not found at boot (e.g. loose wire, fixed later), retry the
// init whenever a function needs it.
bool pcaReady() {
  if (!pcaOk) pcaOk = pcaBegin();
  return pcaOk;
}

String ping(int n) {
  heartbeat();
  return "pong n=" + String(n) + " t=" + String(millis());
}

String hwStatus() {
  pcaReady();
  mpuReady();
  String s = "i2c:";
  for (uint8_t a = 0x08; a < 0x78; a++) {
    if (a != MPU_ADDR && i2cProbe(a)) { s += " 0x"; s += String(a, HEX); }
  }
  s += pcaOk ? " | PCA9685 ok" : " | PCA9685 MISSING";
  s += !USE_MPU ? " | MPU6050 disabled" : (mpuOk ? " | MPU6050 ok" : " | MPU6050 MISSING");
  return s;
}

String getImu() {
  float p, r;
  if (!mpuReady() || !mpuPitchRoll(p, r)) return "imu unavailable";
  return "pitch=" + String(p, 1) + " roll=" + String(r, 1);
}

String servoTest(int ch) {
  if (!pcaReady()) return "PCA9685 missing - not moving";
  if (ch < 0 || ch > 15) return "bad channel";
  releaseJoint(ch);
  sweepCh = ch; sweepIdx = 0; sweepDeg = 90;
  pcaPulseUs(ch, degToUs(90));           // jump to neutral first (horn was fitted at 90)
  return "sweep started on ch " + String(ch);
}

// Read one PCA9685 register (-1 on I2C error).
int pcaRead(uint8_t reg) {
  I2C.beginTransmission(PCA_ADDR);
  I2C.write(reg);
  if (I2C.endTransmission() != 0) return -1;
  if (I2C.requestFrom(PCA_ADDR, (uint8_t)1) != 1) return -1;
  return I2C.read();
}

// Diagnostics: mode/prescale + ON/OFF registers of one channel, as hex.
String pcaDump(int ch) {
  if (!pcaReady()) return "PCA9685 missing";
  String s = "MODE1=" + String(pcaRead(0x00), HEX) + " MODE2=" + String(pcaRead(0x01), HEX) +
             " PRE=" + String(pcaRead(0xFE)) + " ch" + String(ch) + ":";
  for (int i = 0; i < 4; i++) s += " " + String(pcaRead(0x06 + 4 * ch + i), HEX);
  return s;
}

// Diagnostics: hold a channel fully ON (steady VCC on its PWM pin, for a multimeter).
// Unplug the servo from that channel first - a servo can't use a constant-high signal.
String pcaFullOn(int ch) {
  if (!pcaReady()) return "PCA9685 missing";
  if (ch < 0 || ch > 15) return "bad channel";
  sweepCh = -1;
  releaseJoint(ch);
  I2C.beginTransmission(PCA_ADDR);
  I2C.write(0x06 + 4 * ch);
  I2C.write(0); I2C.write(0x10);         // LEDn_ON_H bit 4 = full-on
  I2C.write(0); I2C.write(0);            // full-off bit clear
  I2C.endTransmission();
  return "ch " + String(ch) + " full on";
}

// Diagnostics: hold a channel at a fixed angle (no sweep).
String servoHold(int ch, int deg) {
  if (!pcaReady()) return "PCA9685 missing";
  if (ch < 0 || ch > 15) return "bad channel";
  sweepCh = -1;
  releaseJoint(ch);
  pcaPulseUs(ch, degToUs(deg));
  return "ch " + String(ch) + " holding " + String(deg) + " deg (" + String(degToUs(deg)) + " us)";
}

// Diagnostics: read one register from any I2C address (-1 on I2C error).
// e.g. i2c_read(0x68, 0x75) = MPU-6050 WHO_AM_I (should be 0x68). 0x68 goes to IMU_BUS.
int i2cReadReg(int addr, int reg) {
  TwoWire &w = busFor((uint8_t)addr);
  w.beginTransmission((uint8_t)addr);
  w.write((uint8_t)reg);
  if (w.endTransmission() != 0) return -1;
  if (w.requestFrom((uint8_t)addr, (uint8_t)1) != 1) return -1;
  return w.read();
}

// Diagnostics: write one register; returns the Wire endTransmission code (0 = ACK).
int i2cWriteReg(int addr, int reg, int val) {
  TwoWire &w = busFor((uint8_t)addr);
  w.beginTransmission((uint8_t)addr);
  w.write((uint8_t)reg);
  w.write((uint8_t)val);
  return w.endTransmission();
}

String servoBusy() {
  return sweepCh >= 0 ? "yes" : "no";
}

String servoOff(int ch) {
  if (!pcaReady()) return "PCA9685 missing";
  if (ch < 0 || ch > 15) return "bad channel";
  if (sweepCh == ch) sweepCh = -1;       // cancel its sweep first
  releaseJoint(ch);
  pcaOff(ch);
  return "ch " + String(ch) + " off";
}

String servosAllOff() {
  if (!pcaReady()) return "PCA9685 missing";
  sweepCh = -1;
  releaseAllJoints();
  for (uint8_t ch = 0; ch < 16; ch++) pcaOff(ch);
  return "all off";
}

// ---- calibrated joint API (Session 3) ----
// joints_enable(): staggered turn-on of every limp joint at its current target
// (0 = neutral at boot). Returns at once; the enable takes ~2 s (8 x 250 ms).
String jointsEnable() {
  if (!pcaReady()) return "PCA9685 missing";
  sweepCh = -1;
  for (int j = 0; j < N_JOINTS; j++) if (!jointOn[j]) { enableNext = j; break; }
  if (enableNext < 0) return "all joints already on";
  enableLastMs = millis() - ENABLE_GAP_MS;   // first one right away
  return "enabling from joint " + String(enableNext);
}

// set_joint(j, deg): move joint j toward deg (joint degrees), clamped to its limits.
String setJoint(int j, int deg) {
  heartbeat();
  if (j < 0 || j >= N_JOINTS) return "bad joint";
  setJointTarget(j, deg);
  String s = "joint " + String(j) + " target " + String(jointTgt[j], 0);
  if (jointTgt[j] != deg) s += " (clamped from " + String(deg) + ")";
  if (!jointOn[j]) s += " [limp - call joints_enable]";
  return s;
}

// set_slew(deg_per_s): joint speed limit, 5..SLEW_MAX.
String setSlew(int degPerS) {
  slewDegPerS = constrain((float)degPerS, 5.0f, SLEW_MAX);
  return "slew " + String(slewDegPerS, 0) + " deg/s";
}

// skill(name): start stand/sit/lie_down/bow/stretch (non-blocking; poll skill_state).
String skillCmd(String name) {
  heartbeat();
  name.trim();
  return startSkill(name);
}

// skill_state(): "running <name>" or "idle posture=<posture>"
String skillState() {
  heartbeat();
  if (skillIdx >= 0) return String("running ") + SKILLS[skillIdx].name;
  if (moKind != MO_NONE) return String("running ") + MOTION_NAMES[moKind];
  if (textBusy()) return "running show_text";
  return "idle posture=" + posture;
}

// run_skill(name, arg, n): start a skill without blocking (Python polls skill_state, so
// halt never waits behind a running skill). arg = direction (walk/turn) or text (show_text).
String runSkill(String name, String arg, int n) {
  heartbeat();
  name.trim();
  arg.trim();
  if (name == "show_text") { textStart(arg); return "started show_text"; }
  MotionKind k = motionByName(name);
  if (k != MO_NONE) return startMotion(k, arg, n);
  return startSkill(name);
}

// gait_get(): current gait parameters.
String gaitGet() {
  return "period=" + String(gait.period, 2) + " stride=" + String(gait.stride, 1) +
         " lift=" + String(gait.lift, 1) + " height=" + String(gait.height, 1) +
         " sway=" + String(gait.sway, 1) + " gap=" + String(gait.gap, 2) +
         " bias=" + String(gait.bias, 1) + " turn_stride=" + String(gait.turnStride, 1) +
         " turn_sway=" + String(gait.turnSway, 1) + " wave_lean=" + String(gait.waveLean, 1) +
         " wave_fl_knee=" + String(gait.waveFlKnee, 1);
}

// gait_set(name, value): tune without reflashing (lost on reset). Check with motion_check.
String gaitSet(String name, float v) {
  heartbeat();
  if (moKind != MO_NONE) return "error: busy";
  name.trim();
  if (name == "period") gait.period = constrain(v, 0.8f, 6.0f);
  else if (name == "stride") gait.stride = constrain(v, 0.0f, 40.0f);
  else if (name == "lift") gait.lift = constrain(v, 0.0f, 20.0f);
  else if (name == "height") gait.height = constrain(v, 60.0f, 81.0f);
  else if (name == "sway") gait.sway = constrain(v, 0.0f, 20.0f);
  else if (name == "gap") gait.gap = constrain(v, 0.05f, 0.6f);
  else if (name == "bias") gait.bias = constrain(v, -15.0f, 15.0f);
  else if (name == "turn_stride") gait.turnStride = constrain(v, 0.0f, 40.0f);
  else if (name == "turn_sway") gait.turnSway = constrain(v, 0.0f, 20.0f);
  else if (name == "wave_lean") gait.waveLean = constrain(v, 0.0f, 30.0f);
  else if (name == "wave_fl_knee") gait.waveFlKnee = constrain(v, -15.0f, 15.0f);
  else if (name == "reset") gait = GAIT_DEFAULT;
  else return "error: unknown parameter " + name;
  return gaitGet();
}

// motion_check(name, n): the motion's math only, nothing moves. Reports, per joint,
// the range it would ask for vs the CAL limits ("CLAMP" = would be clamped), the
// fastest it would move vs SLEW_MAX ("FAST"), and the start/end error vs home.
String motionCheck(String name, String arg, int n) {
  name.trim(); arg.trim();
  MotionKind k = motionByName(name);
  if (k == MO_NONE) return "error: unknown motion " + name;
  float sign;
  String err = motionArgs(k, arg, n, sign);
  if (err.length()) return err;
  float dur = motionDuration(k, n), dt = 1.0f / GAIT_HZ;
  float lo[8], hi[8], vmax[8] = {0}, prev[8], j[8], h[8];
  homeJoints(gait, h);
  motionTargets(k, sign, n, dur, 0, prev);
  float homeErr = 0;
  for (int i = 0; i < 8; i++) { lo[i] = hi[i] = prev[i]; homeErr = max(homeErr, fabsf(prev[i] - h[i])); }
  for (float t = dt; t < dur + dt / 2; t += dt) {
    motionTargets(k, sign, n, dur, fminf(t, dur), j);
    for (int i = 0; i < 8; i++) {
      lo[i] = min(lo[i], j[i]); hi[i] = max(hi[i], j[i]);
      vmax[i] = max(vmax[i], fabsf(j[i] - prev[i]) / dt);
      prev[i] = j[i];
    }
  }
  for (int i = 0; i < 8; i++) homeErr = max(homeErr, fabsf(prev[i] - h[i]));
  String s = name + " x" + String(n) + " " + String(dur, 1) + "s home_err=" + String(homeErr, 2);
  int bad = 0;
  for (int i = 0; i < 8; i++) {
    bool clamp = lo[i] < CAL[i].minDeg - 0.05f || hi[i] > CAL[i].maxDeg + 0.05f;
    bool fast = vmax[i] > SLEW_MAX;
    bad += clamp || fast;
    s += " | j" + String(i) + " " + String(lo[i], 1) + ".." + String(hi[i], 1) + " v" + String(vmax[i], 0);
    if (clamp) s += " CLAMP";
    if (fast) s += " FAST";
  }
  s += bad ? " | PROBLEMS: " + String(bad) : " | OK";
  return s;
}

// halt(): stop now, then sit (safety rule: stop -> sit).
String halt() {
  heartbeat();
  return haltAndSit("halt() from Python");
}

// get_state(): JSON for Python. No IMU -> imu=false and upright=true (falls can't be
// detected; Python treats it as "unknown, assume upright"). No battery sensing (RQD2).
String getState() {
  heartbeat();
  float p = 0, r = 0;
  bool imu = mpuReady() && mpuPitchRoll(p, r);
  bool upright = !imu || (fabsf(p) < 45 && fabsf(r) < 45);
  String s = "{\"posture\":\"" + (skillIdx >= 0 || moKind != MO_NONE ? String("moving") : posture) + "\"";
  s += ",\"moving\":" + String(skillIdx >= 0 || moKind != MO_NONE || jointsMoving() ? "true" : "false");
  s += ",\"skill\":\"" + String(skillIdx >= 0 ? SKILLS[skillIdx].name : MOTION_NAMES[moKind]) + "\"";
  s += ",\"imu\":" + String(imu ? "true" : "false");
  s += ",\"pitch\":" + String(p, 1) + ",\"roll\":" + String(r, 1);
  s += ",\"upright\":" + String(upright ? "true" : "false") + "}";
  return s;
}

// joints_state(): "moving=yes|no j0=.. j1=.. ..." (joint deg, '-' = limp)
String jointsState() {
  heartbeat();
  String s = String("moving=") + (jointsMoving() ? "yes" : "no");
  for (int j = 0; j < N_JOINTS; j++) {
    s += " j" + String(j) + "=";
    s += jointOn[j] ? String(jointCur[j], 0) : String("-");
  }
  return s;
}

// ---------------------------------------------------------------- setup / loop
void setup() {
  Monitor.begin();
  I2C.begin();
  I2C.setClock(100000);                  // 100 kHz: more margin on the long shared bus (400 kHz also worked for the PCA9685)
  IMU_BUS.begin();
  IMU_BUS.setClock(100000);
  pcaOk = pcaBegin();
  mpuOk = USE_MPU ? mpuBegin() : false;
  textBegin();

  Bridge.begin();
  Bridge.provide_safe("ping", ping);
  Bridge.provide_safe("hw_status", hwStatus);
  Bridge.provide_safe("get_imu", getImu);
  Bridge.provide_safe("servo_test", servoTest);
  Bridge.provide_safe("servo_busy", servoBusy);
  Bridge.provide_safe("pca_dump", pcaDump);
  Bridge.provide_safe("pca_full_on", pcaFullOn);
  Bridge.provide_safe("servo_hold", servoHold);
  Bridge.provide_safe("servo_off", servoOff);
  Bridge.provide_safe("servos_all_off", servosAllOff);
  Bridge.provide_safe("i2c_read", i2cReadReg);
  Bridge.provide_safe("i2c_write", i2cWriteReg);
  Bridge.provide_safe("joints_enable", jointsEnable);
  Bridge.provide_safe("set_joint", setJoint);
  Bridge.provide_safe("set_slew", setSlew);
  Bridge.provide_safe("joints_state", jointsState);
  Bridge.provide_safe("skill", skillCmd);
  Bridge.provide_safe("skill_state", skillState);
  Bridge.provide_safe("run_skill", runSkill);
  Bridge.provide_safe("halt", halt);
  Bridge.provide_safe("get_state", getState);
  Bridge.provide_safe("gait_get", gaitGet);
  Bridge.provide_safe("gait_set", gaitSet);
  Bridge.provide_safe("motion_check", motionCheck);

  Monitor.println(hwStatus());
}

void loop() {
  sweepUpdate();
  jointsUpdate();
  skillUpdate();
  motionUpdate();
  textUpdate();
  heartbeatUpdate();
}
