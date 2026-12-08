# 🐕 Quadbot

LLM-controlled 8-DOF quadruped on an Arduino UNO Q (ME193). Qwen 3.5 0.8B runs on the
board, turns natural-language MQTT requests into a list of skills, and the MCU executes
them with servo limits, slew limiting and safety reflexes.

**Start here:** [handoff.md](handoff.md) has the full spec, status and next tasks.

## Layout

```
app.yaml              App Lab manifest (llm brick + model)
python/main.py        entry point: builds LLM + MCU interface, starts the Brain
python/brain.py       MQTT, command queue, stop/status fast paths, LLM call, executor
python/skills.py      skill table, LLM-output parser, plan validator
python/mcu.py         MockMCU (no hardware) and BridgeMCU (real sketch, contract only)
python/prompts.py     system prompt + user-message builder (state + compact memory)
python/config.py      all flags/settings (MOCK_MCU, broker, topics, LLM, limits)
python/smoke_tests.py hardware smoke test (Bridge ping, I2C, IMU, one servo)
python/requirements.txt  paho-mqtt (already in the base image; listed like door-to-door-tracker)
sketch/sketch.ino     MCU: raw PCA9685 + MPU-6050 drivers, joints, poses, motions, Bridge functions
sketch/gait.h         walk/turn/wave/wiggle math (pure: time -> 8 joint targets)
sketch/legs.h         leg prototype switch (#define LEGS in sketch.ino) + shared types
sketch/legs_prototype1.h  42/40 mm legs: CAL, poses, GAIT_DEFAULT, motion constants (saved 12-07)
sketch/legs_prototype2.h  67.2/53.134 mm legs (12-07, current)
sketch/matrix_text.h  non-blocking scrolling text on the LED matrix
sketch/rl_walk.h      RL walk: reference gait + policy network + observation helpers (12-07)
sketch/policy_weights.h  GENERATED from policy/model_*.pt by tools/export_policy.py
policy/               RQD2's mjlab training files (walk_task.py, load_robot.py, robot.xml, model_999.pt); read-only
tools/rl_reference.py pure-Python twin of rl_walk.h (no PyTorch); tools/export_policy.py writes the weights
tools/imu_watch.py    prints IMU pitch/roll live (sign check; nothing moves)
tools/mount_servos.py interactive: sweep each servo, hold 90 deg while you fit the horn
tests/                validator + executor tests, LLM benchmark, MQTT test client
handoff.md            project memory between Claude Code sessions
```

## Run (on the board)

```bash
arduino-app-cli app stop  <whatever is running>        # start does NOT stop it (CLI 0.13.0)
arduino-app-cli app start ~/ArduinoApps/quadbot
arduino-app-cli app logs  ~/ArduinoApps/quadbot --follow
arduino-app-cli monitor                                 # MCU Monitor.print output
```

The first command after start takes ~90 s (model load); later ones 11-30 s.

Compile the sketch without starting the app:

```bash
arduino-cli compile --fqbn arduino:zephyr:unoq \
  --library ~/.arduino15/internal/Arduino_RouterBridge_0.4.4_*/Arduino_RouterBridge \
  ~/ArduinoApps/quadbot/sketch
```

## Mount servos (fit horns at 90 deg)

Quadbot app running (it flashes the sketch), servo battery on. Run in your own terminal
(needs `-it` for the Enter key; uses the Bridge through the router socket):

```bash
docker run --rm -it -v /var/run/arduino-router.sock:/var/run/arduino-router.sock \
  -v ~/ArduinoApps/quadbot/tools:/t:ro --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/mount_servos.py      # add JOINT numbers (0-7) to do only those, e.g. 4 = RL hip
```

Joints 0-7 one at a time (FL hip, FL knee, FR hip, FR knee, RL hip, RL knee, RR hip, RR knee;
PCA channels 14, 15, 0, 1, 12, 13, 2, 3 since 12-07, see `JOINT_CH` in the sketch): slow sweep 90->60->120->90, hold 90 deg, fit the horn
(hip: leg straight down; knee: lower leg straight, in line with upper), Enter = servo limp + next,
`r` = redo sweep, `q` = quit. Ctrl-C turns every servo off.

## Calibrate joints (offset / direction / limits)

Robot in the air, servo battery on, quadbot app running. Saves `tools/calibration.json`
(so `tools` is mounted read-write here) and prints a C++ table for the sketch:

```bash
docker run --rm -it -v /var/run/arduino-router.sock:/var/run/arduino-router.sock \
  -v ~/ArduinoApps/quadbot/tools:/t --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/calibrate.py quick  # direction only; drop "quick" for full; add joint numbers (0-7) to redo only those
```

Offset only (after refitting a horn; keeps directions and limits): replace `quick` with
`offset` (optionally followed by joint numbers 0-7). Nudge each joint until hip = leg straight
down, knee = lower leg straight, then `ok`.

Per joint: nudge to neutral (`+ - ++ -- =N ok`), say whether +10 deg moved it toward the
front, then nudge to the front and back limits. Convention:
`servo_deg = 90 + offset + direction * joint_deg`, joint_deg > 0 = toward the front.

## Try poses

Quadbot app running, servo battery on, robot in the air first:

