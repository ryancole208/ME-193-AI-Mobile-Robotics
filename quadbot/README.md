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
sketch/matrix_text.h  non-blocking scrolling text on the LED matrix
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
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/mount_servos.py      # add channel numbers to do only those, e.g. 4
```

Channels 0-7 one at a time: slow sweep 90->60->120->90, hold 90 deg, fit the horn
(hip: leg straight down; knee: lower leg straight, in line with upper), Enter = servo limp + next,
`r` = redo sweep, `q` = quit. Ctrl-C turns every servo off.

## Calibrate joints (offset / direction / limits)

Robot in the air, servo battery on, quadbot app running. Saves `tools/calibration.json`
(so `tools` is mounted read-write here) and prints a C++ table for the sketch:

```bash
docker run --rm -it -v /var/run/arduino-router.sock:/var/run/arduino-router.sock \
  -v ~/ArduinoApps/quadbot/tools:/t --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/calibrate.py quick  # direction only; drop "quick" for full; add channel numbers to redo only those
```

Offset only (after refitting a horn; keeps directions and limits): replace `quick` with
`offset` (optionally followed by channel numbers). Nudge each joint until hip = leg straight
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
`off` = limp; `q` quits (limp). Pose angles are `P_STAND` etc. in `sketch/sketch.ino`.

Motions (math in `sketch/gait.h`): `walk forward 2`, `walk backward 1`, `turn left 2`,
`wave 2`, `wiggle 2`; `text HELLO` scrolls on the LED matrix. `check walk forward 3` runs the
motion math WITHOUT moving (limits, joint speed). `gait` shows the gait parameters,
`g lift 8` changes one live (period, stride, lift, height, sway, gap; `g reset`); values are
lost on reset, so put good ones into `GAIT_DEFAULT` in `gait.h`.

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
docker run --rm --network host -v ~/ArduinoApps/quadbot/tests:/t:ro --entrypoint python \
  ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/mq.py 60 "status:?" "cmd:wave hello"
```
