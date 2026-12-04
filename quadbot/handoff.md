# handoff.md — LLM-Controlled Quadruped on Arduino UNO Q

**Owner:** RQD2 (ME193)
**Last updated:** 2026-12-03 — Session 4 (gait + LED text on the robot, joint offsets, end-to-end MQTT). Start at section 8.
**Deadline:** 1 week from project start

---

## 0. Rules for every Claude Code session (read first)

1. Read this entire file before doing anything.
2. Each session is a fresh context. This file is the ONLY memory between sessions.
3. Do only the tasks listed under **"Next session: tasks"** (section 9). Keep scope small; RQD2 has limited time for code.
4. Prefer simple, readable code over clever code. Comment anything non-obvious.
5. Test what you build. If something can't be tested (hardware missing), say so explicitly.
6. Do NOT change the spec in sections 4–6 without recording the change and the reason in section 10 (Decision log).
7. Before ending the session, update:
   - Section 8 (Current status)
   - Section 9 (Next session: tasks)
   - Section 10 (Decision log) if anything changed
   - Section 11 (Known issues / unverified items)
   - Section 12 (Session log): add one entry
8. Items marked **[VERIFY]** are assumptions not yet confirmed on real hardware. Confirm or correct them, then remove the tag.
9. **Do NOT change the LLM side** (the model, `python/prompts.py`, the validator in `python/skills.py`, LLM settings in `python/config.py`) **until RQD2 explicitly asks to improve the model.** RQD2 (12-03): "I currently like the model where it is at." Suggested improvements are written down in section 11 ("LLM improvement suggestions") — offer them only if asked.
10. Do NOT use code from RQD2's `silly-walk-sim` app (a separate project). RQD2's RL walking sim (MJLab) is also his own separate work.

---

## 1. Project summary

A small 3D-printed quadruped robot (Petoi Bittle-style, 8 DOF) controlled by a small LLM running **on the Arduino UNO Q itself**. RQD2 sends natural-language messages over MQTT; the LLM interprets them, decides which skills to run (using live sensor state and recent conversation), and the robot executes them and replies over MQTT. The robot also reacts on its own to events (falling over, low battery) by asking the LLM what to do and reporting to RQD2.

**The LLM's job is interpretation and decision-making, not motor control.** It turns vague/emotional/conditional requests ("cheer me up", "only walk if your battery is OK", "do that again but backwards") into sequences of predefined skills. Real-time control stays on the microcontroller.

Grading emphasizes risk taken. MuJoCo simulation is a **stretch goal only** if the real robot walks with time to spare.

---

## 2. Hardware (decided)

| Item | Details |
|---|---|
| Controller | Arduino UNO Q (Linux side: Qualcomm QRB2210, Debian, 3.6 GB RAM; MCU side: STM32). Board id `arduino,imola` confirmed. |
| LLM | Qwen 3.5 0.8B, zero-shot, via App Lab's built-in `llm` brick (llama.cpp). No fine-tuning. |
| Leg servos | 8 × MG90S (metal gear micro), plus spares |
| Servo driver | PCA9685 16-channel, I²C address **0x57** (replacement board, Session 3; the first board was 0x40). `PCA_ADDR` in sketch. |
| IMU | MPU-6050 (GY-521 breakout), I²C address 0x68. No magnetometer → yaw drifts. |
| Servo power | 4 × AAA NiMH (4.8 V nominal, ~5.4 V fresh) in a switched holder, direct to PCA9685 V+. No converter. |
| UNO Q power | Separate USB power bank via USB-C |
| Frame | 3D printed, designed by RQD2 (not started as of Session 0) |

### Wiring

