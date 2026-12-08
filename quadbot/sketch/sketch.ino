// Quadbot - MCU side. Session 3: calibrated joint layer (clamp + slew + staggered enable).
//
// Joint API (calibrated, clamped, slew-limited - use these for all motion):
//   joints_enable()     -> staggered turn-on of limp joints at their targets (boot: neutral)
//   set_joint(j, deg)   -> move joint j (0-7; JOINT_CH gives its PCA channel) toward deg, clamped to limits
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
//       pushup / bounce / nod / kick (n 1-3)   shake_paw (no args)   (12-05, sketch/gait.h)
//   get_state()             -> JSON {"posture","moving","skill","imu","pitch","roll","upright"}
// Fall reflex (safety rule 4, 12-07): tilt > 45 deg for 0.3 s -> stop + lie_down on the MCU;
//   skill_state then ends in " fell" until the next run_skill.
// Heartbeat (safety rule 6): any of the calls above, skill/skill_state/joints_state/set_joint or
// ping counts as "Python alive". Moving and nothing heard for > 5 s -> sit.
//
// Motion tuning / checks (sketch/gait.h):
//   gait_get()            -> current gait parameters
//   gait_set(name, value) -> period (s) | stride | lift | height | sway | bias | turn_stride | turn_sway | wave_lean | roll (mm)
//                            | wave_fl_knee (deg)
//                            | gap (0-1) | reset; not while moving
//   motion_check(name, n) -> runs a motion's math WITHOUT moving: per-joint range vs CAL limits,
//                            max joint speed vs the 180 deg/s cap, start/end vs home
//
// Diagnostics below bypass the calibration (raw servo degrees) and release that joint:
//
// Bridge functions (provide_safe + Locked<fn>: they never run at the same time as loop(); see loop_lock.h):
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
#define LEGS 2             // leg prototype: 1 = prototype1 (42/40 mm links), 2 = prototype2 (67.2/53.134 mm, 12-07)
#include "legs.h"          // per-prototype numbers: CAL[], poses, leg lengths, GAIT_DEFAULT, motion constants
#include "gait.h"          // walk / turn / wave / wiggle math (pure functions)
#define WALK_RL 0          // walk FORWARD: 1 = RQD2's RL policy (rl_walk.h, 12-07); 0 = the IK creep gait
                           // (gait.h walkJoints, unchanged). walk backward / turn always use the IK gait.
#include "rl_walk.h"       // RL walk: reference gait + policy network (weights: policy_weights.h)
#include "matrix_text.h"   // non-blocking scrolling text on the LED matrix

#define I2C Wire              // header SDA/SCL: PCA9685. Qwiic connector would be Wire1.
#define IMU_BUS Wire          // MPU-6050 bus. 12-07: new module on the header SDA/SCL, shared with the PCA9685
                              // (RQD2). Was Wire2 = A4 (SDA) / A5 (SCL) after the 12-03 module ACKed writes but
                              // ignored them on the header bus (that module was faulty and then died).
#define USE_MPU 1             // 0 = never touch the MPU-6050
#define IMU_UPSIDE_DOWN 1     // 12-07: new module is mounted chip face DOWN (roll read ~179 deg standing).
                              // 1 = rotate the reading 180 deg about X (flip Y and Z). [VERIFY] which way it
                              // was turned: if pitch has the wrong sign (nose down should be +), flip X instead.
const uint8_t MPU_ADDR = 0x68;

// Types used in function signatures must be declared before the first function
// (the Arduino build inserts prototypes there). Used in the poses section.
struct Keyframe { const Pose *pose; uint16_t holdMs; };
struct Skill { const char *name; Keyframe kf[4]; uint8_t n; };
enum MotionKind { MO_NONE, MO_WALK, MO_TURN, MO_WAVE, MO_WIGGLE,       // motions section
                  MO_PAW, MO_PUSHUP, MO_BOUNCE, MO_NOD, MO_KICK, MO_COUNT };   // (12-05)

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

// What each PCA channel SHOULD hold (see pcaSet / pcaGuardUpdate below).
uint16_t pcaShadowOn[16], pcaShadowOff[16];   // what each channel SHOULD hold (set in pcaBegin)
uint32_t pcaWriteRetries = 0, pcaWriteFails = 0, pcaGuardFixes = 0;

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
  for (int ch = 0; ch < 16; ch++) { pcaShadowOn[ch] = 0; pcaShadowOff[ch] = 0x1000; }  // = ALL_LED full-off
  return true;
}

// 12-08: the shared header I2C bus corrupts ~2-5% of transfers (measured with the servo
// battery OFF: PRE_SCALE read back as 189 / 250 instead of 121). An unchecked bad write gives
// a servo a wild pulse (or hits another channel), which then stays until that channel is
// written again -> servos thrash. So every channel write is read back and retried, and
// pcaGuardUpdate() (in loop) keeps re-checking all registers against what we last wrote.