```bash
docker run --rm -it -v /var/run/arduino-router.sock:/var/run/arduino-router.sock \
  -v ~/ArduinoApps/quadbot/tools:/t:ro --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/pose_test.py
```

Type `stand`, `sit`, `lie_down`, `bow`, `stretch`; `j <joint> <deg>` moves one joint;
`off` = limp; `q` quits (limp). Pose angles are `P_STAND` etc. in `sketch/legs_prototype2.h` (prototype1: `legs_prototype1.h`).

Motions (math in `sketch/gait.h`): `walk forward 2`, `walk backward 1`, `turn left 2`,
`wave 2`, `wiggle 2`, `pushup 2`, `bounce 2`, `nod 2`, `kick 1`, `shake_paw`; `text HELLO` scrolls on the LED matrix. `check walk forward 3` runs the
motion math WITHOUT moving (limits, joint speed). `gait` shows the gait parameters,
`g lift 8` changes one live (period, stride, lift, height, sway, gap, bias, turn_sway, roll; `g reset`); values are
lost on reset, so put good ones into `GAIT_DEFAULT` in the current `legs_prototypeN.h`.

## Tune sit / lie_down poses

Robot in the air, servo battery on, quadbot app running. Mounts the whole app (reads `CAL[]`
and the poses from the sketch, saves `tools/poses.json`):

```bash
docker run --rm -it -v /var/run/arduino-router.sock:/var/run/arduino-router.sock \
  -v ~/ArduinoApps/quadbot:/q --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /q/tools/pose_tune.py   # add sit or lie_down for only one
```

Goes to the current pose, then front hip, front knee, rear hip, rear knee in turn with
`+ - ++ -- =N ok` (joint degrees, left and right together). CAL limits are not applied, only
the servo's 0-180. At the end it prints the `P_SIT` / `P_LIE` lines; Claude puts them in
`legs_prototype2.h` and widens `CAL` only where the new poses need it.

## RL walk (walk forward)

`walk forward N` runs RQD2's RL policy (`policy/model_999.pt`, task `policy/walk_task.py`) on the MCU at 50 Hz:
reference gait (period 2.7 s, one "step" = one cycle) + the policy's correction, through the CAL clamp, a
250 deg/s speed cap (RL walk only), fall reflex and `stop`. At the start it holds the start pose 0.5 s and
zeroes the gyro drift and the standing tilt ("auto-level": needs a flat floor). `walk backward` and `turn`
use the IK gait.

- Back to the IK walk: `#define WALK_RL 0` in `sketch/sketch.ino`, restart the app.
- New checkpoint: copy it to `policy/`, run `python3 tools/export_policy.py policy/model_XXX.pt`, restart.
  If `walk_task.py` changed too (e.g. the retrain with the real 53.134 mm lower leg), first copy its
  `L_UPPER, L_LOWER` (and any changed gait constants) into `sketch/rl_walk.h` and `tools/rl_reference.py`:
  they are hard-coded and must match the training file. Then `rltest` must still say OK.
- Checks in `tools/pose_test.py` (nothing moves): `rltest` (C vs Python, must say OK), `rlimu` (what the
  policy reads: level = grav 0 0 -1, nose down -> grav y < 0, right side down -> grav x < 0),
  `check walk forward 3` (reference gait limits). `arduino-app-cli monitor` prints one line per second
  while it walks (grav, gyro, actions).

## Leg prototypes

`#define LEGS 2` near the top of `sketch/sketch.ino` picks the legs: `1` = prototype1
(42/40 mm links, the tested 12-05 robot), `2` = prototype2 (67.2/53.134 mm, 12-07). Each
`legs_prototypeN.h` holds everything that depends on the legs (lengths, CAL limits, poses,
gait defaults, motion constants); `gait.h` math and the rest of the sketch are shared. Change
the number, then restart the app to flash. LEGS 1 builds a firmware byte-identical to the 12-05 one.

## MQTT

Same setup as `door-to-door-tracker`: public broker **test.mosquitto.org:1883**, no
login, no TLS. Broker and topics are constants in `python/config.py`.

| Topic | Use |
|---|---|
| `ME193/q/ryan/cmd` | natural-language request; `stop` = halt now (no LLM) |
| `ME193/q/ryan/status` | any message -> status JSON (no LLM) |
| `ME193/q/ryan` | everything the robot says |
| `ME193/q/ryan/mock` | mock mode only: `battery=4.2`, `upright=no`, `reset` |

The broker is public: anyone who knows the topic can command the robot. `stop` and
the MCU safety limits still apply.

## Tests

```bash
python3 tests/test_skills.py                       # validator/parser, host python
python3 tests/test_bridge_mcu.py                   # BridgeMCU with a fake Bridge, host python
docker run --rm -v ~/ArduinoApps/quadbot:/q:ro --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /q/tests/test_brain.py   # executor (fake LLM)
python3 tests/bench.py python/prompts.py -1        # LLM demo commands + timings (app must run)
python3 tests/bench_skills.py python/prompts.py 3  # every skill: exact / extra / missed / rejected, 3 runs (app must run; robot doesn't move)
docker run --rm --network host -v ~/ArduinoApps/quadbot/tests:/t:ro --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/mq.py 60 "status:?" "cmd:wave hello"
```