- **PCA9685 OE pin must be wired to GND.** This board does not pull OE low itself: with OE floating, every output stayed off (0 V on the PWM pins, servos dead) even though I2C and registers were correct. Found Session 2b.
- AAA pack (+ through switch) → PCA9685 V+ terminal; 1000–2200 µF capacitor (≥10 V) across V+/GND.
- UNO Q 3.3 V → PCA9685 VCC and MPU-6050 VCC.
- UNO Q **header** SDA/SCL → PCA9685 and MPU-6050 (shared I²C bus, now run at 100 kHz). In the sketch this is `Wire`; the Qwiic connector would be `Wire1` (from RQD2's working silly-walk-sim app).
- All grounds joined: battery −, PCA9685 GND, UNO Q GND. Servo current never flows through the UNO Q.
- Battery voltage divider: two 10 kΩ resistors, midpoint → analog pin **A0** [VERIFY pin choice]. Reads half the pack voltage (5.6 V → 2.8 V, safe for 3.3 V ADC).

### Servo channel map (PCA9685)

| Channel | Joint |
|---|---|
| 0 | Front-left hip |
| 1 | Front-left knee |
| 2 | Front-right hip |
| 3 | Front-right knee |
| 4 | Rear-left hip |
| 5 | Rear-left knee |
| 6 | Rear-right hip |
| 7 | Rear-right knee |

### Servo conventions

- PWM 50 Hz. Pulse range start conservative: 600–2400 µs, center 1500 µs [VERIFY per servo]. The PCA9685 internal oscillator is ±~5%, so real pulse widths may be off a little; calibration offsets absorb this.
- Neutral (90°): hip = upper leg pointing straight down; knee = lower leg at 90° to upper leg.
- Horns are attached with every servo commanded to 90° first.
- Left/right sides are mirrored → each joint has a direction sign in the calibration table.
- Calibration table per joint: `offset_deg`, `direction` (+1/−1), `min_deg`, `max_deg`. All commands are clamped to min/max. **No command from anywhere (including the LLM) may exceed these limits.**
- At MCU boot every PCA9685 output is set to full-off (servos limp) until something commands them.

---

## 3. System architecture

```
 MQTT broker
     │
     ▼
┌─────────────── UNO Q Linux side (Python, App Lab app) ───────────────┐
│ mqtt_client  → command queue → LLM (Qwen 3.5 0.8B) → parser/validator │
│      ▲                                                     │          │
│      └──── replies / status / event reports ◄── executor ◄─┘          │
│                                                  │  ▲                 │
└──────────────────────────────────────────────────┼──┼─────────────────┘
                                         Bridge RPC │  │ state (posture, IMU, battery, progress)
┌──────────────────────── UNO Q MCU side (sketch) ─▼──┴─────────────────┐
│ skill runner (keyframes + interpolation) → PCA9685 → 8 servos         │
│ MPU-6050 (pitch/roll, fall detect) · battery ADC · LED matrix text    │
│ SAFETY REFLEXES: fall → stop + lie_down; low battery → sit; heartbeat │
└───────────────────────────────────────────────────────────────────────┘
```

### Responsibilities

**Linux side (Python):** MQTT connect/subscribe/publish; `stop` and `/status` fast paths (no LLM); build prompt with live state; call LLM; parse + validate JSON; run actions in order via Bridge; publish replies; event handling (ask LLM for recovery plan after MCU reports a fall/low battery).

**MCU side (sketch):** all real-time work. Servo output with slew-rate limiting (caps current peaks), staggered servo startup, skill keyframe sequences, IMU reading + complementary filter for pitch/roll, fall detection, battery reading, LED matrix text, safety reflexes, heartbeat failsafe (if Linux side silent > 5 s while moving → sit).

**Bridge (verified Session 1):**
- Python: `from arduino.app_utils import Bridge`; `Bridge.call("name", *args, timeout=10)` returns the value directly; raises `ValueError` (unknown method), `TimeoutError`, `RuntimeError`. Round trip measured at **14 ms**.
- Sketch: `#include <Arduino_RouterBridge.h>`, `Bridge.begin()`, then `Bridge.provide_safe("name", fn)`. **Use `provide_safe`** (runs the handler inside `loop()`) for anything touching I²C/servos; plain `provide` runs in another thread. Returning `String` works.
- MCU log: `Monitor.begin()` / `Monitor.println(...)`, read with `arduino-app-cli monitor`.
- Fast stream MCU → Python later: `Bridge.notify("name", ...)` + Python `Bridge.provide("name", fn)`.

### I²C drivers

No third-party Arduino libraries. PCA9685 and MPU-6050 are driven with raw register writes over `Wire` (see `sketch/sketch.ino`). This avoids the library-compatibility risk on the Zephyr core. Do NOT use code from `silly-walk-sim` (RQD2, 12-03: different project). Write the IMU filter here.

### Mock mode (important)

`MOCK_MCU=True` (default now, `python/config.py`) uses `mcu.MockMCU`: logs each skill, sleeps a plausible time, tracks posture; battery/upright can be changed live over MQTT (`ME193/q/RQD2/mock`: `battery=4.2`, `upright=no`, `reset`). `MOCK_MCU=False` uses `mcu.BridgeMCU`, which defines the **Bridge contract the sketch must implement in Session 3/4**:
- `run_skill(String json) -> String` `"ok"` | `"stopped"` | `"error: ..."` — blocks until the skill ends or is halted; json is the validated action dict, e.g. `{"skill":"walk","direction":"forward","steps":3}`.
- `halt() -> String` — stop motion now, sit. Called from the MQTT thread while `run_skill` may be running, so on the sketch it must NOT wait behind `run_skill` (plain `provide` setting a flag, or `run_skill` returning immediately and the skill running from `loop()` — decide in Session 3).
- `get_state() -> String` — JSON `{"posture","battery_v","pitch","roll","upright"}`.
`wait` and `send` never reach the MCU (handled in Python).

### Python modules (Session 2)
`main.py` (build LLM + MCU, start Brain) · `brain.py` (MQTT thread: stop/status/mock fast paths; worker thread: queue → LLM → validate → execute) · `skills.py` (skill table, parser, validator) · `mcu.py` · `prompts.py` · `config.py` · `smoke_tests.py` (hardware test only). Tests in `tests/` (see README).

---

## 4. MQTT spec

**Broker:** `test.mosquitto.org:1883`, no login, no TLS — same setup as RQD2's `door-to-door-tracker` app (decision 11-30). Constants `BROKER`/`PORT` in `python/config.py`. Verified Session 2 (round trip ~0.4 s). Public broker: anyone who knows the topics can command the robot; accepted, `stop` and MCU limits still apply.

| Topic | Direction | Purpose |
|---|---|---|
| `ME193/q/RQD2/cmd` | RQD2 → robot | Natural-language requests, run through the LLM |
| `ME193/q/RQD2/status` | RQD2 → robot | Any message → instant status reply, no LLM |
| `ME193/q/RQD2` | Robot → RQD2 | Replies, status, event reports, `send` skill messages |
| `ME193/q/RQD2/mock` | RQD2 → robot | **Mock mode only**: `battery=4.2`, `upright=no`, `reset` (added Session 2 for testing) |

**Fast paths (bypass LLM):**
- `cmd` payload exactly `stop` (case-insensitive) → clear queue, halt, sit. Reply "Stopped."
- anything on `/status` → publish status JSON immediately.

**Status JSON (published to `ME193/q/RQD2`):**
```json
{"state": "executing", "current": "walk forward (step 2 of 3)", "queue": 1, "posture": "standing", "battery_v": 5.1, "upright": true, "last_cmd": "walk forward 3 steps then sit"}
```
`state` ∈ `idle`, `thinking`, `executing`, `fallen`, `low_battery`.

Commands arriving while busy are queued (max 3; extras get "I'm busy, try again soon"). A queued command gets an immediate `Queued (N waiting): <text>` reply. The robot state for the LLM and the safety checks is read when the command *runs*, not when it was queued.

Python package: `paho-mqtt 2.1.0` is in the App Lab base image and also listed in `python/requirements.txt` (like door-to-door-tracker; installs in <1 s). Client: `mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)` (random client id — a fixed id could clash on a public broker), `connect_async` + `loop_start()` so it retries if the network is down.

---

## 5. Skills spec (12 skills)

| Skill | Arguments | Notes |
|---|---|---|
| `stand` | — | |
| `sit` | — | |
| `lie_down` | — | |
| `bow` | — | front low, rear high, return |
| `stretch` | — | front legs forward, body low, return |
| `walk` | `direction` (forward/backward), `steps` (1–10) | creep gait: one leg lifts at a time |
| `turn` | `direction` (left/right), `steps` (1–10) | |
| `wave` | `times` (1–3) | one front leg raised and waved (shift weight first) |
| `wiggle` | `times` (1–3) | side-to-side body shake |
| `wait` | `seconds` (1–5) | |
| `show_text` | `text` (≤20 chars) | LED matrix, scrolling |
| `send` | `topic` (must start `ME193/q/`), `message` (≤100 chars) | MQTT publish |

**Validator rules (Python, `skills.py`; policy decided Session 2): repair cosmetic problems, reject anything about motion or where messages go.**
- *Repaired:* extra args dropped (`{"skill":"sit","times":1}` → `sit`); `wait` with `times`/`duration` read as `seconds`; `show_text`/`send` text cleaned to printable ASCII and cut to 20/100 chars; a `show_text` empty after cleaning (emoji only) is dropped; numbers given as `3.0` or `"3"` accepted; skill/direction case-insensitive; plans > 8 actions cut to 8; missing reply → "Done."/"OK."; JSON missing its final `}` or `"}` is completed.
- *Rejected (whole plan, no motion):* unknown skill, missing arg, wrong type, out-of-range number, bad direction → "I didn't understand, please rephrase."; `walk`/`turn` when `upright=no` or battery low → specific reason; `send` topic not starting `ME193/q/`, containing `#`/`+`, or equal to our own `cmd`/`status` topic (would make the robot command itself) → "I can't send to topic ...".
- Safety is re-checked **before every action** while executing, so a fall or battery drop mid-plan stops the rest of the plan ("Stopped the plan: ...").

**Gait notes:** creep gait (3 legs always on ground) is required — MG90S torque is limited and creep gait keeps only ~2 servos moving at once (lower current peaks on AAA cells). Stand up one leg at a time. Limit joint speed.

---

## 6. LLM spec

- Model: Qwen 3.5 0.8B via App Lab `llm` brick. Model id **`llamacpp:Qwen3.5-0.8B-Q4_0`** (verified; it is the UNO Q default for the brick). Declared in `app.yaml` under `arduino:llm: model:` and passed to the constructor.
- Thinking mode is OFF: the llama.cpp service runs with `LLAMA_ARG_REASONING=off` by default, and the brick also strips any `<think>` block. Verified: replies contained no thinking.
- Python API (verified): `LargeLanguageModel(model=..., system_prompt=..., temperature=0.2, max_tokens=256, timeout=None)`, then `.with_memory(max_messages)`, `.chat(msg)` (blocking), `.chat_stream(msg)`, `.stop_stream()`, `.clear_memory()`.
- Conversation memory: **compact memory** (decision 11-30, Session 2). The brick's history is OFF (`with_memory(0)`); `brain.py` adds `Previous request:` and `Previous actions:` (the last plan that passed validation) to the user message instead.
- Server: llama.cpp, 4 threads, ctx 16384, container memory limit 2.5 GB. Reachable from the board host at `http://127.0.0.1:9999/v1/chat/completions` while the app runs (handy for benchmarks).
- **Measured latency:** prefill ≈ 11 tok/s, generation ≈ 4.7 tok/s. The static system prompt (now ~760 tokens) is cached by llama.cpp, so rules/examples there are free except on the first call. First call after app start: **~90 s** (model load). Session 2 with compact memory: short plans (1–2 actions) **11–18 s**, 3–4 action plans **21–30 s**. Generation is now the bigger part (~20 tokens per action in this JSON format). Session 1's brick memory (4 msgs) was 22–35 s because the sliding window breaks the cache after the system prompt every call.
- Temperature 0.2 (0 was tested in Session 2 and was worse). `max_tokens` 160 (longest valid plan seen: 98 tokens).

### Output format

```json
{"actions": [{"skill": "walk", "direction": "forward", "steps": 3}, {"skill": "sit"}], "reply": "Walked forward 3 steps and sat down."}
```

### Parsing

Strip code fences; take text from first `{` to last `}`; `json.loads`. On failure → reply "I didn't understand, please rephrase." No automatic retries. (`smoke_tests.try_parse_plan` implements this.)

### System prompt

The exact text is in `python/prompts.py` (`SYSTEM_PROMPT`). Changes from Session 0: state moved to the user message (decision 11-30); Session 2 added a mood guide, rules (only listed args, no emoji, ≤4 actions, default steps 2/times 1, reply ≤15 words, decide from CURRENT state, "if" conditions, `send` only when asked, "again" = previous actions with same numbers), a "scared" example, and removed the "do that again but backwards" example (the model copied its step count). The user message sent to the LLM is:

```
Robot state: posture=standing, battery=5.1V (ok), pitch=2deg, roll=-1deg, upright=yes
Previous request: walk forward 3 steps then sit
Previous actions: [{"skill": "walk", "direction": "forward", "steps": 3}, {"skill": "sit"}]
Request: <what RQD2 typed>
```
(The two `Previous` lines are left out until a plan has passed validation.)

### Event prompt (sent as the user message when MCU reports an event)

```
EVENT: {EVENT_DESCRIPTION}. The robot has already stopped safely.
Decide what to do next and tell RQD2 what happened. You may only use
stand, lie_down, wait, show_text, and send.
```

Event flow: MCU detects fall (|roll| or |pitch| > 45° for > 0.3 s) or low battery (< 4.4 V under no load) → MCU reflex makes robot safe immediately (no LLM) → Python is notified → calls LLM with event prompt → validates (only the 5 allowed skills) → executes → publishes reply to `ME193/q/RQD2`. Max ONE LLM recovery attempt per event.

### Demo test commands (a keyword parser would fail these)

- "You did great, celebrate!"
- "Show me you're tired"
- "Do that again but twice as many steps"
- "Only walk if your battery is fine"
- "Type Hi on the LED matrix and then send 'I am done' to ME193/q/RQD2"
- Push the robot over → event path triggers

---

## 7. Safety rules (non-negotiable)

1. Joint angle limits enforced on the MCU for every command.
2. Slew-rate limit on every joint.
3. Staggered servo enable at boot; ramp to stand pose slowly.
4. Fall → immediate stop + lie_down on the MCU, before any LLM involvement.
5. Low battery → sit, refuse walking.
6. Heartbeat failsafe: Linux silent > 5 s during motion → sit.
7. `stop` over MQTT always works, even while the LLM is thinking (important: LLM calls take 10–30 s).

---

## 8. Current status (end of Session 4, 12-03)

**The whole pipeline works on the real robot.** Natural-language MQTT command → Qwen 3.5 0.8B plan → validator → `BridgeMCU` → sketch → servos / LED matrix. Verified end to end on 12-03 ("wave hello and show HI on your screen", "wiggle twice, then sit down", "stand up and turn left 2 steps"; RQD2 saw the HI on the matrix).

| Area | State |
|---|---|
| Poses: stand, sit, lie_down, bow, stretch | ✅ work on the robot (re-checked after the new offsets; all 4 feet touch the ground) |
| wave | ✅ works (v3: feet slide forward under the body + rear crouch, `wave_lean` 18; FL knee 5° straighter, `wave_fl_knee` 5) |
| wiggle | ✅ works |
| walk | ⚠️ works but the feet SLIP — RQD2 is redesigning the feet (not a code issue). **Placeholder:** RQD2's RL policy (MJLab) will replace it |
| turn | ⚠️ worked after retune (bias 6, turn_sway 7) but rocked; **not re-checked since the offsets changed** |
| show_text (LED matrix) | ✅ works (own 3×5 font, non-blocking scroll) |
| Joint calibration | ✅ `CAL[]` offsets **+8, 0, −3, −12, +7, +3, −9, +7** (ch 0–7), directions confirmed twice, widened limits kept. FR knee −12 > half a tooth → horn probably one tooth off; refit only if that knee runs short |
| IMU | ❌ MPU-6050 dead (fried). Sketch is ready for a new module on **A4=SDA / A5=SCL** (`Wire2`), 5 V VCC. No fall detection until then: `get_state` reports upright=true, pitch/roll 0 |
| Battery monitoring | Dropped (RQD2's decision): battery reported as `ok`, never refuses |
| Safety | joint clamp + slew (CAL / 180 deg/s cap), staggered enable, `stop` → freeze + sit, heartbeat (moving + Python silent 5 s → sit). Fall reflex missing (no IMU) |
| LLM | zero-shot, unchanged. Sometimes drops part of a multi-part request or adds unasked actions — see section 11. **Leave it alone unless RQD2 asks** (rule 9) |

Tests: `tests/test_bridge_mcu.py` (fake Bridge), `tests/test_skills.py`, `tests/test_brain.py` all pass. On the MCU, `motion_check` passes for every motion at the current `GAIT_DEFAULT` (peak ~157 deg/s, no clamping). How to drive the robot from a PC over MQTT: README / section 4 (topics `ME193/q/RQD2/cmd`, `/status`, replies on `ME193/q/RQD2`).

### Earlier: end of Session 2

- **MQTT: PASS** on test.mosquitto.org (echo test, then the full pipeline).
- **Python pipeline in mock mode: working** and running on the board (`MOCK_MCU=True`). Verified over real MQTT: status JSON, `thinking`/`executing`/`idle`/`fallen`/`low_battery` states, queue (3) + "busy", `stop` while thinking (reply in ~0.3 s, plan discarded) and while executing (halts mid-skill), low-battery and fallen refusals, `send` skill.
- Tests: `tests/test_skills.py` 26/26, `tests/test_brain.py` 11/11 (fake LLM: mid-plan fall, stop during wait/thinking, queue, memory).
- **Demo commands (bench, compact memory, temp 0.2), best run:** "walk 3 then sit" ✓ · "again but twice as many steps" → walk 6 ✓ · "again but backwards" ✓ (one run gave 10 steps) · "celebrate" ✓ (wiggle/bow/HAPPY!) · "show me you're tired" ✗ usually (wiggle/bow, sometimes sit) · "only walk if battery is fine": low battery → refuses ✓ (but sometimes plans a walk; the validator blocks it), good battery → often does NOT walk ✗ · "Type Hi … send 'I am done'" ✓ (sometimes adds a bow or an extra "Ready!" send). Final live run: "sit, wait 3 s, wave" ✓ (105 s incl. model load); "tired" ✗ (repetition loop, rejected). The 0.8B model is noisy; the validator is what keeps it safe.
- Hardware (Session 2b, 12-02): PCA9685 + battery + 8 servos wired; MPU-6050 not yet. PCA9685 found at 0x40 and initialised (raw driver works). Servo mounting tool built: `tools/mount_servos.py` (README "Mount servos") + sketch functions `servo_busy`, `servo_off`, `servos_all_off`. **All 8 servos swept and all 8 horns mounted at 90 deg (12-02).** `BridgeMCU` and the sketch-side skill functions don't exist yet (Session 3/4).

**Session 3a (12-03):** legs on the frame, MPU-6050 wired (VCC 3.3 V, chip X forward, Y left → body axes = chip axes if chip faces up [VERIFY face up]). PCA9685 swapped for a new board at **0x57**: init, prescale and register writes verified (servo motion on the new board not yet seen — its OE must be tied to GND like the first one). **MPU-6050 FAILS:** WHO_AM_I = 0x68 reads fine, but writes are NACKed and after the wake write (PWR_MGMT_1=0x01) the chip vanishes ~0.3 s and comes back in reset state (0x40, asleep) → accel reads all 0. PCA9685 writes on the same bus are perfect, so it's the MPU module/its power or ground (brown-out when it wakes), not the code/bus. Sketch now: MPU reset + retried wake + readback (`mpuReady()` re-inits if asleep), `i2c_read`/`i2c_write` diagnostics, I2C 100 kHz. **Calibration tool written, not yet run:** `tools/calibrate.py` (README "Calibrate joints").

## 9. Next session: tasks

**Start here (after Session 4, 12-03).** Ask RQD2 which one he wants; don't start on all of them.
1. **New IMU (when RQD2 has it):** wire on A4/A5 (5 V VCC, GND shared, AD0 open). Check `hw_status` = `MPU6050 ok` and `get_imu` non-zero (no code change needed). Then: signs with X forward (tilt nose down / roll right), own complementary filter (NOT from silly-walk-sim), fall detection (|pitch| or |roll| > 45° for > 0.3 s) → stop + lie_down on the MCU, report to Python; `get_state` then gives real pitch/roll/upright.
2. **Re-check turn and walk after the offset change** (`tools/pose_test.py`: `turn left 2`, `walk forward 2`). Tune live with `g bias ..`, `g turn_sway ..`, `g turn_stride ..` (check with `check turn left 3` first), then put good values into `GAIT_DEFAULT` in `sketch/gait.h`. Walk slipping waits for RQD2's new feet.
3. **RL walking policy (when RQD2 has it):** it replaces `walkJoints()` as the source of the 8 joint targets per 50 Hz tick (`motionTargets()` / `motionUpdate()` in `sketch.ino`). Keep: joint order = PCA channel, joint degrees (+ = toward the front, hip 0 = leg down, knee 0 = straight), CAL limits, 180 deg/s cap, start/end at the home pose. turn/wave/wiggle stay procedural. Ask RQD2 for the policy's observation/action format; don't guess it.
4. **Session 5 (later):** MCU → Python event notify (fall) + the event prompt (`skills.EVENT_SKILLS`), demo-command testing.
5. **LLM improvements: only if RQD2 explicitly asks** (rule 9, section 11).

### Session 3–4 work notes (12-03), for reference

**Done 12-03 (3a, later):** calibration run (`tools/calibration.json`: hips L −1 / R +1, knees L +1 / R −1, offsets 0, limits hip ±45 knee ±60). Jitter gone (RQD2). Task 1 joint layer in sketch: `CAL[]` table, clamp, slew (default 60, max 180 deg/s), staggered enable 250 ms, all limp at boot; Bridge `joints_enable`, `set_joint(j,deg)`, `set_slew`, `joints_state`. Verified without motion (clamping, slew cap, limp at boot); **motion test not yet run.** Poses (task 2) need the knee geometry: at neutral the lower leg is horizontal, so standing needs large knee angles — check which way each lower leg points and whether ±60 is enough.

**Poses (task 2) written 12-03, not yet tried on the robot:** knee 0 is a STRAIGHT leg (RQD2: at neutral the lower legs point straight down; spec said 90° bend — see decision log). `P_STAND/P_SIT/P_LIE/P_BOW/P_STRETCH` (first guesses, "< >" knees) + keyframe runner (`skill(name)` non-blocking, `skill_state`). `tools/pose_test.py` to try them (README "Try poses"). Limits (hip ±45, knee ±60) may be too tight for a low sit/lie — widen per joint after looking.

**Pose test 1 (12-03, RQD2):** only sit and stand worked; from sit the robot could NOT stand back up (rear hips under too much torque: v1 sit had rear feet behind the hips). lie_down/bow/stretch failed (details not given). **Fix (v2, flashed, not yet tried):** pose moves are synchronized (`syncJointRates`: all joints of a keyframe arrive together), and every weight-bearing pose keeps knee = −2 × hip (foot under hip). Lowest such pose within limits = crouch (30/60), so sit/lie are only slightly lower than stand until knee limits are widened.

**Direction re-check (12-03, 14:25):** `calibrate.py quick` rerun for all 8 joints: identical directions to the first run, so `CAL[]` is confirmed and the pose failures are not a direction-sign problem. Next: try the v2 poses (`tools/pose_test.py`).

**IMU (12-03, later): MPU-6050 dead, replacement needed.** Re-attached on the shared header bus (VCC via PCA 3.3 V, then 5 V): WHO_AM_I read 0x68 every time and reg reads were stable, but every write was ACKed and ignored (PWR_MGMT_1 stuck 0x40 = sleep, SMPLRT_DIV/ACCEL_CONFIG writes did not stick, accel all 0). PCA writes on the same bus worked, Wire lib path identical to the working `unoq_wired_app`, so the chip was faulty (same symptom as 3a). Moved IMU to its own bus A4=SDA / A5=SCL (`Wire2` = I2C3, PC1/PC0): no ACK at all, and then the module stopped powering on (RQD2: fried). **Sketch now:** `IMU_BUS Wire2`, `USE_MPU 1`, `busFor(addr)` sends 0x68 to the IMU bus (incl. `i2c_read`/`i2c_write`), header scan skips 0x68. Flashed; PCA/poses unaffected. With a new module on A4/A5 (5 V VCC, GND shared) it should work with no code change: check `hw_status` = `MPU6050 ok`, then signs with X forward (nose down / roll right).

**Task 6 done (12-03, live-tested in the air):** sketch `run_skill(name,dir,n)` (non-blocking, starts a pose skill), `halt()` (freeze at current position, then sit; limp joints stay limp), `get_state()` JSON `{posture,moving,skill,imu,pitch,roll,upright}`; heartbeat: moving and no Python call for 5 s -> sit. `BridgeMCU` starts the skill and polls `skill_state` every 0.1 s (also feeds the heartbeat) -- this replaces the old "run_skill blocks" contract, so `halt` never waits behind a skill. walk/turn/wave/wiggle -> "Error: robot can't do 'walk' yet" (plan stops); show_text skipped with a log line (no LED matrix code yet). Posture name `sit` -> `sitting`. **No battery sensing (RQD2's decision):** battery_v None, battery_ok always True, LLM sees `battery=ok`. **No IMU:** upright assumed, pitch/roll 0. Live MQTT tests: "sit, wait 2 seconds, then stand" OK (97 s incl. model load, ~7 s motion); stop during a plan -> "Stopped." + MCU "halted, sitting", posture sitting 1 s later; "walk forward 3 steps" -> refused, no motion; heartbeat (slew 5, silent 7 s) -> sat. Offline: `tests/test_bridge_mcu.py` 11/11, test_skills 0 fail, test_brain 0 fail. Seen: "do a stretch" was planned as stand/bow/show_text/wiggle (model noise, not a bug). **Remaining Session 3:** IMU + fall reflex (new module, A4/A5), LED matrix text (task 4, optional). Then Session 4: creep gait, wave, wiggle.

**Session 4 started 12-03: walk / turn / wave / wiggle + LED text (math-checked, NOT yet run on the robot).**
- `sketch/gait.h`: pure functions, time -> 8 joint targets. Leg IK with **L_UPPER 42 mm, L_LOWER 40 mm** (RQD2; poses unchanged: knee = -2 x hip still puts the foot within ~1 mm of under the hip). Creep gait, leg order RL, FL, RR, FR; fore/aft body sway before each lift (no sideways joint); turn = skid steer (sides opposite); stride/lift/sway ramp in over the first half cycle and out over the last, so every motion starts/ends at the home pose (feet under hips at walking height). wave = shift body back, raise FR (hip 45), wave the lower leg. wiggle = roll (left/right height) + small fore/aft twist.
- Sketch: run_skill dispatches walk/turn/wave/wiggle/show_text; motions first move (synced, normal slew) to home, then set targets at 50 Hz with rate SLEW_MAX, then `stand`. halt/heartbeat/skill_state/get_state cover motions too. `gait_get`, `gait_set(name,value)` (live tuning, lost on reset), `motion_check(name,arg,n)` (math only, nothing moves: range vs CAL, joint speed vs 180 deg/s, start/end vs home). All in `tools/pose_test.py`.
- **Defaults** period 3.0 s, stride 24, lift 6, height 76, sway 6 mm, gap 0.15 (~8 mm/s). Limits that bind: front knee min -65 (caps lift: foot >= ~69 mm from the hip), straight leg at 82 mm (caps stride + sway), and knee SPEED (first try 2.4 s / lift 8 needed ~340 deg/s). motion_check: all motions OK, peak ~157 deg/s. Lift is small (6 mm): if the feet scuff, widen the FRONT knee min (-65 -> -75, like the rear +75) if the linkage allows, then raise lift.
- **Walking is a placeholder.** RQD2 is training an RL policy in MJLab (his own sim, separate project) for straight walking; it will replace `walkJoints()` as the source of the 8 joint targets per 50 Hz tick. Keep that seam (motionTargets / motionUpdate). turn/wave/wiggle stay procedural.
- LED text: `sketch/matrix_text.h`, own 3x5 font (A-Z, 0-9, punctuation; lower case drawn as upper), scrolls once at 90 ms/column, non-blocking (ArduinoGraphics scrolling blocks). Tested: "Hello RQD2!" scrolled and finished in 5.2 s.
- Python: BridgeMCU passes direction/text + steps/times, timeout 20 s + 4 s per step (text 15 s). `tests/test_bridge_mcu.py` all pass.
- **Robot test 1 (12-03, RQD2):** stand OK, wiggle OK, walk forward works but the feet SLIP (RQD2 is redesigning the feet - not a code issue), wave "kinda" (paw not high enough), turn FELL (robot is front heavy, motors sit slightly back).
- **v2 (flashed, not yet run on the robot):** wave goes into the SIT pose first (weight on the rear legs, body tilted back), then FR hip to 50 (max) and waves the knee -45..+10. New params: `bias` 4 mm (all feet forward = COM back, also in the home pose), `turn_stride` 16 (was 24), `turn_sway` 10 (was 6). The bigger turn sway needed a longer all-feet-down window: period 3.6, gap 0.3 (~6.7 mm/s). motion_check: everything OK, peak 157 deg/s. Tune turn live: `g bias 6`, `g turn_sway 12`, `g turn_stride 12` (check first).
- **Next:** test wave + turn on the robot; if turn still tips, raise bias / turn_sway (or lower the body: height) and say which way it falls.

**Later results (12-03):** wave v3 + turn retune worked; all offsets calibrated and in `CAL`; all poses + wave re-checked OK; end-to-end MQTT with the new skills OK (section 8, session log 4c–4f).

### Older task lists (Sessions 2b–3), kept for history
**(3a leftovers — done/obsolete):** MPU-6050 replaced → died, new one pending (see section 8). Calibration done (offsets in `CAL`).


Done 12-02: all 8 servos work, horns mounted at 90 deg. Next: wire the MPU-6050 and run the leftover test below (servo part already done). Calibration (task 1) needs the legs on the frame: measure per-joint offset/direction/min/max with the real linkage.
Before starting, if RQD2 has wired the chips (no new code needed):
- **Hardware test (leftover):** wire PCA9685 + MPU-6050 to header SDA/SCL; in `config.py` set `MOCK_MCU = False`, `RUN_BRIDGE_SMOKE_TEST = True`; restart; check the `MCU hardware:` log line shows `0x40` and `0x68`; tilt the board and watch `IMU:` lines; then one servo on channel 0 with battery power, `SERVO_TEST_CHANNEL = 0`, confirm the slow 90→60→120→90 sweep. Set `MOCK_MCU` back to `True` afterwards until Session 4.

Session 3 goal: MCU side (sketch), matching the Bridge contract in section 3.
1. Calibration table (offset/direction/min/max per joint) + clamp + slew-rate limiting; staggered enable; all outputs off at boot.
2. Poses: stand, sit, lie_down, bow, stretch (keyframes + interpolation).
3. IMU: own complementary filter (not from silly-walk-sim); fall detection (|pitch| or |roll| > 45° for > 0.3 s).
4. Battery ADC on A0 (verify pin/resolution), LED matrix scrolling text.
5. Safety reflexes: fall → lie_down, low battery → sit, heartbeat (> 5 s silence while moving → sit).
6. Bridge: `run_skill`, `halt`, `get_state`. Decide how `halt` interrupts a running `run_skill` (see section 3) and test `stop` over MQTT with `MOCK_MCU=False`.

Planned later sessions (adjust as needed):
- **Session 4:** Creep gait (walk/turn), wave, wiggle; end-to-end with real MCU.
- **Session 5:** Event handling (MCU → Python notify → LLM with event prompt, `skills.EVENT_SKILLS` already defined), demo-command testing, bug fixes. Optional LLM improvements listed in section 11.
- **Stretch:** MuJoCo model.

## 10. Decision log

| Date | Decision | Reason |
|---|---|---|
| 11-27 | Quadruped (8 DOF, creep gait) | Highest risk/interest; LLM plans, MCU controls |
| 11-27 | MG90S servos, 4×AAA NiMH direct | MG92B wouldn't arrive in time; AAA saves weight; NiMH avoids alkaline voltage sag |
| 11-27 | Qwen 3.5 0.8B zero-shot, no fine-tuning | Built into App Lab; native tool calling; 1-week timeline allows only one model |
| 11-27 | LLM handles interpretation, state reasoning, memory, and events | Literal command mapping would make the LLM pointless |
| 11-27 | MuJoCo is stretch-only | 1-week timeline |
| 11-30 | Robot state goes at the top of each user message, not in the system prompt | The llm brick fixes the system prompt when the object is created (it is stored in the memory buffer). A fixed system prompt is also cached by llama.cpp (568 tokens are reused each call). |
| 11-30 | Raw-register I²C drivers for PCA9685 and MPU-6050, no Adafruit/other libraries | Removes the library-compatibility risk on the Zephyr core; both chips need only a few registers. |
| 11-30 | Sketch Bridge handlers use `provide_safe` | Runs them in `loop()`, so I²C is never used from two threads at once. |
| 12-03 | LLM kept as is (no prompt/validator/model changes) | RQD2 likes the current behaviour. Improvement options recorded in section 11; implement only when RQD2 asks. |
| 12-03 | Walking = placeholder creep gait; RQD2's RL policy will replace walkJoints() | RQD2 is training a straight-walking policy in MJLab (his own sim). |
| 12-03 | Leg lengths 42 / 40 mm (upper / lower) | Measured by RQD2 after the leg redesign. |
| 12-03 | No battery monitoring (battery_v None, never "low") | RQD2: not doing battery life. Low-battery reflex and A0 divider dropped. |
| 12-03 | run_skill is non-blocking on the MCU; Python polls skill_state | MCU loop never blocks (slew/heartbeat keep running), halt is instant, polling = heartbeat. |
| 12-03 | IMU on its own bus Wire2 (A4/A5) | On the shared header bus the old MPU ACKed but ignored writes; module died. |
| 11-30 | MQTT: public broker test.mosquitto.org:1883, no credentials, constants in `config.py`; `mqtt_config.json` removed | RQD2: follow the `door-to-door-tracker` setup. Topics kept as spec (`ME193/q/RQD2/...`), no random suffix. |
| 11-30 | Validator: repair cosmetic problems, reject motion/topic problems (details section 5) | The model often adds harmless extra args and emoji; rejecting those would fail most plans. Motion args and topics stay strict. |
| 11-30 | `send` may not target our own `cmd`/`status` topics, nor wildcards | Otherwise the robot could command itself in a loop. |
| 11-30 | Compact memory (previous request + validated actions in the user message), brick memory off | ~90 prompt tokens instead of 140–260 → ~5–15 s faster; also less copying of old answers. Measured in Session 2. |
| 11-30 | Added `ME193/q/RQD2/mock` topic (mock mode only) | Lets battery/upright be changed live to test the safety paths without hardware. |
| 11-30 | Prompt: ≤4 actions, defaults, mood guide, `send` only when asked; max_tokens 160 | Shorter plans = faster; fewer unwanted `send`s; caps the stall after a stop (section 11). |
| 12-03 | Calibration: offset 0 for all joints, default limits hips ±45 / knees ±60 (joint deg), measure only direction (`calibrate.py quick`) | RQD2: horns already ≈90°, a few degrees don't matter for a creep gait. Fix single joints later if the stance looks crooked. Convention: `servo = 90 + offset + direction*joint`, + = toward the front. |
| 12-03 | Knee joint 0 = straight leg (lower leg in line with upper), not 90° bend | That is how the horns ended up at servo 90 (RQD2). Standing needs only a small bend. |
| 12-03 | MPU-6050 parked (`USE_MPU 0` in sketch) | Browns out/resets on wake (section 8); RQD2 suspects the PCA side. Revisit later; fall detection waits. |
| 11-30 | LLM call via `chat_stream` so `stop` can call `stop_stream()` | `chat()` can't be cancelled. |

---

## 11. Known issues / unverified items

**Resolved in Session 1:** Bridge API, `llm` brick model id / memory / temperature / thinking, how Python packages work (paho-mqtt is preinstalled; the app creates a venv in `.cache/.venv` on start, and `python/requirements.txt` works — verified Session 2 with paho-mqtt), system-prompt caching (yes, the static prefix is cached).

**Board / tooling gotchas:**
- `arduino-app-cli app start` (CLI 0.13.0) does **not** stop the running app; it errors. Run `app stop <path>` first.
- The CLI cannot download LLM models. Install them with App Lab (AI model tab) or the local daemon: `curl -X PUT http://127.0.0.1:8800/v1/models/llamacpp:Qwen3.5-0.8B-Q4_0`. Already done on this board (484 MB in `/var/lib/arduino-app-cli/models/llamacpp`).
- `arduino-app-cli app new -b ...` did not write the brick into app.yaml; edit app.yaml by hand.
- `app start` takes ~2.5 min (sketch build/flash + containers). Compile the sketch alone with `arduino-cli` (see README) for faster iteration.

**Session 2 findings:**
- **Stop during prefill stalls the next command.** If `stop` arrives before the LLM has produced its first token (prefill, or the ~90 s first-call model load), the brick's `chat_stream` doesn't return until llama.cpp has generated all `max_tokens` (measured 54 s with 256). The robot halts instantly (safety OK); only the next command is delayed. Capped by `max_tokens=160` (~35 s). llama.cpp itself aborts as soon as the client closes the socket (tested), so the real fix would be calling `http://<llamacpp host>/v1/chat/completions` directly with our own streaming HTTP request and closing it on stop (~30 lines, bypasses the brick's API; only do it if this bothers RQD2 in practice).
- Status shows `thinking` until that stalled call returns, even after `stop`.
- **Repetition loop:** in the final live test "Show me you're tired" produced `wiggle` ×13+ until the 160-token cap; the truncated JSON was rejected ("please rephrase", no motion). "tired" is the weakest demo command. Ideas: add a "tired" style example to the system prompt (free, it's cached), or salvage the complete actions from truncated output (then MAX_ACTIONS=8 caps it).
- The model still sometimes adds an unrequested `send` (copies the "Ready!" example) even with the "send only when asked" rule.
- Model mistakes still seen: emoji in `show_text` (dropped by validator), `bow`/`sit` with `times` (dropped), `wait` with `times` (aliased), plans a walk when battery is low (validator rejects), conditional "only walk if battery is fine" with good battery often doesn't walk, "tired" → wiggle/bow, sometimes copies an example reply ("Backing away and hiding!").
- Further latency ideas (not done): a shorter output format (e.g. `walk forward 3; sit`) would roughly halve generation time but changes the spec format; fewer actions; `n_predict`-style early stop after the JSON closes.
- `arduino-app-cli app start` takes ~1.5 min (Session 2) + ~90 s model load on the first command; send test messages only ~30 s after start, or the app isn't subscribed yet.
- Host python has no paho: run `tests/mq.py` / `tests/test_brain.py` inside `ghcr.io/arduino/app-bricks/python-apps-base:0.12.0` (commands in README).

**LLM behaviour seen in the Session 1 smoke test (temp 0.2, brick memory 4) — mostly fixed in Session 2:**
- "walk forward 3 steps then sit" → correct, but added `"times": 1` to `sit`. A strict validator would reject this.
- "do that again but backwards" → `walk backward **2**` (should be 3). It copied the few-shot example instead of using memory.
- "You did great, celebrate!" → good choice (wiggle, wave, bow), but `show_text` was emoji "🎉🎉🎉" (LED matrix can't show it) and `bow` got `"times": 2`.
- Replies are long, and generation is the slow part (~4.7 tok/s).

**Benchmark method:** while the app runs, POST to `http://127.0.0.1:9999/v1/chat/completions` with the system + user messages; the JSON response has `timings` (`prompt_n`, `cache_n`, `prompt_per_second`, `predicted_per_second`).

**LLM: drops parts of multi-part requests (seen 12-03).** "dance then go for a short walk" → wiggle ×3, bow ×3, show_text "DANCE!", send — no walk, yet the reply said "Dancing and walking!". Also adds unasked actions sometimes ("wave hello and show HI" once got an extra wiggle ×2; "do a stretch" became stand/bow/wiggle). Cause: 0.8B model; the two dance examples in the prompt contain no walk, and it latches onto the first idea.

**LLM improvement suggestions — DO NOT implement until RQD2 explicitly asks to improve the model (rule 9).** RQD2 decided 12-03 to keep the model as is. If he asks, these two are the recommended first steps (together; option 2 is the reliable one):
1. **Prompt (`python/prompts.py`, ~15 min, no latency cost — the static prompt prefix is cached by llama.cpp):** add a rule "Do EVERY part of the request, in order; never claim an action you did not plan", and a multi-part example, e.g. "dance then walk" → `wiggle`, `bow`, `walk forward 2`. Reduces the misses, won't remove them.
2. **Completeness check (`python/brain.py` / `skills.py`, ~30 min):** after validation, compare skill words in the request (walk, turn, sit, stand, lie/lie down, bow, stretch, wave, wiggle, show/display/screen → show_text, send) with the planned skills. If one is missing, ask the LLM once more with a note ("You forgot: walk. Include every requested action."), validate again; if still missing, run what was planned and say what was left out. Costs ~20 s only when a retry happens. Same idea as the existing validator: deterministic code catches what the model gets wrong. Add tests in `tests/test_brain.py` with the fake LLM.
Not recommended for now (discussed 12-03): fine-tuning (LoRA off-board → GGUF; contradicts decision 11-27, days of work, and loading a custom GGUF into App Lab is unverified — `arduino-app-cli model` only has list/delete); switching to the installed Gemma 3 1B (could be compared with `tests/bench.py`, likely slower).

**Still unverified:**
- **MPU-6050:** dead; new module pending (section 8). Until then no fall detection.
- **Servo jitter (Session 3a, new PCA board) — resolved 12-03 ("Jitter gone", RQD2):** servos buzz/twitch in place while holding, no load, leg clear of the frame. OE grounded, cap fitted, pack 4.98 V, grounds joined, PCA registers verified steady (pulse value constant, prescale 121). Suspects: MG90S deadband hunting, or 3.3 V PWM signal + ground noise (PCA VCC is 3.3 V). Untested: spare servo on same channel, old PCA board, whether it existed on 12-02.
- PCA9685 raw driver: detected and initialised on the real chip (12-02). Servo motion confirmed after tying OE to GND. [VERIFY] MPU-6050 driver (not wired yet).
- I2C wiring: loose jumpers made the PCA9685 ack intermittently, then not at all (0/200 probes); reseating fixed it (150/150). If `hw_status` says MISSING but the scan lists 0x40, suspect wiring first. `i2cProbe` now writes one byte (register pointer) instead of a zero-length write; `pcaReady()` retries the init when a function needs the chip.
- MPU-6050 read uses `endTransmission(false)`, but the Zephyr `Wire` ignores the stop flag (always sends STOP). Fine for the MPU-6050 in practice, just don't rely on repeated start.
- [VERIFY] MG90S pulse range per servo.
- Battery divider / A0: dropped (no battery monitoring, RQD2 12-03).
- FR knee offset −12 (> half a tooth): horn probably one tooth off. Works; refit (`mount_servos.py 3`, then `calibrate.py offset 3`) only if that knee runs out of range.
- Robot weight target: ≤ ~450–500 g total (MG90S torque limit). Battery + power bank are the heaviest items.
- MPU-6050 yaw drifts; turns are approximate. Don't promise exact headings.
- LLM latency 11–30 s per command: the robot will feel slow. `stop` never waits on the LLM (verified Session 2).

---

## 12. Session log

| Session | Date | Summary |
|---|---|---|
| 0 | 11-27 | Planning in Claude chat. Hardware, architecture, MQTT/skills/LLM spec, safety rules defined. No code. |
| 1 | 11-30 | Created `quadbot` App Lab app + README. Installed Qwen model. LLM test PASS (valid JSON 3/3; 9–12 s single, 22–29 s with memory). Bridge test PASS (14 ms). MQTT not run (no broker). Hardware not run (nothing wired); raw PCA9685/MPU drivers written and compiled. State moved from system prompt to user message. |
| 2b | 12-02 | PCA9685 + 8 servos wired (no MPU). Fixed flaky I2C (loose wires; sketch now probes with a 1-byte write and retries PCA init). Added `servo_busy`/`servo_off`/`servos_all_off` + `tools/mount_servos.py` (per-servo sweep, hold 90, Enter → limp → next). Servos did not move until **OE was tied to GND** (board has no OE pull-down); then they worked. Diagnostics added: `pca_dump`, `pca_full_on`, `servo_hold`, `tools/find_channels.py` (sweep 0-15), `tools/pin_test.py` (multimeter). |
| 3a | 12-03 | MPU wired + legs on. PCA9685 replaced (new board at 0x57, sketch updated, works). MPU-6050 identifies but browns out/resets on wake, writes NACK → hardware issue, not fixed. Added MPU reset/retry/readback, `i2c_read`/`i2c_write`, I2C 100 kHz, `tools/calibrate.py` (not yet run). config.py left at MOCK_MCU=False + smoke test on. |
| 2 | 11-30 | MQTT moved to test.mosquitto.org (door-to-door-tracker setup), echo PASS. Built mock-mode pipeline: `brain.py` (queue, stop/status/mock fast paths, executor with per-action safety re-check), `skills.py` (parser + repair/reject validator), `mcu.py` (MockMCU + BridgeMCU contract). Prompt v5 + compact memory: 11–30 s per command (was 22–35). Tests 26/26 + 11/11; real-MQTT tests of stop/queue/status/safety PASS. Found: stop during prefill stalls next command (capped via max_tokens 160). |
| 3b | 12-03 | Reran direction calibration (all 8): same result as 3a, CAL[] confirmed. v2 poses all worked (RQD2). Tuned: sit rear knee 60→70 (rear knee max limit 60→75), lie_down own pose with hips ±40 (was P_CROUCH ±30); originals in sketch comments. Round 2 (RQD2: ~1/2 in clearance left): sit rear hips -30→-35; lie_down = {50,-65,-50,65} with rear-left hip trimmed +5 (-45, `LIE_RL_HIP_TRIM`; it floated ~1 mm). Limits widened only as needed: front hip max 50, rear hip min -50, front knee min -65, rear knee max 75. Old values in sketch comments. Flashed, round 2 not yet tried on the robot. |
| 3c | 12-03 | IMU re-attached: reads OK, writes ignored on the header bus and on 3.3/5 V; moved to A4/A5 (`Wire2`), then module died -> replacement pending, sketch ready. Task 6: run_skill/halt/get_state + heartbeat + BridgeMCU polling; battery monitoring dropped. Live MQTT pipeline on the real robot works for stand/sit/lie_down/bow/stretch. |
| 4a | 12-03 | Leg lengths 42/40 mm. gait.h (IK, creep walk, skid-steer turn, wave, wiggle) + matrix_text.h (3x5 font scroller). motion_check found knees at ~340 deg/s with the first gait values; retuned (3.0 s, lift 6, height 76, gap 0.15) -> all motions OK. LED text verified. Motions not yet run on the robot. |
| 4b | 12-03 | Robot test: stand/wiggle/walk OK (walk slips: feet redesign), wave too low, turn fell (front heavy). Wave now from sit, hip 50. Added bias / turn_stride / turn_sway; period 3.6, gap 0.3. All motion_check OK; not yet re-tested on the robot. |
| 4c | 12-03 | Test 2: wave fell onto FR -> v3 wave slides all feet forward under the body (`wave_lean` 18) + rear crouch; turn rocked -> turn_sway 7, bias 6. Test 3: both work. FL horns refitted (mount_servos 0 1), `calibrate.py offset` for all 8: offsets **+8, 0, -3, -12, +7, +3, -9, +7** (ch 0-7) now in CAL (limits kept; FR knee -12 > half a tooth -> horn probably 1 tooth off, refit later if that knee runs short). Wave: FL knee straightened 5 deg (`wave_fl_knee`) - FL foot was lifting. All motion_check OK; offsets + FL trim not yet seen on the robot. Poses were tuned with offsets 0 - re-check them. |
| 4d | 12-03 | Robot test with the new offsets (RQD2): all poses and wave work, all 4 feet touch the ground. Current GAIT_DEFAULT values (incl. wave_lean 18, wave_fl_knee 5) are the tested ones. turn/walk not re-checked after the offsets. |
| 4e | 12-03 | End-to-end over MQTT on the robot: "wave hello and show HI on your screen" (wave x2, show_text HI - seen by RQD2, send), "wiggle twice, then sit down", "stand up and turn left 2 steps" - all executed, no errors. LLM 18-24 s per command (102 s with model load). Model sometimes adds unasked actions (extra wiggle) - prompt could be tightened. |
| 4f | 12-03 | "dance then go for a short walk" → LLM dropped the walk. Discussed fixes (prompt rule + example; completeness check with one retry; fine-tuning not recommended). RQD2: keep the model as is → recorded in section 11, rule 9 added (no LLM changes unless asked). Handoff sections 8/9/11 rewritten for the next session. |