bool pcaWriteRaw(uint8_t ch, uint16_t on, uint16_t off) {
  I2C.beginTransmission(PCA_ADDR);
  I2C.write(0x06 + 4 * ch);              // LEDn_ON_L, auto-increment through ON_H, OFF_L, OFF_H
  I2C.write(on & 0xFF); I2C.write(on >> 8);
  I2C.write(off & 0xFF); I2C.write(off >> 8);
  return I2C.endTransmission() == 0;
}

// Read a channel's 4 registers back. false on I2C error.
bool pcaReadCh(uint8_t ch, uint16_t &on, uint16_t &off) {
  I2C.beginTransmission(PCA_ADDR);
  I2C.write(0x06 + 4 * ch);
  if (I2C.endTransmission(false) != 0) return false;
  if (I2C.requestFrom(PCA_ADDR, (uint8_t)4) != 4) return false;
  uint8_t b[4];
  for (int i = 0; i < 4; i++) b[i] = I2C.read();
  on = b[0] | (b[1] << 8); off = b[2] | (b[3] << 8);
  return true;
}

// Write one channel and make sure it took (read back, up to 3 tries).
void pcaSet(uint8_t ch, uint16_t on, uint16_t off) {
  pcaShadowOn[ch] = on; pcaShadowOff[ch] = off;
  for (int t = 0; t < 3; t++) {
    uint16_t ron, roff;
    if (pcaWriteRaw(ch, on, off) && pcaReadCh(ch, ron, roff) && ron == on && roff == off) return;
    pcaWriteRetries++;
  }
  pcaWriteFails++;                       // pcaGuardUpdate() keeps trying
  Monitor.println("PCA write failed ch " + String(ch));
}

// Pulse width in microseconds on one channel (period = 20000 us = 4096 ticks).
void pcaPulseUs(uint8_t ch, uint16_t us) {
  uint16_t off = (uint32_t)us * 4096UL / 20000UL;
  pcaSet(ch, 0, off);                    // ON at tick 0
}

// Channel full-off (no pulses -> servo goes limp).
void pcaOff(uint8_t ch) {
  pcaSet(ch, 0, 0x1000);                 // LEDn_OFF_H bit 4 = full-off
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
  i2cWrite(MPU_ADDR, 0x1B, 0x00);        // GYRO_CONFIG: +-250 deg/s (131 LSB per deg/s); RL walk
  return true;
}

// True if the MPU-6050 is awake; re-initialises it if it was reset/asleep.
bool imuOff = false;                     // imu_use(0): leave the MPU-6050 alone (unplugged / bus debugging)
bool mpuReady() {
  if (!USE_MPU || imuOff) return false;
  if (mpuOk && i2cReadReg(MPU_ADDR, 0x6B) == 0x01) return true;
  mpuOk = mpuBegin();
  return mpuOk;
}

// Reject a corrupt read (12-07): ~4% of reads on the shared header bus come back as all 0xFF bytes
// (every raw value -1) although the byte count is right. The RL policy would see that as a ~55 deg tilt.
// At +-2 g, 1 g = 16384 LSB; anything below 0.25 g total cannot be a real reading (not even mid-step).
bool accelPlausible(float ax, float ay, float az) {
  return ax * ax + ay * ay + az * az > 4096.0f * 4096.0f;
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
  if (!accelPlausible(ax, ay, az)) return false;
  if (IMU_UPSIDE_DOWN) { ay = -ay; az = -az; }   // chip face down: back to body axes
  roll  = atan2f(ay, az) * 57.2958f;
  pitch = atan2f(-ax, sqrtf((float)ay * ay + (float)az * az)) * 57.2958f;
  return true;
}

// Accelerometer + gyro for the RL walk, in the SIM trunk frame (x = robot left, y = robot back, z = up).
// Body axes after the face-down fix: X forward, Y left, Z up  ->  sim = (Y, -X, Z).
// grav = unit gravity DIRECTION (level: 0, 0, -1) = -accel / |accel|; gyro in rad/s.
bool mpuReadSim(float grav[3], float gyro[3]) {
  IMU_BUS.beginTransmission(MPU_ADDR);
  IMU_BUS.write(0x3B);                   // ACCEL_XOUT_H .. GYRO_ZOUT_L (14 bytes, temperature in the middle)
  if (IMU_BUS.endTransmission(false) != 0) return false;
  if (IMU_BUS.requestFrom(MPU_ADDR, (uint8_t)14) != 14) return false;
  int16_t r[7];
  for (int i = 0; i < 7; i++) r[i] = (IMU_BUS.read() << 8) | IMU_BUS.read();
  float ax = r[0], ay = r[1], az = r[2], gx = r[4], gy = r[5], gz = r[6];
  if (IMU_UPSIDE_DOWN) { ay = -ay; az = -az; gy = -gy; gz = -gz; }   // same 180 deg turn about X
  if (!accelPlausible(ax, ay, az)) return false;   // also drops the gyro of that read (same bad transfer)
  float n = sqrtf(ax * ax + ay * ay + az * az);
  grav[0] = -ay / n; grav[1] = ax / n; grav[2] = -az / n;
  const float k = (float)M_PI / 180.0f / 131.0f;                     // raw -> rad/s
  gyro[0] = gy * k; gyro[1] = -gx * k; gyro[2] = gz * k;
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
// CAL[] (offset, direction, min, max per joint) is in the selected legs_prototypeN.h (legs.h).
// Joint index -> PCA9685 channel (servos re-plugged 12-07). Joint indices keep their meaning
// (0 FL hip, 1 FL knee, 2 FR hip, 3 FR knee, 4 RL hip, 5 RL knee, 6 RR hip, 7 RR knee), so
// CAL[] (legs_prototypeN.h), the poses and gait.h are unchanged; only the output channel moved.
const uint8_t JOINT_CH[N_JOINTS] = {14, 15, 0, 1, 12, 13, 2, 3};

// PCA channel -> joint index, -1 if no joint is on that channel (raw diagnostics use this).
int jointForChannel(int ch) {
  for (int j = 0; j < N_JOINTS; j++) if (JOINT_CH[j] == ch) return j;
  return -1;
}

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
  pcaPulseUs(JOINT_CH[j], degToUs(servo));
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

// Limp joint j and stop tracking it (used by the off/diagnostic functions too;
// they pass jointForChannel(ch), since they work on raw PCA channels).
void releaseJoint(int j) {
  if (j >= 0 && j < N_JOINTS) jointOn[j] = false;
}

int skillIdxCancel();                  // defined with the skills
void releaseAllJoints() {
  enableNext = -1;
  skillIdxCancel();
  for (int j = 0; j < N_JOINTS; j++) { jointOn[j] = false; pcaOff(JOINT_CH[j]); }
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
// The pose angles (P_STAND, P_CROUCH, P_SIT, P_LIE, P_BOW, P_STRETCH, P_REACH) are in the selected
// legs_prototypeN.h (legs.h): they depend on the leg lengths.
// Rear-left hip trim for lie_down only: at -50 that foot floated ~1 mm, so it got
// 5 deg less rotation (-45). Didn't help (12-03) -> 0, legs symmetric again; RQD2 is
// refitting the RL hip horn instead (may be off by a tooth). Was: 5.
const int8_t LIE_RL_HIP_TRIM = 0;

void setPoseTargets(const Pose &p) {
  for (int leg = 0; leg < 4; leg++) {            // FL, FR, RL, RR
    bool front = leg < 2;
    setJointTarget(2 * leg,     front ? p.fh : p.rh);
    setJointTarget(2 * leg + 1, front ? p.fk : p.rk);
  }
  if (&p == &P_LIE) setJointTarget(4, p.rh + LIE_RL_HIP_TRIM);   // joint 4 = rear-left hip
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

// ---------------------------------------------------------------- motions: walk / turn / wave / wiggle /
//                                                                   shake_paw / pushup / bounce / nod / kick
// The math is in gait.h (time -> 8 joint targets). Here: first move to the home pose
// (synchronized, at the normal slew limit, enabling limp joints), then every 1/GAIT_HZ s
// set the 8 targets (rate = SLEW_MAX so the servos track the motion; CAL clamps as always),
// and finally go back to the stand pose. Walking is a placeholder for RQD2's RL policy,
// which will plug in as another source of the same 8 targets per tick.
const char *MOTION_NAMES[] = {"", "walk", "turn", "wave", "wiggle",
                              "shake_paw", "pushup", "bounce", "nod", "kick"};   // order = MotionKind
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
  if (k == MO_PAW) return pawDuration();
  if (k == MO_PUSHUP) return pushupDuration(reps);
  if (k == MO_BOUNCE) return bounceDuration(reps);
  if (k == MO_NOD) return nodDuration(reps);
  if (k == MO_KICK) return kickDuration(reps);
  return 0;
}

// ---- RL walk (12-07): walk FORWARD runs RQD2's policy when WALK_RL is 1 (math in rl_walk.h) ----
// Start: synchronized move to the reference gait's start pose (rlGaitJoints(0)), hold still RL_CALIB_MS
// while the gyro drift and the standing tilt are measured (subtracted for this walk: "auto-level",
// RQD2 12-07), then every 1/GAIT_HZ s: IMU -> 20 observations -> policy -> reference gait + residual
// -> setJointTarget (CAL clamp) at up to RL_SLEW_MAX. Fall reflex, stop and heartbeat work as for
// every motion. Ends after `steps` gait cycles (2.7 s each), then the usual synchronized stand.
const float RL_SLEW_MAX = 250;          // deg/s, RL walk only (RQD2 12-07: sim gait peaks ~228 deg/s); else SLEW_MAX
const unsigned long RL_CALIB_MS = 500;
bool  moRl = false;                     // the running motion is the RL walk
bool  rlCalib = false;                  // holding still and measuring
int   rlCalibN = 0, rlImuFails = 0;
float rlGyroBias[3], rlGravZero[3], rlGrav[3], rlGyro[3], rlAct[8];
unsigned long rlLogMs = 0;

bool isRlWalk(MotionKind k, float sign) { return WALK_RL && k == MO_WALK && sign > 0; }
float motionDur(MotionKind k, float sign, int reps) {
  return isRlWalk(k, sign) ? rlWalkDuration(reps) : motionDuration(k, reps);
}

// One calibration sample (called at GAIT_HZ while holding the start pose). Returns true when done.
bool rlCalibrate(unsigned long now, unsigned long startMs) {
  float g[3], w[3];
  if (mpuReadSim(g, w)) {
    for (int i = 0; i < 3; i++) { rlGravZero[i] += g[i]; rlGyroBias[i] += w[i]; }
    rlCalibN++;
  }
  if (now - startMs < RL_CALIB_MS) return false;
  if (rlCalibN < 10) return true;        // caller sees rlCalibN < 10 and aborts
  float n = 0;
  for (int i = 0; i < 3; i++) { rlGyroBias[i] /= rlCalibN; rlGravZero[i] /= rlCalibN; n += rlGravZero[i] * rlGravZero[i]; }
  n = sqrtf(n);
  for (int i = 0; i < 3; i++) { rlGravZero[i] /= n; rlGrav[i] = rlGravZero[i]; rlGyro[i] = rlGyroBias[i]; }
  Monitor.println("rl walk: level " + String(rlGravZero[0], 3) + " " + String(rlGravZero[1], 3) + " " +
                  String(rlGravZero[2], 3) + ", gyro bias " + String(rlGyroBias[0], 3) + " " +
                  String(rlGyroBias[1], 3) + " " + String(rlGyroBias[2], 3) + " rad/s");
  return true;
}

// One policy step at time t -> 8 joint targets. False = aborted (IMU lost; robot halted and sitting).
bool rlStep(float t, float j[8]) {
  float g[3], w[3];
  if (mpuReadSim(g, w)) {
    for (int i = 0; i < 3; i++) { rlGrav[i] = g[i]; rlGyro[i] = w[i]; }
    rlImuFails = 0;
  } else if (++rlImuFails > 10) {        // a few missed reads reuse the last one; 10 in a row = stop
    haltThen("rl walk: IMU lost", "sit");
    return false;
  }
  float obs[RL_N_OBS];
  float gl[3] = {rlGrav[0] - rlGravZero[0], rlGrav[1] - rlGravZero[1], rlGrav[2] - rlGravZero[2] - 1};
  float n = sqrtf(gl[0] * gl[0] + gl[1] * gl[1] + gl[2] * gl[2]);   // auto-level: start tilt -> (0, 0, -1)
  for (int i = 0; i < 3; i++) { obs[i] = rlGyro[i] - rlGyroBias[i]; obs[3 + i] = gl[i] / n; }
  for (int i = 0; i < 8; i++) obs[6 + i] = rlAct[i];                // last action
  rlClockSwing(t, &obs[14]);
  rlPolicy(obs, rlAct);
  rlTargets(t, rlAct, j);
  if (millis() - rlLogMs >= 1000) {      // 1 line per second on the MCU monitor
    rlLogMs = millis();
    String s = "rl t=" + String(t, 2) + " grav " + String(obs[3], 3) + " " + String(obs[4], 3) +
               " gyro " + String(obs[0], 2) + " " + String(obs[1], 2) + " " + String(obs[2], 2) + " act";
    for (int i = 0; i < 8; i++) s += " " + String(rlAct[i], 2);
    Monitor.println(s);
  }
  return true;
}

// 8 joint targets of motion k at time t (s).
void motionTargets(MotionKind k, float sign, int reps, float dur, float t, float j[8]) {
  switch (k) {
    case MO_WALK: {                                                // both sides the same way
      if (isRlWalk(k, sign)) { rlGaitJoints(t, j); break; }       // RL: reference gait only (motion_check);
                                                                   // motionUpdate adds the policy's residual
      float s = sign * gait.stride;
      walkJoints(gait, t, dur, s, s, gait.sway, j); break;
    }
    case MO_TURN: {                                                // right turn: left side pushes forward
      float s = sign * gait.turnStride;
      walkJoints(gait, t, dur, s, -s, gait.turnSway, j); break;
    }
    case MO_WAVE:   waveJoints(gait, t, reps, j); break;
    case MO_WIGGLE: wiggleJoints(gait, t, reps, j); break;
    case MO_PAW:    pawJoints(gait, t, j); break;
    case MO_PUSHUP: pushupJoints(gait, t, reps, j); break;
    case MO_BOUNCE: bounceJoints(gait, t, reps, j); break;
    case MO_NOD:    nodJoints(gait, t, reps, j); break;
    case MO_KICK:   kickJoints(gait, t, reps, j); break;
    default:        homeJoints(gait, j);
  }
}

MotionKind motionByName(const String &name) {
  for (int i = 1; i < MO_COUNT; i++) if (name == MOTION_NAMES[i]) return (MotionKind)i;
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
  n = constrain(n, 1, (k == MO_WALK || k == MO_TURN) ? 10 : 3);   // shake_paw ignores n
  return "";
}

String startMotion(MotionKind k, const String &arg, int n) {
  float sign;
  String err = motionArgs(k, arg, n, sign);
  if (err.length()) return err;
  if (!pcaReady()) return "error: PCA9685 missing";
  bool rl = isRlWalk(k, sign);
  if (rl && !mpuReady()) return "error: the RL walk needs the IMU (MPU-6050 not answering)";
  sweepCh = -1;
  skillIdx = -1;
  moKind = k; moReps = n; moSign = sign; moDur = motionDur(k, sign, n); moPrep = true;
  moRl = rl; rlCalib = false;
  float h[8];
  if (rl) rlGaitJoints(0, h);          // the policy was trained from the reference gait's start pose
  else homeJoints(gait, h);
  for (int j = 0; j < N_JOINTS; j++) setJointTarget(j, h[j]);
  syncJointRates();
  for (int j = 0; j < N_JOINTS; j++)
    if (!jointOn[j]) { enableNext = j; enableLastMs = millis() - ENABLE_GAP_MS; break; }
  return String("started ") + MOTION_NAMES[k];
}

void motionStop() { moKind = MO_NONE; moPrep = false; moRl = false; rlCalib = false; }

// Called from loop().
void motionUpdate() {
  if (moKind == MO_NONE) return;
  unsigned long now = millis();
  if (moPrep) {                        // wait until the home pose is reached
    if (jointsMoving()) return;
    moPrep = false;
    moStartMs = now;
    moLastTickMs = now - 1000;
    if (moRl) {                        // RL walk: hold still first and measure the IMU (rlCalibrate)
      rlCalib = true; rlCalibN = 0;
      for (int i = 0; i < 3; i++) rlGyroBias[i] = rlGravZero[i] = 0;
      for (int i = 0; i < 8; i++) rlAct[i] = 0;
      return;
    }
  }
  if (now - moLastTickMs < (unsigned long)(1000 / GAIT_HZ)) return;
  moLastTickMs = now;
  if (rlCalib) {
    if (!rlCalibrate(now, moStartMs)) return;
    rlCalib = false;
    if (rlCalibN < 10) {               // IMU did not answer while holding still
      haltThen("rl walk: no IMU readings", "sit");
      return;
    }
    moStartMs = now;                   // t = 0 for the policy and the reference gait
  }
  float t = (now - moStartMs) / 1000.0f;
  bool done = t >= moDur;
  if (done) t = moDur;
  float j[8];
  if (moRl) {
    if (!rlStep(t, j)) return;         // IMU lost: already halted
  } else {
    motionTargets(moKind, moSign, moReps, moDur, t, j);
  }
  for (int i = 0; i < N_JOINTS; i++) {
    setJointTarget(i, j[i]);
    jointRate[i] = moRl ? RL_SLEW_MAX : SLEW_MAX;   // follow the motion; it is designed to stay under this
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
// Stop everything now, freeze in place, then run a safe pose skill ("sit" or "lie_down").
String haltThen(const char *why, const char *safeSkill) {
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
  if (!allOn) return "halted (some joints limp, not moving them)";
  startSkill(safeSkill);
  return String("halted, ") + safeSkill;
}

String haltAndSit(const char *why) { return haltThen(why, "sit"); }

void heartbeatUpdate() {
  bool moving = skillIdx >= 0 || moKind != MO_NONE || jointsMoving();
  if (!moving) return;
  if (skillIdx >= 0 && (String(SKILLS[skillIdx].name) == "sit" ||
                        String(SKILLS[skillIdx].name) == "lie_down")) return;   // already a safe action
  if (millis() - lastPythonMs > HEARTBEAT_MS) {
    haltAndSit("heartbeat lost");
    lastPythonMs = millis();           // don't re-trigger every loop
  }
}

// ---------------------------------------------------------------- fall reflex (safety rule 4, 12-07)
// |pitch| or |roll| > FALL_DEG for > FALL_MS -> stop everything at once and lie_down, here on
// the MCU (no Python/LLM involved). Only if the servos are on (a limp robot is left limp).
// Fires once per fall: re-armed after FALL_REARM_MS upright again. Accelerometer-only tilt
// (mpuPitchRoll) is enough at 45 deg / 0.3 s: walking accelerations are far below 1 g and the
// 0.3 s filters out bumps; no gyro / complementary filter yet.
// Python learns about it from skill_state ("... fell", until the next run_skill) and from
// get_state (upright=false while tilted, "falls" count).
const float FALL_DEG = 45;
const unsigned long FALL_MS = 300, FALL_REARM_MS = 1000, FALL_READ_MS = 20;
bool fallArmed = true;
bool fellSinceRun = false;             // a fall happened since the last run_skill
int fallCount = 0;                     // since boot
unsigned long fallTiltMs = 0, fallUprightMs = 0, fallLastReadMs = 0;
bool fallTilted = false;

void fallUpdate() {
  if (!USE_MPU || imuOff || !mpuOk) return;   // mpuOk: set at boot / by mpuReady()
  unsigned long now = millis();
  if (now - fallLastReadMs < FALL_READ_MS) return;    // 50 Hz is plenty
  fallLastReadMs = now;
  float p, r;
  if (!mpuPitchRoll(p, r)) return;
  bool tilted = fabsf(p) > FALL_DEG || fabsf(r) > FALL_DEG;
  if (tilted != fallTilted) {          // state changed: restart the matching timer
    fallTilted = tilted;
    if (tilted) fallTiltMs = now; else fallUprightMs = now;
  }
  if (!tilted) {
    if (!fallArmed && now - fallUprightMs >= FALL_REARM_MS) {
      fallArmed = true;
      Monitor.println("fall reflex re-armed (upright again)");
    }
    return;
  }
  if (!fallArmed || now - fallTiltMs < FALL_MS) return;
  fallArmed = false;
  fallCount++;
  fellSinceRun = true;
  Monitor.println("FALL: pitch=" + String(p, 0) + " roll=" + String(r, 0));
  haltThen("fall reflex", "lie_down");
}

// ---------------------------------------------------------------- Bridge functions
// If the PCA9685 was not found at boot (e.g. loose wire, fixed later), retry the
// init whenever a function needs it.
bool pcaReady() {
  if (!pcaOk) pcaOk = pcaBegin();
  return pcaOk;
}

// Called from loop(): every 5 ms re-read one thing on the PCA9685 (MODE1/MODE2/PRE_SCALE, or one
// of the 16 channels; a full round takes ~85 ms) and repair it if it isn't what we wrote.
// Catches bad writes that hit the wrong register (another channel, MODE1, ALL_LED). A mismatch
// is re-read before acting (channel: twice, mode registers: 3x), because READS glitch too.
const unsigned long PCA_GUARD_MS = 5;
unsigned long pcaGuardLastMs = 0;
int pcaGuardItem = 0;                    // 0 = mode registers, 1..16 = channel item-1

bool pcaModeOk() {
  int m1 = pcaRead(0x00), m2 = pcaRead(0x01), pre = pcaRead(0xFE);
  return m1 >= 0 && (m1 & 0x7F) == 0x20 && m2 == 0x04 && pre == 121;   // bit 7 = RESTART flag, ignore
}

bool pcaChOk(uint8_t ch) {
  uint16_t on, off;
  return pcaReadCh(ch, on, off) && on == pcaShadowOn[ch] && off == pcaShadowOff[ch];
}

bool pcaGuardOn = true;                  // pca_guard(0/1) turns it off/on (bus debugging)
void pcaGuardUpdate() {
  if (!pcaOk || !pcaGuardOn) return;
  unsigned long now = millis();
  if (now - pcaGuardLastMs < PCA_GUARD_MS) return;
  pcaGuardLastMs = now;
  int item = pcaGuardItem;
  pcaGuardItem = (pcaGuardItem + 1) % 17;
  if (item == 0) {
    if (pcaModeOk() || pcaModeOk() || pcaModeOk()) return;   // 3 bad reads in a row before acting
    // Mode / prescale wrong (e.g. asleep = all servos limp, or wrong PWM frequency): redo the
    // init (all outputs full-off for ~1 ms), then put every channel back.
    uint16_t on[16], off[16];
    memcpy(on, pcaShadowOn, sizeof(on)); memcpy(off, pcaShadowOff, sizeof(off));
    pcaBegin();
    for (int ch = 0; ch < 16; ch++) if (on[ch] != 0 || off[ch] != 0x1000) pcaSet(ch, on[ch], off[ch]);
    pcaGuardFixes++;
    Monitor.println("PCA guard: mode registers were wrong, re-initialised");
    return;
  }
  uint8_t ch = item - 1;
  if (pcaChOk(ch) || pcaChOk(ch)) return;
  pcaSet(ch, pcaShadowOn[ch], pcaShadowOff[ch]);
  pcaGuardFixes++;
  Monitor.println("PCA guard: ch " + String(ch) + " was wrong, rewritten");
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
  s += " | pca retries=" + String(pcaWriteRetries) + " fails=" + String(pcaWriteFails) +
       " guard_fixes=" + String(pcaGuardFixes);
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
  releaseJoint(jointForChannel(ch));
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
  releaseJoint(jointForChannel(ch));
  pcaSet(ch, 0x1000, 0);                 // LEDn_ON_H bit 4 = full-on, full-off bit clear
  return "ch " + String(ch) + " full on";
}

// Diagnostics: hold a channel at a fixed angle (no sweep).
String servoHold(int ch, int deg) {
  if (!pcaReady()) return "PCA9685 missing";
  if (ch < 0 || ch > 15) return "bad channel";
  sweepCh = -1;
  releaseJoint(jointForChannel(ch));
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
  releaseJoint(jointForChannel(ch));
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
  return "idle posture=" + posture + (fellSinceRun ? " fell" : "");
}

// run_skill(name, arg, n): start a skill without blocking (Python polls skill_state, so
// halt never waits behind a running skill). arg = direction (walk/turn) or text (show_text).
String runSkill(String name, String arg, int n) {
  heartbeat();
  fellSinceRun = false;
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
         " wave_fl_knee=" + String(gait.waveFlKnee, 1) + " roll=" + String(gait.roll, 1);
}

// gait_set(name, value): tune without reflashing (lost on reset). Check with motion_check.
String gaitSet(String name, float v) {
  heartbeat();
  if (moKind != MO_NONE) return "error: busy";
  name.trim();
  if (name == "period") gait.period = constrain(v, 0.8f, 6.0f);
  else if (name == "stride") gait.stride = constrain(v, 0.0f, 40.0f);
  else if (name == "lift") gait.lift = constrain(v, 0.0f, 20.0f);
  else if (name == "height") gait.height = constrain(v, GAIT_HEIGHT_MIN, GAIT_HEIGHT_MAX);
  else if (name == "sway") gait.sway = constrain(v, 0.0f, 20.0f);
  else if (name == "gap") gait.gap = constrain(v, 0.05f, 0.6f);
  else if (name == "bias") gait.bias = constrain(v, -15.0f, 15.0f);
  else if (name == "turn_stride") gait.turnStride = constrain(v, 0.0f, 40.0f);
  else if (name == "turn_sway") gait.turnSway = constrain(v, 0.0f, 20.0f);
  else if (name == "wave_lean") gait.waveLean = constrain(v, 0.0f, 30.0f);
  else if (name == "wave_fl_knee") gait.waveFlKnee = constrain(v, -15.0f, 15.0f);
  else if (name == "roll") gait.roll = constrain(v, -8.0f, 8.0f);   // 12-08, walk/turn only (legs.h)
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
  bool rl = isRlWalk(k, sign);         // RL walk: checks the reference gait only (the policy needs the IMU)
  float dur = motionDur(k, sign, n), dt = 1.0f / GAIT_HZ;
  float lo[8], hi[8], vmax[8] = {0}, prev[8], j[8], h[8];
  if (rl) rlGaitJoints(0, h); else homeJoints(gait, h);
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
  String s = String(rl ? "RL reference " : "") + name + " x" + String(n) + " " + String(dur, 1) + "s home_err=" + String(homeErr, 2);
  int bad = 0;
  for (int i = 0; i < 8; i++) {
    bool clamp = lo[i] < CAL[i].minDeg - 0.05f || hi[i] > CAL[i].maxDeg + 0.05f;
    bool fast = vmax[i] > (rl ? RL_SLEW_MAX : SLEW_MAX);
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
  s += ",\"upright\":" + String(upright ? "true" : "false");
  s += ",\"falls\":" + String(fallCount) + "}";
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

// ---------------------------------------------------------------- one thread at a time (12-08)
// Arduino_RouterBridge 0.4.4 bug: its background thread (update() -> get_rpc(req) with no tag)
// also picks up the provide_safe requests, so the "safe" handlers below really ran IN PARALLEL
// with loop(). Both use the I2C bus (Wire is not thread-safe) and the joint/skill state -> interleaved
// I2C transfers: corrupted servo writes (servos thrashing), wrong/0xFF IMU reads. Measured 12-08:
// ~25% of Bridge-side PCA reads wrong while loop() used the bus, 0 of 3000 when the MCU alone did it.
// Fix: loop() holds loopLock for its whole pass and every Bridge handler takes it too (Locked<fn>).
#include "loop_lock.h"                  // LoopLock + Locked<fn>

// ---------------------------------------------------------------- I2C bus debugging (12-08)
String pcaGuard(int on) { pcaGuardOn = on != 0; return String("pca guard ") + (pcaGuardOn ? "on" : "off"); }
String imuUse(int on) {
  imuOff = on == 0;
  if (imuOff) mpuOk = false;
  return String("imu ") + (imuOff ? "off (not touched)" : (mpuReady() ? "on, ok" : "on, NOT answering"));
}

// bus_test(n, khz): n rounds of [read PRE_SCALE (expect 121) + write/read-back on PCA channel 8
// (NO servo on it)], back to back on the MCU (nothing else touches the bus meanwhile).
// khz > 0 runs it at that I2C clock, then goes back to 100 kHz. Channel 8 ends full-off.
String busTest(int n, int khz) {
  if (!pcaReady()) return "PCA9685 missing";
  n = constrain(n, 1, 2000);
  if (khz > 0) I2C.setClock((uint32_t)khz * 1000);
  int rdOk = 0, rdWrong = 0, rdFail = 0, wrOk = 0, wrBad = 0, wrFail = 0;
  unsigned long t0 = millis();
  for (int i = 0; i < n; i++) {
    int v = pcaRead(0xFE);
    if (v == 121) rdOk++; else if (v < 0) rdFail++; else rdWrong++;
    uint16_t off = 200 + (i * 37) % 300, on, roff;          // changing value each round
    if (!pcaWriteRaw(8, 0, off)) { wrFail++; continue; }
    if (!pcaReadCh(8, on, roff)) wrFail++;
    else if (on == 0 && roff == off) wrOk++; else wrBad++;
  }
  unsigned long ms = millis() - t0;
  pcaSet(8, 0, 0x1000);
  if (khz > 0) I2C.setClock(100000);
  return "n=" + String(n) + " khz=" + String(khz > 0 ? khz : 100) + " | read ok=" + String(rdOk) +
         " wrong=" + String(rdWrong) + " fail=" + String(rdFail) + " | write+verify ok=" + String(wrOk) +
         " mismatch=" + String(wrBad) + " fail=" + String(wrFail) + " | " + String(ms) + " ms";
}

// ---------------------------------------------------------------- setup / loop
// rl_selftest(): runs the C policy and reference gait on the vectors from tools/export_policy.py
// (computed by tools/rl_reference.py) and reports the largest differences + time per policy step.
String rlSelftest() {
  float act[8], j[8], errA = 0, errG = 0;
  unsigned long t0 = micros();
  for (int n = 0; n < RL_N_TESTS; n++) {
    rlPolicy(&RL_TEST_OBS[n * RL_N_OBS], act);
    for (int k = 0; k < RL_N_ACT; k++) errA = max(errA, fabsf(act[k] - RL_TEST_ACT[n * RL_N_ACT + k]));
  }
  unsigned long us = (micros() - t0) / RL_N_TESTS;
  for (int n = 0; n < RL_N_GAIT_TESTS; n++) {
    rlGaitJoints(RL_GAIT_TEST_T[n], j);
    for (int i = 0; i < 8; i++) errG = max(errG, fabsf(j[i] - RL_GAIT_TEST_DEG[n * 8 + i]));
  }
  bool ok = errA < 1e-3f && errG < 0.01f;
  return "policy max_err " + String(errA, 6) + " (" + String(us) + " us/step), gait max_err " +
         String(errG, 4) + " deg, WALK_RL " + String(WALK_RL) + (ok ? " | OK" : " | FAIL");
}

// rl_imu(): what the policy would see right now (sim frame, before auto-level / gyro-bias removal).
// Level: grav 0 0 -1. Nose down -> grav y < 0. Right side down -> grav x < 0 (x = robot left).
String rlImu() {
  float g[3], w[3];
  if (!mpuReady() || !mpuReadSim(g, w)) return "imu unavailable";
  return "grav " + String(g[0], 3) + " " + String(g[1], 3) + " " + String(g[2], 3) +
         " | gyro rad/s " + String(w[0], 3) + " " + String(w[1], 3) + " " + String(w[2], 3);
}

void setup() {
  Monitor.begin();
  I2C.begin();
  I2C.setClock(100000);                  // 100 kHz: more margin on the long shared bus (400 kHz also worked for the PCA9685)
  if (&IMU_BUS != &I2C) {               // own bus only if the IMU is not on the header bus
    IMU_BUS.begin();
    IMU_BUS.setClock(100000);
  }
  pcaOk = pcaBegin();
  mpuOk = USE_MPU ? mpuBegin() : false;
  textBegin();

  Bridge.begin();
  Bridge.provide_safe("ping", Locked<ping>::call);
  Bridge.provide_safe("hw_status", Locked<hwStatus>::call);
  Bridge.provide_safe("get_imu", Locked<getImu>::call);
  Bridge.provide_safe("servo_test", Locked<servoTest>::call);
  Bridge.provide_safe("servo_busy", Locked<servoBusy>::call);
  Bridge.provide_safe("pca_dump", Locked<pcaDump>::call);
  Bridge.provide_safe("pca_full_on", Locked<pcaFullOn>::call);
  Bridge.provide_safe("servo_hold", Locked<servoHold>::call);
  Bridge.provide_safe("servo_off", Locked<servoOff>::call);
  Bridge.provide_safe("servos_all_off", Locked<servosAllOff>::call);
  Bridge.provide_safe("i2c_read", Locked<i2cReadReg>::call);
  Bridge.provide_safe("i2c_write", Locked<i2cWriteReg>::call);
  Bridge.provide_safe("joints_enable", Locked<jointsEnable>::call);
  Bridge.provide_safe("set_joint", Locked<setJoint>::call);
  Bridge.provide_safe("set_slew", Locked<setSlew>::call);
  Bridge.provide_safe("joints_state", Locked<jointsState>::call);
  Bridge.provide_safe("skill", Locked<skillCmd>::call);
  Bridge.provide_safe("skill_state", Locked<skillState>::call);
  Bridge.provide_safe("run_skill", Locked<runSkill>::call);
  Bridge.provide_safe("halt", Locked<halt>::call);
  Bridge.provide_safe("get_state", Locked<getState>::call);
  Bridge.provide_safe("gait_get", Locked<gaitGet>::call);
  Bridge.provide_safe("gait_set", Locked<gaitSet>::call);
  Bridge.provide_safe("motion_check", Locked<motionCheck>::call);
  Bridge.provide_safe("rl_selftest", Locked<rlSelftest>::call);
  Bridge.provide_safe("rl_imu", Locked<rlImu>::call);
  Bridge.provide_safe("pca_guard", Locked<pcaGuard>::call);
  Bridge.provide_safe("imu_use", Locked<imuUse>::call);
  Bridge.provide_safe("bus_test", Locked<busTest>::call);

  Monitor.println(hwStatus());
}

void loop() {
  LoopLock lock;                         // Bridge handlers wait until this pass is done (see Locked)
  sweepUpdate();
  jointsUpdate();
  skillUpdate();
  motionUpdate();
  textUpdate();
  heartbeatUpdate();
  fallUpdate();
  pcaGuardUpdate();
}
