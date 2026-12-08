# handoff.md — LLM-Controlled Quadruped on Arduino UNO Q

**Owner:** RQD2 (ME193)
**Last updated:** 2026-12-08 — Session 10 (**IK walk works on the robot without slipping, RQD2**; GAIT_DEFAULT v4 period 5.0 / lift 9 / sway 13 / bias -1 / new `roll` 2. Earlier in the session: prototype2 walk balance: bias 6 -> 0, sway 6 -> 10, turn_sway 7 -> 10, faster sway ramp-in in gait.h; flashed 12-08, MCU motion_check all OK, not yet run on the robot). Before that: 2026-12-07 — Session 9 (corrupt IMU reads found + guarded, flashed; RQD2: lower leg 53.134 mm is correct, sim's 67.8 is wrong). Before that: Session 7 (servos re-plugged to new PCA channels, map confirmed on the robot; new legs 67.2/53.134 mm → prototype2 numbers, prototype1 saved and selectable with `LEGS`). Before that, Session 6 (12-05): faces removed, 01a1c1b restored, 5 motion skills added back. Start at section 8.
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
9. **Do NOT change the LLM side** (the model, `python/prompts.py`, the validator in `python/skills.py`, LLM settings in `python/config.py`) **until RQD2 explicitly asks to improve the model.** RQD2 (12-03): "I currently like the model where it is at." (12-05: the 12-04/05 faces prompt changes broke the behaviour RQD2 liked and were reverted — see the decision log.) **Prompt examples: never remove or rewrite existing examples; adding new examples is always allowed** (RQD2, 12-05).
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
| Legs | **prototype2 (12-07): upper 67.2 mm, lower 53.134 mm** (hip→knee, knee→foot). prototype1 (12-03..12-05): 42 / 40 mm. Numbers per prototype in `sketch/legs_prototypeN.h`, picked by `#define LEGS` in `sketch.ino` |

### Wiring

- **PCA9685 OE pin must be wired to GND.** This board does not pull OE low itself: with OE floating, every output stayed off (0 V on the PWM pins, servos dead) even though I2C and registers were correct. Found Session 2b.
- AAA pack (+ through switch) → PCA9685 V+ terminal; 1000–2200 µF capacitor (≥10 V) across V+/GND.
- UNO Q 3.3 V → PCA9685 VCC and MPU-6050 VCC.
- UNO Q **header** SDA/SCL → PCA9685 and MPU-6050 (shared I²C bus, now run at 100 kHz). In the sketch this is `Wire`; the Qwiic connector would be `Wire1` (from RQD2's working silly-walk-sim app).
- All grounds joined: battery −, PCA9685 GND, UNO Q GND. Servo current never flows through the UNO Q.
- Battery voltage divider: two 10 kΩ resistors, midpoint → analog pin **A0** [VERIFY pin choice]. Reads half the pack voltage (5.6 V → 2.8 V, safe for 3.3 V ADC).

### Servo channel map (PCA9685)

**Re-plugged 12-07 (RQD2).** The joint index (0–7) is what `CAL[]`, poses, `gait.h`, `set_joint` and the tools' arguments use; it no longer equals the PCA channel. The map is `JOINT_CH[]` in `sketch/sketch.ino` and `CHANNEL` in `tools/mount_servos.py` / `tools/calibrate.py`. Keep all three in sync.

| Joint | Joint name | PCA channel |
|---|---|---|
| 0 | Front-left hip | 14 |
| 1 | Front-left knee | 15 |
| 2 | Front-right hip | 0 |
| 3 | Front-right knee | 1 |
| 4 | Rear-left hip | 12 |
| 5 | Rear-left knee | 13 |
| 6 | Rear-right hip | 2 |
| 7 | Rear-right knee | 3 |

(Before 12-07: joint j on channel j.) Raw-channel diagnostics (`servo_test`, `servo_hold`, `servo_off`, `pca_full_on`, `find_channels.py`, `pin_test.py`, `SERVO_TEST_CHANNEL`) take the **PCA channel**.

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

`MOCK_MCU=True` (default now, `python/config.py`) uses `mcu.MockMCU`: logs each skill, sleeps a plausible time, tracks posture; battery/upright can be changed live over MQTT (`ME193/q/ryan/mock`: `battery=4.2`, `upright=no`, `reset`). `MOCK_MCU=False` uses `mcu.BridgeMCU`, which defines the **Bridge contract the sketch must implement in Session 3/4**:
- `run_skill(String json) -> String` `"ok"` | `"stopped"` | `"error: ..."` — blocks until the skill ends or is halted; json is the validated action dict, e.g. `{"skill":"walk","direction":"forward","steps":3}`.
- `halt() -> String` — stop motion now, sit. Called from the MQTT thread while `run_skill` may be running, so on the sketch it must NOT wait behind `run_skill` (plain `provide` setting a flag, or `run_skill` returning immediately and the skill running from `loop()` — decide in Session 3).
- `get_state() -> String` — JSON `{"posture","battery_v","pitch","roll","upright"}`.
`wait` and `send` never reach the MCU (handled in Python).

### Python modules (Session 2)
`main.py` (build LLM + MCU, start Brain) · `brain.py` (MQTT thread: stop/status/mock fast paths; worker thread: queue → LLM → validate → execute) · `skills.py` (skill table, parser, validator) · `mcu.py` · `prompts.py` · `config.py` · `smoke_tests.py` (hardware test only). Tests in `tests/` (see README).

---

## 4. MQTT spec

**Broker:** `test.mosquitto.org:1883`, no login, no TLS — same setup as RQD2's `door-to-door-tracker` app (decision 11-30). Constants `BROKER`/`PORT` in `python/config.py`. Verified Session 2 (round trip ~0.4 s). Public broker: anyone who knows the topics can command the robot; accepted, `stop` and MCU limits still apply.

**12-08: topics switched from `ME193/q/RQD2/...` to `ME193/q/ryan/...` (RQD2's request; `python/config.py`).**

| Topic | Direction | Purpose |
|---|---|---|
| `ME193/q/ryan/cmd` | RQD2 → robot | Natural-language requests, run through the LLM |
| `ME193/q/ryan/status` | RQD2 → robot | Any message → instant status reply, no LLM |
| `ME193/q/ryan` | Robot → RQD2 | Replies, status, event reports, `send` skill messages |
| `ME193/q/ryan/mock` | RQD2 → robot | **Mock mode only**: `battery=4.2`, `upright=no`, `reset` (added Session 2 for testing) |

**Fast paths (bypass LLM):**
- `cmd` payload exactly `stop` (case-insensitive) → clear queue, halt, sit. Reply "Stopped."
- anything on `/status` → publish status JSON immediately.

**Status JSON (published to `ME193/q/ryan`):**
```json
{"state": "executing", "current": "walk forward (step 2 of 3)", "queue": 1, "posture": "standing", "battery_v": 5.1, "upright": true, "last_cmd": "walk forward 3 steps then sit"}
```
`state` ∈ `idle`, `thinking`, `executing`, `fallen`, `low_battery`.

Commands arriving while busy are queued (max 3; extras get "I'm busy, try again soon"). A queued command gets an immediate `Queued (N waiting): <text>` reply. The robot state for the LLM and the safety checks is read when the command *runs*, not when it was queued.

Python package: `paho-mqtt 2.1.0` is in the App Lab base image and also listed in `python/requirements.txt` (like door-to-door-tracker; installs in <1 s). Client: `mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)` (random client id — a fixed id could clash on a public broker), `connect_async` + `loop_start()` so it retries if the network is down.

---

## 5. Skills spec (17 skills)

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
| `pushup` | `times` (1–3) | 12-05: front feet 76 → 70 mm, rear → 79 mm (nose down), hold 0.3 s, up; 1.7 s each |
| `bounce` | `times` (1–3) | 12-05: whole body dips 76 → 70 mm and back; 0.6 s each |
| `nod` | `times` (1–3) | 12-05: "yes" — front ±4 mm / rear ∓2 mm pitch, smooth envelope; 1.0 s each |
| `kick` | `times` (1–3) | 12-05: feet slide back 12 mm (body forward over FL/FR/RL), RR tucks, kicks backward (hip −45, knee 15), tucks; ~1 s per kick, 5.6 s for 3 |
| `shake_paw` | — | 12-05: wave's lean-back base, FR held out forward (hip 50, knee −5), hip shakes 50 ↔ 38 ×3; 5.1 s |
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

The exact text is in `python/prompts.py` (`SYSTEM_PROMPT`). Changes from Session 0: state moved to the user message (decision 11-30); Session 2 added a mood guide, rules (only listed args, no emoji, ≤4 actions, default steps 2/times 1, reply ≤15 words, decide from CURRENT state, "if" conditions, `send` only when asked, "again" = previous actions with same numbers), a "scared" example, and removed the "do that again but backwards" example (the model copied its step count). 12-05 (RQD2 asked for the motion skills): two skill-list lines added, `pushup | bounce | nod | kick: times (1-3)` and `shake_paw`, then (RQD2's OK) examples `kick the ball` → `kick 1` and `give me a high five, then do 2 push-ups` → shake_paw, pushup 2 (both from the backup), and two **"attitude" examples** (RQD2 likes the robot sometimes adding its own actions — "technically follows what I asked, while still disagreeing"): `come over here` → walk forward 2 + bow ("Added a bow, I have style.") and `stop showing off and just sit` → wiggle 1 + sit ("Fine, sitting... after one last wiggle."). No new rules, mood-guide words or aliases. Then `take 3 steps forward` → walk forward 3 (plain, balances the walk+bow example) and `wave goodbye` → wave 1 + show_text BYE (pulls "wave" back from shake_paw). All 01a1c1b examples kept (11 examples now). The user message sent to the LLM is:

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

Event flow: MCU detects fall (|roll| or |pitch| > 45° for > 0.3 s) or low battery (< 4.4 V under no load) → MCU reflex makes robot safe immediately (no LLM) → Python is notified → calls LLM with event prompt → validates (only the 5 allowed skills) → executes → publishes reply to `ME193/q/ryan`. Max ONE LLM recovery attempt per event.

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

## 8. Current status (Session 7, 12-07)

**12-08 (Session 11): servos thrashed ('spinning out of control') during a stand in pose_test; RQD2 cut the battery. ROOT CAUSE = SOFTWARE, not wiring.** Arduino_RouterBridge 0.4.4 bug: its background thread (`update()` -> `get_rpc(req)` with no tag) also takes `provide_safe` requests, so every Bridge handler ran IN PARALLEL with `loop()`. Both use `Wire` (not thread-safe) and the joint/skill state -> interleaved I2C transfers: corrupted PCA writes (thrashing servos) and the 12-07 all-0xFF IMU reads. Proof (IMU unplugged, battery off): MCU-only `bus_test` 0 errors in 3000 reads + 3000 write/verify at 50/100/400 kHz; Bridge `i2c_read` ~25% wrong while loop() used the bus, 0% when loop() was idle. **Fix (flashed 12-08):** `sketch/loop_lock.h`: `loop()` holds `loopLock` for each pass, every handler is registered as `Locked<fn>::call` and takes it too. After flashing: 900/900 Bridge reads OK, bus_test 500/500, guard_fixes 0, motion_check walk OK, 6.5 ms per Bridge call. Also kept: `pcaSet()` (write + read-back, 3 tries), `pcaGuardUpdate()` (re-checks PCA regs vs shadow every 5 ms), hw_status counters, diagnostics `bus_test(n, khz)` (uses PCA ch 8, no servo), `pca_guard(0/1)`, `imu_use(0/1)`. Wiring was replaced by RQD2 during debugging (not the cause). Old sketch: `~/ArduinoApps-backups/quadbot-sketch-2026-12-08-before-pca-verify.ino`. Verified 12-08 after the fix: robot works again over MQTT (RQD2; its 'weird positions' after the fix were a flat servo battery). IMU re-plugged (wiring fixed by RQD2): WHO_AM_I 300/300, `rl_imu` 0/100 rejected (was ~11% on 12-07 = same race), get_state pitch -2.2 / roll -1.5, PCA still 300/300 with 0 retries / guard fixes.

**12-08 (Session 10, last): v4 flashed + MQTT topics now `ME193/q/ryan/...`** (cmd, status, mock; replies on `ME193/q/ryan`; `TOPIC_*` in `python/config.py`, `tests/mq.py`, README). After the restart: gait_get = v4 defaults, motion_check all 11 OK (same peaks), MQTT status over `ME193/q/ryan/status` answered on `ME193/q/ryan`. **Not changed (LLM side, rule 9):** `python/prompts.py` still says "owned by RQD2" and its greet-the-class example sends "Ready!" to `ME193/q/RQD2`, so the model may still `send` there (allowed by the validator); `tests/bench.py`'s demo command also names `ME193/q/RQD2`. Change only if RQD2 asks (adding an example is OK, rewriting one is not).

**12-08 (Session 10, end): the prototype2 IK walk works on the robot, no slipping (RQD2).** Tuned live, then saved as `GAIT_DEFAULT` v4 in `legs_prototype2.h`: period 5.0, stride 24, lift 9, height 116, sway 13, gap 0.30, bias -1, turnStride 16, turnSway 10, roll 2. New gait parameter `roll` (legs.h; walk/turn only): right feet 2 mm higher so the body leans right; the robot stands ~1.2 deg left side down (imu_watch) and slipped whenever a left leg was up. Walk is slower: 5.0 s per step (4.8 mm/s). Sway 13 is RQD2's choice (smaller sway = less margin: 12 -> 4.0 mm, 11 -> 3.4 mm). MCU motion_check with these values: all 11 OK (walk 172, backward 166, turn 130/133, wave/kick 157 deg/s). turn not re-tested on the robot with v4.

**12-08 (Session 10, first step): IK walk balance for prototype2 (RQD2: rear legs drag, not enough weight moves forward before a rear leg lifts).** Cause: `bias` +6 (prototype1 front-heavy fix, 12-03) was copied into prototype2 and cancelled the forward sway before each rear step; also the sway ramped in over half a cycle, so the FIRST rear step (RL) had almost no sway. Changes: `GAIT_DEFAULT` in `legs_prototype2.h` bias 6 -> 0, sway 6 -> 10, turnSway 7 -> 10 (old values in a comment); `walkJoints()` in `gait.h` sway has its own envelope `aSway` that ramps in during the first all-feet-down window (gap x period / 4 = 0.32 s), ramp-down unchanged (shared with prototype1: its walk/turn change the same way). `tools/pose_test.py` help lists `g bias` / `g turn_sway`. Support-triangle margin (Python port, COM at the hip midpoint, hips +-88.25 / +-58.3 mm, foot counted as lifted above 0.5 mm) first / steady rear / steady front / last front step: walk forward -3.1 / 0.6 / 7.5 / 3.3 -> **5.6 / 6.3 / 6.4 / 0.6** mm; turn -3.1 / -0.8 / 5.6 / 3.3 -> **4.8 / 4.0 / 4.0 / 0.5** (turn right 5.6 first); walk backward 3.8 / 2.1 / 2.1 / 0.6. Each 1 mm the real COM sits ahead of the hip midpoint adds ~0.55 mm to the rear-step margins and takes it from the front ones. Python port of motion_check, prototype2: all 11 OK, start/end exactly at home, peaks walk 139 / backward 133 / turn 124 / wave 157 / kick 157 deg/s. bias also moves every motion's home (feet now right under the hips): kick's balance margin 3.3 -> 6.6 mm (its 12 mm shift now starts from 0), wave/shake_paw lifted pose unchanged (absolute waveLean). Compiles with LEGS 2 and LEGS 1; prototype1 peaks unchanged by the ramp (walk 165, turn 143). Tests pass. **Flashed 12-08 (app restart, RQD2's OK):** gait_get shows the new defaults, hw_status PCA9685 ok / MPU6050 ok, MCU `motion_check` OK for all 11, same peaks as the Python port (walk 139 / backward 133 / turn 124 / wave 157 / wiggle 77 / shake_paw 80 / pushup 60 / bounce 113 / nod 86 / kick 157 deg/s). **Not yet run on the robot.**

**12-07 (Session 9, latest): RL walk didn't work on the robot (RQD2) -> `#define WALK_RL 0`: `walk forward` is the IK creep gait again.** RL code/weights kept (switch back with `WALK_RL 1`; retrain with L_LOWER 53.134 first). App restarted (RQD2's request) -> flashed this + the reverted P_SIT + the IMU guard: hw_status PCA9685/MPU6050 ok, rl_selftest says WALK_RL 0, `check walk forward 2` OK (peak 151 deg/s), MQTT connected. Details of how the RL walk failed: not given.

**12-07 (Session 9, later): P_SIT reverted to the original {5,-10,-31,71}** at RQD2's request (hand-tuned {-20,-10,-25,71} kept as a comment in legs_prototype2.h; tools/poses.json unchanged). Flashed 12-07 (later restart). Seen over MQTT before that (old firmware + hand-tuned sit): falls during 'can you stand up' (wiggle/bow/shake_paw plan), 'sit' + wiggle, and 'wave hi' (wave does not use P_SIT). LLM plans ignore requests (e.g. stand up -> bow/wiggle/turn): RQD2 12-07: don't touch the LLM.

**12-07 (Session 9, latest): corrupt IMU reads.** Read-only checks on the board (nothing moved, servos left as they were): `rl_selftest` still OK (err 1e-6, 1.5 ms/step), `check walk forward 3` OK, `hw_status` PCA9685 ok / MPU6050 ok. But **6 of 150 `rl_imu` reads were all 0xFF bytes** (grav -0.577 x3, gyro 0; byte count right, so `mpuReadSim` accepted them; old guard `n < 1` raw LSB). At 50 Hz that is ~2 bad samples/s fed to the policy as a ~55 deg tilt (and into the auto-level average). **Fix in sketch.ino:** `accelPlausible()` (|accel| > 0.25 g = 4096 LSB) in `mpuReadSim` and `mpuPitchRoll`; a rejected read = a failed read (RL walk reuses the last sample, 10 in a row -> halt + sit). **Flashed 12-07 (app restart, RQD2's OK):** rl_selftest OK, motion_check OK, falls 0; bad reads are now rejected (`rl_imu` says `imu unavailable`), 17/150 in that sample (~11%, 4% before: the rate varies). Root cause is probably the shared header I2C bus (PCA9685 + MPU, wiring) - not investigated. get_state at the time: lying, falls 3.

**12-07 (Session 8): `walk forward` now runs RQD2's RL policy (`WALK_RL 1` in sketch.ino; `0` = the IK walk, untouched).** Files: `policy/` (RQD2's walk_task.py, load_robot.py, robot.xml, scene.xml, model_999.pt - treat as read-only), `sketch/rl_walk.h` (reference gait + MLP), `sketch/policy_weights.h` (generated), `tools/rl_reference.py` (Python twin), `tools/export_policy.py`. Spec, all from walk_task.py / the checkpoint / mjlab 1.6.1 + rsl_rl 6.1.0 source:
- Residual policy: joint_deg = reference gait(t) + SIGN[j]*deg(0.15*action). Reference = walk_task.firmware_gait (period 2.7, stride 39.5, lift 9.9, height 125.2, sway 9.9, gap 0.30, bias 9.9; IK with **sim legs 67.2 / 67.8 mm**; clamp to walk_task's old CAL). Starts from its t=0 pose {26.1, -43.0, 26.1, -43.0, -17.1, 43.0, -17.1, 43.0} (not P_STAND), ramps in over half a cycle, no ramp-out (ends mid-gait, then the usual synchronized stand). steps = 2.7 s cycles.
- Obs (20): gyro rad/s, gravity direction, last action, sin/cos clock (2.7 s), swing schedule (FL FR RL RR). Sim trunk frame x = left, y = back, z = up -> sim = (chip Y, -chip X, chip Z) after the face-down flip. Gyro +-250 deg/s set in mpuBegin. Normalizer (x-mean)/(std+0.01); MLP 20-128-128-8 ELU; deterministic = mean.
- Action order = robot.xml joint order (RR hip, RR knee, FR hip, FR knee, RL hip, RL knee, FL hip, FL knee), from mjlab's find_joints_by_actuator_names (natural order). [VERIFY] if training used another mjlab version.
- RQD2's choices: speed cap 250 deg/s during the RL walk only (SLEW_MAX 180 elsewhere); auto-level: 0.5 s still at the start pose, gyro bias + tilt subtracted for that walk.
- Verified on the board (12-07, flashed): rl_selftest C vs Python policy err 1e-6, gait err 0, 1.4 ms/step; motion_check walk forward 3 (reference only) inside CAL, peak 220 deg/s; IMU gyro bias ~0.07 rad/s on one axis at rest. **Not yet run on the robot.**

**12-07 (Session 8): new sit / lie_down, hand-tuned by RQD2.** New tool `tools/pose_tune.py` (README "Tune sit / lie_down poses"): like `calibrate.py offset`, `+ - ++ -- =N ok` per pose value (front hip, front knee, rear hip, rear knee; left/right together), reads CAL + poses from the sketch, CAL min/max NOT applied while tuning (only servo 0-180), saves `tools/poses.json`. Results in `legs_prototype2.h`: `P_SIT {-20,-10,-25,71}` (was {5,-10,-31,71}), `P_LIE` tuned too ({43,75,23,70} -> 65 -> {38,70,18,60}) but the robot could not get up from it, even rear-first via sit -> **reverted to the original {43,-70,-43,70}** (RQD2; tries kept as a comment). CAL front knee max 60 -> 75 (joints 1, 3) for that lie_down; **kept at 75 after the revert** (RQD2; nothing needs it now; FR knee servo can reach 3 deg). Compiles; flash status in the session log. Get-up code (lie -> sit -> stand, then rear-first) was tried for the tuned lie_down and **removed** with the revert: from lying, skills/motions move straight to their pose again, as before 12-07. Also 12-07: rear-right knee was in the wrong position -> robot tipped back-right during "say hi"; RQD2 fixed it mechanically (sketch CAL unchanged).

**12-07 (latest): fall reflex.** IMU signs confirmed by RQD2 (nose down → pitch +, right side down → roll +). Sketch `fallUpdate()` (in `loop()`, 50 Hz): |pitch| or |roll| > 45° for > 0.3 s while servos are on → `haltThen("fall reflex", "lie_down")` (stop skill/motion/text, freeze, lie_down; a limp robot stays limp). Once per fall, re-armed after 1 s upright. Accelerometer-only tilt (no gyro filter; enough for 45°/0.3 s). Heartbeat no longer cancels a running `lie_down`. Python learns of it: `skill_state` → `idle posture=lying fell` until the next `run_skill`; `BridgeMCU.run_skill` then raises → plan stops, MQTT "Error: I fell over, so I stopped and lay down"; `get_state` has `falls` (count) and upright=false while tilted (status `fallen`, walk/turn refused). Not done: the LLM event prompt (Session 5 item). Tests: test_bridge_mcu 15 PASS (new fall test), test_skills 0 fail, test_brain 0 fail. **Flashed 12-07; verified on the robot (RQD2): tilted in the air → it lay down.** Not yet tried: push-over on the floor mid-motion, fall mid-plan over MQTT.

**12-07: prototype2 v2 + new MPU-6050.** Robot test of v1 (RQD2): stand + sit hold; walk / wiggle / shake_paw / wave fall — the **rear-left servo sags** and the robot falls to the left. Cause: knee torque (load × sideways knee–foot distance). At the v1 walking height 110 mm the rear knees had 26.6 mm (prototype1: 18.0; stand at 116: 18.2, holds). **v2 in `legs_prototype2.h`:** walk/turn height 116 (= stand), lift 7, period 4.2 s; wave/shake_paw base 117/110 (rear 30 mm, prototype1 wave 32); wiggle roll 3; pushup 107/118; bounce 108; nod 3/1.5; gait_set height 106–116. Python-port check: all motions OK, peak 157 deg/s. Compiles. **Flashed 12-07; MCU motion_check OK for all 11 (walk peak 151, wave/kick 157).** Not yet run on the robot.
- **New MPU-6050 on the header SDA/SCL** (shared with the PCA9685, RQD2 12-07). `IMU_BUS` → `Wire` in `sketch.ino` (was `Wire2` = A4/A5). Before the change nothing answered on A4/A5 (0x68) or 0x69. Flashed: `MPU6050 ok`, robot still: pitch −2.1, **roll 178.6 → chip mounted face down** → `get_state` said upright=false, which makes the Python validator refuse walk/turn over MQTT. Fix `IMU_UPSIDE_DOWN 1` flips Y/Z (180° about X); **flashed 12-07: roll ≈ 0, upright=true.** `tools/imu_watch.py` prints pitch/roll live. [VERIFY] signs: roll ≈ 0, nose down → pitch +, roll right → roll + (if pitch is wrong, the chip was turned about Y: flip X/Z instead). Fall reflex still not written.

**12-07 (later): new legs → prototype2.** RQD2 changed the linkages to **67.2 mm (hip→knee) / 53.134 mm (knee→foot)**; the robot fell when walking. Cause: every motion starts at the walking "home" height 76 mm, which with the new links needs ~103° of knee bend, far past the −65/+75 knee limits → all knees clamped, feet not where the gait math put them (all motions failed the limit check with the old numbers).
- **Saved as prototype1** (RQD2's choice: selectable file + switch): everything leg-dependent moved out of `sketch.ino`/`gait.h` into `sketch/legs_prototype1.h` (L_UPPER/L_LOWER, CAL[], P_* poses, GAIT_DEFAULT + history, motion constants, gait_set height range). `sketch/legs.h` = shared types (Pose, JointCal, GaitParams, N_JOINTS) + picks the file from `#define LEGS` (line 48 of `sketch.ino`). `gait.h` = math only. **LEGS 1 builds a .bin/.hex byte-identical to the pre-split firmware** (verified).
- **prototype2** (`sketch/legs_prototype2.h`, `LEGS 2`, the current setting): heights ×1.467 (new reach 120.3 / old 82: home 110 mm, lift 9, wave 105/94, pushup 101/115, bounce 101), fore/aft mm unchanged (body is the same: stride 24, sway 6, bias 6, turn 16/7, wave lean 18, kick shift 12, wiggle/nod amplitudes), timings unchanged; poses = prototype1 foot positions with heights ×1.467 through the new IK (stand {14,−30,−14,30} = 116 mm; feet within ~2 mm under the hips). CAL offsets/directions unchanged (RQD2: same horns); knee limits widened (RQD2: "widen as needed, I'll watch"): front knee min −65 → −75, rear knee max 75 → 80 (servo 173°). Usable `g height` range only 104–112 mm.
- Checked with a Python port of the gait math (scratch file, not kept in the app; it reproduces the MCU motion_check for prototype1 — on the robot use `check <motion>` in pose_test.py): all 11 motion checks OK for prototype2 (inside CAL, peak 157 deg/s, start/end at home). Compiles with LEGS 1 and 2. **Flashed 12-07 (LEGS 2, app restarted):** `gait_get` shows the prototype2 defaults, PCA9685 ok, **MCU `motion_check` OK for all 11** (walk/turn ×3 both ways, wave 3, shake_paw, wiggle 3, pushup 3, bounce 3, nod 3, kick 3; peak 157 deg/s), same numbers as the Python port. **Not yet run on the robot.**
- Risk: longer legs ≈ double the knee torque (knee ~30 mm off the foot line at home vs ~15 mm before); MG90S may sag/stall. Higher hips also make the robot tip more easily.


**12-07: servo channels changed (RQD2 re-plugged the servos).** New map in section 2 (FL 14/15, FR 0/1, RL 12/13, RR 2/3, hip/knee). Sketch: `JOINT_CH[]` (joint → channel) used in `writeJoint` and `releaseAllJoints`; `jointForChannel()` so the raw-channel diagnostics release the right joint. Joint indices, `CAL[]` (offsets/directions/limits), poses and `gait.h` are unchanged, on the assumption that the same servos and horns were only moved to other PCA outputs. `tools/mount_servos.py` and `tools/calibrate.py` take joint numbers 0–7 and drive `CHANNEL[j]`; `calibration.json` is still keyed by joint and its `channel` fields now hold the new channels. Sketch compiles and was flashed (app restarted 12-07). After the restart `hw_status` showed an empty I2C bus (PCA9685 MISSING) — the re-plugging had loosened the I2C wires; RQD2 reseated them → `PCA9685 ok` at 0x57. **The new map has not been seen moving the robot yet** (section 9). Python app code is unchanged (it never used channel numbers).

### Session 6 (12-05)

**12-05: faces feature removed; app restored to GitHub commit 01a1c1b at RQD2's request (the faces prompt changes broke the LLM behaviour he liked). Old version backed up in ~/ArduinoApps-backups/quadbot-2026-12-05-faces.** (Also as `~/ArduinoApps-backups/quadbot-2026-12-05-faces.tar.gz`.) `~/ArduinoApps/quadbot` is the same App Lab app as before (same path/name, still the boot default). It holds the 01a1c1b files (no `show_face`, no `matrix_face.h`, `LLM_MAX_TOKENS` 160) **plus the 5 motion skills added back later on 12-05 at RQD2's request** (see below). `CAL[]`, `tools/calibration.json` and `GAIT_DEFAULT` are identical to the backup. RQD2 chose to bring back the 5 motion skills and the hardware notes (feet no longer slip, no longer strongly front heavy); nothing else from the backup.
- Tests (12-05): test_skills 29 PASS / 0 fail, test_bridge_mcu 13 PASS (all), test_brain 11 PASS / 0 fail.
- Live on the robot over MQTT (12-05, `MOCK_MCU=False`): "wave hello and show HI on your screen" (first command, 99.8 s incl. model load) → the model left out the `]` closing the actions list → rejected, no motion; sent again: wiggle 2, bow, show_text HI, send "Hello! Ready to go!" (31.1 s; no wave). "wiggle twice, then sit down" → wiggle 2, sit (14.3 s). "you did great, celebrate!" → wiggle 2, bow, show_text HAPPY!, send "Celebrating!" (27.2 s). No face skill anywhere, no MCU errors. show_text ran without error on the MCU; [VERIFY] RQD2 sees the text on the matrix.

**12-05 (later): 5 motion skills added back** from the backup at RQD2's request: `pushup`, `bounce`, `nod`, `kick` (times 1–3), `shake_paw` (no args). `sketch/gait.h` and `tools/pose_test.py` copied from the backup (gait.h = 01a1c1b + the new motions; wave was only moved into a shared `waveBaseJoints()`, same math); `sketch.ino` got only the motion dispatch (no face code); `mcu.py` mock timings; `skills.py` skill table + status text; `prompts.py` two skill-list lines. Not ported (they were LLM behaviour changes): skill aliases, missing `times` → 1, the motion examples, mood-guide words. Sketch compiles and was flashed (app restart); MCU `motion_check` OK for all 5 (pushup 3, bounce 3, nod 3, kick 3, shake_paw; peak 157 deg/s on kick) and still OK for wave/wiggle/walk/turn. Tests: test_skills 32 PASS / 0 fail, test_bridge_mcu 13 PASS, test_brain 0 fail. **The new motions have NOT been run on the robot yet** (section 9).
- LLM bench 12-05 (straight to llama.cpp, no memory, nothing sent to the robot, all plans valid): "do 2 push-ups" → pushup 2 ✓ · "bounce three times" → kick 3, bounce 3, wiggle 3 (extra moves) · "nod yes" → nod 1 ✓ · "kick the ball" → shake_paw, wiggle 2, bow ✗ (no kick) · "shake my hand" → shake_paw, wiggle 2, bow ✓+extras · "high five, then 2 push-ups" → shake_paw, pushup 2, bow ✓ · "wave hello and show HI" → wave 2, HI, send ✓ · "wiggle twice, then sit" → wiggle 2, sit ✓ · "celebrate" → wiggle 2, bow, HAPPY!, send ✓ (same style as before). 10–23 s per request; two took ~100–113 s (model load / uncached prompt after the change).

### End of Session 4 (12-03)

**The whole pipeline works on the real robot.** Natural-language MQTT command → Qwen 3.5 0.8B plan → validator → `BridgeMCU` → sketch → servos / LED matrix. Verified end to end on 12-03 ("wave hello and show HI on your screen", "wiggle twice, then sit down", "stand up and turn left 2 steps"; RQD2 saw the HI on the matrix).

| Area | State |
|---|---|
| Poses: stand, sit, lie_down, bow, stretch | ✅ work on the robot (re-checked after the new offsets; all 4 feet touch the ground) |
| wave | ✅ works (v3: feet slide forward under the body + rear crouch, `wave_lean` 18; FL knee 5° straighter, `wave_fl_knee` 5) |
| wiggle | ✅ works |
| walk | ✅ works; **feet no longer slip** (RQD2, 12-05: new feet). **Placeholder:** RQD2's RL policy (MJLab) will replace it |
| Weight balance | RQD2 (12-05): **no longer strongly front heavy.** The front-heavy fixes are still in (`bias` 6, wave lean-back `wave_lean` 18, `turn_sway` 7, kick's forward shift); they were tuned for the old balance — re-check wave/turn/kick and lower `bias` / `wave_lean` if the robot now tips BACK |
| pushup, bounce, nod, kick, shake_paw | 🆕 12-05, in `sketch/gait.h`. Flashed; MCU `motion_check` OK (inside CAL limits, peak ≤ 157 deg/s, start/end at home). **Not yet run on the robot** |
| turn | ⚠️ worked after retune (bias 6, turn_sway 7) but rocked; **not re-checked since the offsets changed** |
| show_text (LED matrix) | ✅ works (own 3×5 font, non-blocking scroll) |
| Joint calibration | ✅ `CAL[]` offsets **+8, 0, −3, −12, +7, +3, −9, +7** (ch 0–7), directions confirmed twice, widened limits kept. FR knee −12 > half a tooth → horn probably one tooth off; refit only if that knee runs short |
| IMU | ❌ MPU-6050 dead (fried). Sketch is ready for a new module on **A4=SDA / A5=SCL** (`Wire2`), 5 V VCC. No fall detection until then: `get_state` reports upright=true, pitch/roll 0 |
| IMU (12-07) | new MPU-6050 on the header SDA/SCL bus (`IMU_BUS Wire`); not yet flashed/verified. No fall reflex yet |
| Battery monitoring | Dropped (RQD2's decision): battery reported as `ok`, never refuses |
| Safety | joint clamp + slew (CAL / 180 deg/s cap), staggered enable, `stop` → freeze + sit, heartbeat (moving + Python silent 5 s → sit), **fall reflex (12-07): tilt > 45° for 0.3 s → stop + lie_down** (works: tilt test in the air) |
| LLM | zero-shot, unchanged. Sometimes drops part of a multi-part request or adds unasked actions — see section 11. **Leave it alone unless RQD2 asks** (rule 9) |

Tests: `tests/test_bridge_mcu.py` (fake Bridge), `tests/test_skills.py`, `tests/test_brain.py` all pass. On the MCU, `motion_check` passes for every motion at the current `GAIT_DEFAULT` (peak ~157 deg/s, no clamping). How to drive the robot from a PC over MQTT: README / section 4 (topics `ME193/q/ryan/cmd`, `/status`, replies on `ME193/q/ryan`).

### Earlier: end of Session 2

- **MQTT: PASS** on test.mosquitto.org (echo test, then the full pipeline).
- **Python pipeline in mock mode: working** and running on the board (`MOCK_MCU=True`). Verified over real MQTT: status JSON, `thinking`/`executing`/`idle`/`fallen`/`low_battery` states, queue (3) + "busy", `stop` while thinking (reply in ~0.3 s, plan discarded) and while executing (halts mid-skill), low-battery and fallen refusals, `send` skill.
- Tests: `tests/test_skills.py` 26/26, `tests/test_brain.py` 11/11 (fake LLM: mid-plan fall, stop during wait/thinking, queue, memory).
- **Demo commands (bench, compact memory, temp 0.2), best run:** "walk 3 then sit" ✓ · "again but twice as many steps" → walk 6 ✓ · "again but backwards" ✓ (one run gave 10 steps) · "celebrate" ✓ (wiggle/bow/HAPPY!) · "show me you're tired" ✗ usually (wiggle/bow, sometimes sit) · "only walk if battery is fine": low battery → refuses ✓ (but sometimes plans a walk; the validator blocks it), good battery → often does NOT walk ✗ · "Type Hi … send 'I am done'" ✓ (sometimes adds a bow or an extra "Ready!" send). Final live run: "sit, wait 3 s, wave" ✓ (105 s incl. model load); "tired" ✗ (repetition loop, rejected). The 0.8B model is noisy; the validator is what keeps it safe.
- Hardware (Session 2b, 12-02): PCA9685 + battery + 8 servos wired; MPU-6050 not yet. PCA9685 found at 0x40 and initialised (raw driver works). Servo mounting tool built: `tools/mount_servos.py` (README "Mount servos") + sketch functions `servo_busy`, `servo_off`, `servos_all_off`. **All 8 servos swept and all 8 horns mounted at 90 deg (12-02).** `BridgeMCU` and the sketch-side skill functions don't exist yet (Session 3/4).

**Session 3a (12-03):** legs on the frame, MPU-6050 wired (VCC 3.3 V, chip X forward, Y left → body axes = chip axes if chip faces up [VERIFY face up]). PCA9685 swapped for a new board at **0x57**: init, prescale and register writes verified (servo motion on the new board not yet seen — its OE must be tied to GND like the first one). **MPU-6050 FAILS:** WHO_AM_I = 0x68 reads fine, but writes are NACKed and after the wake write (PWR_MGMT_1=0x01) the chip vanishes ~0.3 s and comes back in reset state (0x40, asleep) → accel reads all 0. PCA9685 writes on the same bus are perfect, so it's the MPU module/its power or ground (brown-out when it wakes), not the code/bus. Sketch now: MPU reset + retried wake + readback (`mpuReady()` re-inits if asleep), `i2c_read`/`i2c_write` diagnostics, I2C 100 kHz. **Calibration tool written, not yet run:** `tools/calibrate.py` (README "Calibrate joints").

## 9. Next session: tasks

**DONE 12-08: walk balance (GAIT_DEFAULT v4, see section 8).** Still open: `turn left 3` / `turn right 3` with v4 (tune `g turn_sway`, `g roll`), and kick / wave once with the new home (bias -1). Original plan, for reference: on the floor, live tuning in pose_test (lost on reset): (1) `walk forward 3`; rear legs still drag -> `g bias -3` (or power bank forward); tips toward a lifted FRONT leg -> back toward `g bias 0`. (2) balance OK but feet scrape -> `g period 4.8`, then `g lift 9` (`check walk forward 3` first: knees ~176 deg/s). (3) `turn left 3` / `turn right 3`, `g turn_sway` 10-12. (4) in `stand`, check from the side that the rear feet are straight under the hips (or pitch in `tools/imu_watch.py`); if not, `calibrate.py offset 4 6` (a 3 deg hip error = ~6 mm at the foot, as much as the sway). (5) good values -> `GAIT_DEFAULT`. Don't go to bias -6 with sway 14 (rear foot at full reach, knee ~355 deg/s); sway 14 at bias 0 peaks 168 deg/s. Also try kick + wave once (home moved 6 mm).

**NEXT UP (12-07): walk is back on the IK gait (WALK_RL 0). If RQD2 wants RL again:** RQD2 retrains the policy with L_LOWER = 53.134 mm** (RQD2 12-07: 53.134 is the real lower leg; walk_task.py's 67.8 is wrong). Retraining is RQD2's own MJLab work; `policy/` stays read-only for Claude. When the new checkpoint + walk_task.py arrive: set `RL_L_UPPER/RL_L_LOWER` in `sketch/rl_walk.h` AND `L_UPPER, L_LOWER` in `tools/rl_reference.py` to walk_task.py's values (both hard-coded; they must match the TRAINING file, not the robot), re-read the gait constants / start pose / obs / action scale from the new walk_task.py (they may change too), `python3 tools/export_policy.py policy/model_XXX.pt`, restart, `rltest`, `check walk forward 3`.
Meanwhile the current policy (IMU guard flashed) can still be tried in the AIR: `rltest`, `rlimu` signs (nose down -> grav y < 0, right side down -> grav x < 0), `walk forward 1` with `arduino-app-cli monitor` open (actions mostly within +-1). These checks (IMU mapping, action order) carry over to the retrained policy. Floor test is better done with the retrained one. In `tools/pose_test.py`: `rltest` (OK?), `rlimu` while tilting (nose down -> grav y < 0, right side down -> grav x < 0; if a sign is wrong the mapping in `mpuReadSim` is wrong - fix before walking), `walk forward 1` in the air (watch `arduino-app-cli monitor`: actions mostly within +-1), then on the floor. If it fails: compare with `#define WALK_RL 0`. Known gaps: sim lower leg 67.8 mm vs prototype2 53.134 mm (the joint angles are replayed as trained, so the real feet are ~111 mm below the hips, 14 mm forward, instead of the sim's 125 / 9.9); MG90S vs sim servo; the rear-left sag.


**DONE 12-07 (Session 8, see section 8): RL walking policy for `walk forward`.** Original plan, kept for reference: RQD2 has an MJLab RL walking policy (a `.pt`, rsl_rl style) trained on **this robot, prototype2 legs** (67.2 / 53.134 mm, 8 joints, same joint order, + = toward the front). It is a NEW policy, not the one in `silly-walk-sim`.

*Files RQD2 copies to the board, into `~/ArduinoApps/quadbot/policy/` (folder already exists):*

| File | Why it's needed |
|---|---|
| the policy checkpoint (`model_XXX.pt`) | network weights + observation normalizer (mean/std) |
| the **MJLab task / env config** (`.py`, like silly-walk-sim's `drive_task.py`) | defines the **observations** (which terms, order, units, scaling, noise), the **actions** (offsets from a default pose × action scale, or absolute angles; rad or deg), **control rate** / decimation (e.g. 50 Hz), default joint pose, PD gains, velocity command (if any), gait phase/clock (if any), episode length, reset pose |
| the **robot model** (`robot.xml` / `scene.xml`, MJCF) | joint names + order, joint axes / sign directions, joint limits, actuator type (position servo? kp?), body frame (which way is x forward / z up), IMU site position |
| *optional* `policy.onnx` (if exported) | lets us check the C implementation's output against the real network |
| *optional* any notes on training (command speed it walks at, what "good" looked like in sim, video) | helps tune and judge the real robot |

Copy from the PC (board `RQ-D2`, Wi-Fi address seen 12-07: 10.247.137.33; or `RQ-D2.local`; or `adb push` over USB):
```
scp model_XXX.pt task.py robot.xml arduino@10.247.137.33:~/ArduinoApps/quadbot/policy/
```

*Plan once the files are there* (RQD2 chose: run it the way silly-walk-sim does = **on the MCU**; silly-walk-sim's approach is followed but its code is NOT copied — rule 10 still applies to its code):
1. Read the task config + checkpoint (no PyTorch on the board: read the `.pt` zip/pickle directly) and write the exact observation/action spec into this file. Don't guess any term — ask RQD2 if the config doesn't say.
2. Board tool (quadbot's own) that converts the weights + normalizer to `sketch/policy_weights.h`; a small C MLP (`sketch/policy.h`); check C vs a Python reference on fixed test vectors (and vs ONNX if given).
3. Sketch: policy runs at its training rate in place of `walkJoints()` for `walk forward` only (the seam: `motionTargets()` / `motionUpdate()`); outputs → joint degrees through CAL clamp, 180 deg/s slew cap, fall reflex, `stop`/heartbeat. walk backward / turn / wave / etc. stay procedural. Observations need sensors we may not read yet: **gyro** (MPU-6050 gyro registers, not read yet — only accel), projected gravity (from the accel/complementary filter), joint positions (= commanded `jointCur`, no servo feedback), joint velocities (estimated from commanded), last action.
4. Gaps to expect: sim motors vs MG90S (weaker, slower, no position feedback; the rear-left already sags), so start slow/in the air and check with RQD2.

**Start here (after Session 7, 12-07).** Channel map: done (RQD2: all joints moved correctly). IMU signs: confirmed.
- **Fall reflex: works** (12-07, RQD2): tilted in the air and pushed over during `wiggle 3` on the floor → stopped and lay down.
- **prototype2 v2 (taller):** RQD2: the rear-left servo "no longer sags as much. It's still a concern, but it's better." Over MQTT a fall mid-plan should give "Error: I fell over, so I stopped and lay down".
- **Flash v2 + IMU** (restart), then `hw_status` / `get_imu` (robot standing still: pitch/roll near 0?) and `check` every motion. **Then try prototype2 v2** in `tools/pose_test.py`; watch the rear-left knee. If it still sags: swap that servo for a spare (it may be weak), or try `g height`/`g bias` lower. Same order as before, in the air: `stand`, `sit`, `lie_down`, `bow`, `stretch` — RQD2 watches the widened knees (front −75, rear 80) for clearance; then on the floor: `walk forward 1`, `turn left 1`, `wiggle 1`, `wave 1`, then the rest. Tune with `g bias/sway/turn_sway/height` (height only 104–112), put good values into `GAIT_DEFAULT` in `sketch/legs_prototype2.h`. If it falls, ask which way.
- If a pose is too tall/short or a foot isn't under the hip: edit the `P_*` in `legs_prototype2.h` (prototype1 stays untouched).
- To go back to the old legs: `#define LEGS 1` in `sketch.ino`, restart.
- If RQD2 wants to try the new motions (12-05, flashed, math checked, never run on the robot): `tools/pose_test.py` with the robot on the floor: `pushup 1`, `bounce 2`, `nod 2`, `shake_paw`, `kick 1` (kick last: the only one that balances on 3 legs with the body shifted forward; if it tips toward RR, raise `KICK_SHIFT_MM`; if it tips forward, lower it). pushup/bounce/nod are shallow (~6 mm) because of the front knee −65 limit. Also re-check wave/turn now that the robot is less front heavy (lower `bias` / `wave_lean` if it tips back).

### Earlier task list (12-03), on hold — only if RQD2 asks
1. **New IMU (when RQD2 has it):** wire on A4/A5 (5 V VCC, GND shared, AD0 open). Check `hw_status` = `MPU6050 ok` and `get_imu` non-zero (no code change needed). Then: signs with X forward (tilt nose down / roll right), own complementary filter (NOT from silly-walk-sim), fall detection (|pitch| or |roll| > 45° for > 0.3 s) → stop + lie_down on the MCU, report to Python; `get_state` then gives real pitch/roll/upright.
2. **Re-check turn and walk after the offset change** (`tools/pose_test.py`: `turn left 2`, `walk forward 2`). Tune live with `g bias ..`, `g turn_sway ..`, `g turn_stride ..` (check with `check turn left 3` first), then put good values into `GAIT_DEFAULT` in `sketch/legs_prototype2.h`. (Feet no longer slip, 12-05.)
3. **RL walking policy (when RQD2 has it):** it replaces `walkJoints()` as the source of the 8 joint targets per 50 Hz tick (`motionTargets()` / `motionUpdate()` in `sketch.ino`). Keep: joint order = joint index 0–7 (FL hip, FL knee, FR hip, FR knee, RL hip, RL knee, RR hip, RR knee; PCA channel via `JOINT_CH`), joint degrees (+ = toward the front, hip 0 = leg down, knee 0 = straight), CAL limits, 180 deg/s cap, start/end at the home pose. turn/wave/wiggle stay procedural. Ask RQD2 for the policy's observation/action format; don't guess it.
4. **Session 5 (later):** MCU → Python event notify (fall) + the event prompt (`skills.EVENT_SKILLS`), demo-command testing.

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
- **Session 5:** Event handling (MCU → Python notify → LLM with event prompt, `skills.EVENT_SKILLS` already defined), demo-command testing, bug fixes.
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
| 12-03 | LLM kept as is (no prompt/validator/model changes) | RQD2 likes the current behaviour. Change it only when RQD2 asks. |
| 12-05 | Faces feature removed; app restored to GitHub commit 01a1c1b at RQD2's request (the faces prompt changes broke the LLM behaviour he liked). Old version backed up in ~/ArduinoApps-backups/quadbot-2026-12-05-faces. | RQD2 liked the 01a1c1b LLM behaviour, incl. the extras it adds on its own (bowing, dancing, "Gotcha" on the matrix); the 12-04/05 prompt rewrite (faces + new examples) broke it. Same App Lab app/path kept; nothing pushed to GitHub. |
| 12-05 | 5 motion skills added back from the backup (pushup, bounce, nod, kick, shake_paw); prompt gets only their two skill-list lines, `skills.py` only the table entries | RQD2 asked for the motion skills (explicit request, rule 9). The other 12-05 LLM changes (aliases, missing times → 1, examples, mood guide) were left out so the 01a1c1b behaviour stays as close as possible. |
| 12-05 | Prompt example "kick the ball" → kick 1 added (from the backup); rule: never remove examples, adding is OK | Without it the model answered "kick the ball" with shake_paw/wiggle/bow. RQD2: "don't remove examples. you can always add more examples". |
| 12-05 | Examples added: high five + 2 push-ups; two "attitude" examples (do what was asked + one small extra, cheeky reply) | RQD2 wants occasional extra/dropped actions (attitude) while most requests are still followed. `tests/bench_skills.py`, 3 runs × 22 requests: without attitude examples followed 95%, extras in 8/60 plans; with them followed 95%, extras in 15/60. Done with examples only (adding examples is allowed). |
| 12-03 | Walking = placeholder creep gait; RQD2's RL policy will replace walkJoints() | RQD2 is training a straight-walking policy in MJLab (his own sim). |
| 12-03 | Leg lengths 42 / 40 mm (upper / lower) | Measured by RQD2 after the leg redesign. |
| 12-03 | No battery monitoring (battery_v None, never "low") | RQD2: not doing battery life. Low-battery reflex and A0 divider dropped. |
| 12-03 | run_skill is non-blocking on the MCU; Python polls skill_state | MCU loop never blocks (slew/heartbeat keep running), halt is instant, polling = heartbeat. |
| 12-07 | Servos moved to PCA channels 14/15 (FL), 0/1 (FR), 12/13 (RL), 2/3 (RR); joint index kept, `JOINT_CH[]` maps joint → channel | RQD2 re-plugged the servos. Keeping the joint index means CAL, poses, gait and the RL-policy joint order don't change. |
| 12-07 | Leg-dependent numbers split into `legs_prototype1.h` (42/40 mm, saved) and `legs_prototype2.h` (67.2/53.134 mm), `#define LEGS` picks one | RQD2 changed the linkages and wanted the old setup kept as prototype1. One switch, no duplicated math. |
| 12-07 | prototype2 numbers: heights ×1.467, fore/aft mm unchanged, timings unchanged; knee limits front −75 / rear 80 | Same leg proportions → joint angles stay near the tested ones; body unchanged → balance shifts stay in mm. RQD2 OK'd widening limits and checks clearance. |
| 12-07 | Fall reflex on the MCU: accel tilt > 45° for 0.3 s → stop + lie_down, once per fall (re-arm after 1 s upright); Python stops the plan via skill_state `fell` | Safety rule 4 (reflex before any LLM). Accelerometer-only is enough for 45°; 0.3 s filters bumps. The LLM event prompt stays a later task. |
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
| 12-07 | sit hand-tuned by RQD2 (`tools/pose_tune.py`); tuned lie_down reverted (couldn't get up); CAL front knee max 60 -> 75 kept | RQD2: the old CAL ranges were for the old legs; any servo angle he sets is feasible. Only the limits the new poses need were widened; the rest of CAL still guards walk/motions/LLM plans. |

| 12-07 | Lower leg = 53.134 mm (prototype2); the policy's walk_task.py 67.8 is wrong -> retrain | RQD2 (Session 9). Until then the current policy replays its trained joint angles (feet ~111 mm below the hips instead of 125). |
| 12-07 | `walk forward` = RL policy on the MCU (`WALK_RL`), IK walk kept behind the switch | RQD2's plan (12-07). Runs where silly-walk-sim's does (MCU) but no code copied. Speed cap 250 deg/s for the RL walk only and per-walk auto-level: RQD2's choices. |
| 12-08 | MQTT topics `ME193/q/RQD2/...` -> `ME193/q/ryan/...` (config.py, mq.py, README); prompt left as is | RQD2's request. The prompt's send example still names ME193/q/RQD2: rule 9 / never rewrite examples. |
| 12-08 | prototype2 `GAIT_DEFAULT` v4: period 5.0, lift 9, sway 13, bias -1, new `roll` 2 (walk/turn: right side 2 mm lower) | Tuned live by RQD2: v3 still scraped and slipped whenever a LEFT leg was up; imu_watch showed ~1.2 deg left-down stance. With v4 it walks without slipping. Sway 13 kept by RQD2 (less sway = less margin). |
| 12-08 | prototype2 `GAIT_DEFAULT`: bias 6 -> 0, sway 6 -> 10, turnSway 7 -> 10; `walkJoints()` sway ramps in over the first all-feet-down window (own envelope), stride/lift ramp unchanged (also changes prototype1's walk/turn) | Rear legs dragged: bias +6 (prototype1 front-heavy fix; robot no longer front heavy since 12-05) cancelled the forward sway, and the first rear step had almost no sway. Margins first/steady rear step -3.1/0.6 -> 5.6/6.3 mm (walk), turn -3.1/-0.8 -> 4.8/4.0 mm. Not yet run on the robot. |
---

## 11. Known issues / unverified items

**Resolved in Session 1:** Bridge API, `llm` brick model id / memory / temperature / thinking, how Python packages work (paho-mqtt is preinstalled; the app creates a venv in `.cache/.venv` on start, and `python/requirements.txt` works — verified Session 2 with paho-mqtt), system-prompt caching (yes, the static prefix is cached).

**Board / tooling gotchas:**
- **Bridge handlers ran in parallel with loop() (RouterBridge 0.4.4 bug, fixed 12-08 with `loop_lock.h`).** Any new Bridge handler MUST be registered as `Locked<fn>::call`, or the I2C corruption comes back.
- **IMU reads ~4% all-0xFF** (Session 9, robot still, servos limp): rejected in code since Session 9 (`accelPlausible`), but the bus itself glitches. If RL walks halt with "rl walk: IMU lost", check the header SDA/SCL wiring / pull-ups shared by the PCA9685 and MPU-6050.
- `mpuReady()` re-runs the full MPU init (reset + up to ~1 s of blocking retries) if ONE read of 0x6B fails, so with the glitchy bus a `get_state` / `rl_imu` / `hw_status` call can reset the chip and stall the MCU loop. During a walk only `get_state` from an MQTT status request does this (Python polls `skill_state` while a skill runs; rlStep and the fall reflex read the chip directly). Not fixed (scope); fix = retry the 0x6B read before re-initialising.
- `arduino-app-cli app start` (CLI 0.13.0) does **not** stop the running app; it errors. Run `app stop <path>` first.
- The CLI cannot download LLM models. Install them with App Lab (AI model tab) or the local daemon: `curl -X PUT http://127.0.0.1:8800/v1/models/llamacpp:Qwen3.5-0.8B-Q4_0`. Already done on this board (484 MB in `/var/lib/arduino-app-cli/models/llamacpp`).
- `arduino-app-cli app new -b ...` did not write the brick into app.yaml; edit app.yaml by hand.
- `app start` takes ~2.5 min (sketch build/flash + containers). Compile the sketch alone with `arduino-cli` (see README) for faster iteration.

**Session 2 findings:**
- **Stop during prefill stalls the next command.** If `stop` arrives before the LLM has produced its first token (prefill, or the ~90 s first-call model load), the brick's `chat_stream` doesn't return until llama.cpp has generated all `max_tokens` (measured 54 s with 256). The robot halts instantly (safety OK); only the next command is delayed. Capped by `max_tokens=160` (~35 s). llama.cpp itself aborts as soon as the client closes the socket (tested), so the real fix would be calling `http://<llamacpp host>/v1/chat/completions` directly with our own streaming HTTP request and closing it on stop (~30 lines, bypasses the brick's API; only do it if this bothers RQD2 in practice).
- Status shows `thinking` until that stalled call returns, even after `stop`.
- **Repetition loop:** in the final live test "Show me you're tired" produced `wiggle` ×13+ until the 160-token cap; the truncated JSON was rejected ("please rephrase", no motion). "tired" is the weakest demo command.
- The model still sometimes adds an unrequested `send` (copies the "Ready!" example) even with the "send only when asked" rule.
- Model mistakes still seen: emoji in `show_text` (dropped by validator), `bow`/`sit` with `times` (dropped), `wait` with `times` (aliased), plans a walk when battery is low (validator rejects), conditional "only walk if battery is fine" with good battery often doesn't walk, "tired" → wiggle/bow, sometimes copies an example reply ("Backing away and hiding!").
- `arduino-app-cli app start` takes ~1.5 min (Session 2) + ~90 s model load on the first command; send test messages only ~30 s after start, or the app isn't subscribed yet.
- Host python has no paho: run `tests/mq.py` / `tests/test_brain.py` inside `ghcr.io/arduino/app-bricks/python-apps-base:0.12.0` (commands in README).

**LLM behaviour seen in the Session 1 smoke test (temp 0.2, brick memory 4) — mostly fixed in Session 2:**
- "walk forward 3 steps then sit" → correct, but added `"times": 1` to `sit`. A strict validator would reject this.
- "do that again but backwards" → `walk backward **2**` (should be 3). It copied the few-shot example instead of using memory.
- "You did great, celebrate!" → good choice (wiggle, wave, bow), but `show_text` was emoji "🎉🎉🎉" (LED matrix can't show it) and `bow` got `"times": 2`.
- Replies are long, and generation is the slow part (~4.7 tok/s).

**Benchmark method:** while the app runs, POST to `http://127.0.0.1:9999/v1/chat/completions` with the system + user messages; the JSON response has `timings` (`prompt_n`, `cache_n`, `prompt_per_second`, `predicted_per_second`).

**LLM: drops parts of multi-part requests (seen 12-03).** "dance then go for a short walk" → wiggle ×3, bow ×3, show_text "DANCE!", send — no walk, yet the reply said "Dancing and walking!". Also adds unasked actions sometimes ("wave hello and show HI" once got an extra wiggle ×2; "do a stretch" became stand/bow/wiggle). Cause: 0.8B model; the two dance examples in the prompt contain no walk, and it latches onto the first idea.

**LLM behaviour 12-05 (bench_skills, 11 examples):** followed 95%, extra actions in ~27% of plans (random wiggle/bow/text/send). walk backward always gets a bow (walk forward doesn't); "wave hello and show HI" mostly waves now but sometimes swaps in shake_paw or puts the wave after the text; "do a stretch" missed once.

**LLM behaviour seen 12-05 (01a1c1b restored, on the robot):** first command "wave hello and show HI" came back with the closing `]` of the actions list missing → whole plan rejected; the repeat gave wiggle/bow/HI/send with no wave (wave → wiggle swap seen before). The model adds things on its own (a `send` to `ME193/q/RQD2`, bow, wiggle) — RQD2 likes this. `sit`/`bow` with `times` still common (dropped by the validator).

**Walk timeout (12-08):** v4 walk is 5.0 s per step; `BridgeMCU` allows 20 s + 4 s per step, so walk 10 (~52 s incl. the move to home) has ~8 s spare. If period goes above ~5.5 s, raise `TIMEOUT_PER_REP_S` in `python/mcu.py`.

**Walk balance (Session 10, 12-08):** the last front step (FR, ends at t = dur) has only ~0.5 mm margin because stride and sway ramp down during it (small stride there too). If the robot tips on its last step: add a short all-feet-down hold at the end (not done). walk backward has less margin than forward (2.1 mm steady). Margins assume the COM at the hip midpoint [VERIFY].

**Still unverified:**
- **prototype2 (12-07):** never flashed/run. Knee limits −75 / 80 not checked for clearance; MG90S torque with the longer legs; balance with the higher body.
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
| 4e | 12-03 | End-to-end over MQTT on the robot: "wave hello and show HI on your screen" (wave x2, show_text HI - seen by RQD2, send), "wiggle twice, then sit down", "stand up and turn left 2 steps" - all executed, no errors. LLM 18-24 s per command (102 s with model load). Model sometimes adds unasked actions (extra wiggle). |
| 4f | 12-03 | "dance then go for a short walk" → LLM dropped the walk. RQD2: keep the model as is → rule 9 added (no LLM changes unless asked). Handoff sections 8/9/11 rewritten for the next session. |
| 6 | 12-05 | 12-05: faces feature removed; app restored to GitHub commit 01a1c1b at RQD2's request (the faces prompt changes broke the LLM behaviour he liked). Old version backed up in ~/ArduinoApps-backups/quadbot-2026-12-05-faces. (Sessions 5a–5c of 12-04/05 are recorded in the backup's handoff.md.) Old app moved + tar archive; 01a1c1b copied without git metadata/.cache; CAL/calibration.json/GAIT_DEFAULT identical. Tests all pass; live MQTT: wiggle+sit and celebrate OK, "wave hello and show HI" rejected once (malformed JSON), then OK without a wave. LLM improvement suggestions removed from this file. Non-faces items to bring back: waiting for RQD2. |
| 6b | 12-05 | RQD2 asked for the 5 motion skills back: pushup/bounce/nod/kick/shake_paw ported from the backup without face code (gait.h + pose_test.py copied, sketch dispatch, mcu mock timings, skills table, 2 prompt skill-list lines; no aliases/examples/times-default). Notes added: feet no longer slip, robot no longer strongly front heavy. Compiled, flashed, MCU motion_check OK; tests pass (32/13/11). Bench: new skills used for push-ups/nod/shake/high five; "kick the ball" gave shake_paw (no kick); old commands unchanged in style. Motions not yet run on the robot. |
| 6c | 12-05 | Prompt example "kick the ball" → kick 1 added back (RQD2's OK; rule: never remove examples, adding is OK). Tests pass. Bench (llama.cpp direct, nothing sent to the robot, all plans valid): push-ups → pushup 2 ✓; bounce 3 → bounce 3 ✓ (extras gone); nod yes → nod 1 ✓; kick the ball → kick 1 ✓ (was shake_paw/wiggle/bow); shake my hand → shake_paw ✓; "high five, then 2 push-ups" → shake_paw, wiggle 2, bow, HI!, send to `ME193/q/High Five` ✗ (push-ups dropped, unasked send to a made-up topic; the validator allowed it, topic starts with ME193/q/); wave hello + HI → wiggle 2, wave 2, HI ✓; wiggle twice + sit ✓; celebrate → wiggle 2, bow, EXCELLENT! ✓. 9–26 s each (104 s first call). |
| 6d | 12-05 | New `tests/bench_skills.py` (every skill + multi-part requests, scored exact/extra/missed/rejected, N runs, can test a prompt file without restarting; README). Added examples: high five + push-ups, "come over here" (walk + bow), "stop showing off and just sit" (wiggle + sit). A/B, 3 runs each: followed 63/66 both; exact/extra 52/11 → 45/18; median 11–12 s. Seen with the attitude examples: every walk request got a bow (6/6, copies the example), others got a random wiggle/bow/shake_paw; "wave hello and show HI" → shake_paw instead of wave in 3/3 (also 2/3 without them — the high-five example pulls "hello/HI" to shake_paw). All 12 basic skills followed in every run. Deployed (app restarted), tests pass. |
| 6e | 12-05 | Added examples "take 3 steps forward" (plain walk) and "wave goodbye" (wave + BYE). bench_skills 3 runs: followed 63/66, exact 44, extra 19, missed 3. walk forward always exact now (3/3), walk backward still always + bow (3/3); "wave hello and show HI" wave present 2/3 (1× wave after the text = scored missed, 1× shake_paw); new miss: "do a stretch" → wiggle/bow/text once. Extras now also on sit, turn, show text (random wiggle/bow/WAVE text/send). Deployed. |
| 7 | 12-07 | Servos re-plugged by RQD2: FL hip/knee ch 14/15, RL 12/13, FR 0/1, RR 2/3. Added `JOINT_CH[]` + `jointForChannel()` in the sketch (joint index, CAL, poses, gait unchanged); `mount_servos.py`/`calibrate.py` map joint → channel; `calibration.json` channel fields updated. Sketch compiles; not flashed or run on the robot. |
| 7b | 12-07 | (Flashed afterwards; MCU motion_check all OK.) Channel map confirmed on the robot (RQD2). New legs 67.2/53.134 mm made the robot fall (old 76 mm height → knees clamped). Split leg-dependent numbers into `legs_prototype1.h` (saved, LEGS 1 = byte-identical firmware) and `legs_prototype2.h` (heights ×1.467, knee limits −75/80, poses through new IK); `legs.h` + `#define LEGS` in sketch.ino. Python port of the gait math: all prototype2 motions OK (peak 157 deg/s). Compiles both ways. Not flashed, not run on the robot. |
| 7c | 12-07 | prototype2 v1 robot test: rear-left servo sagged in walk/wiggle/wave/shake_paw (fell left); stand/sit held. v2: everything taller (walk 116 = stand, lift 7, period 4.2; wave 117/110 …) so knee loads match prototype1. New MPU-6050 wired on the header bus → `IMU_BUS Wire`. Compiled; not flashed. |
| 7d | 12-07 | IMU face-down fix flashed (roll ≈ 0, upright true), signs confirmed by RQD2; `tools/imu_watch.py`. Fall reflex added (sketch `fallUpdate`, `haltThen`, skill_state `fell`, get_state `falls`; `BridgeMCU` raises on `fell`; new test). Tests pass, compiles; not flashed. |
| 7e | 12-07 | Fall reflex verified on the robot (tilted in the air → lay down). |
| 7f | 12-07 | (Handoff: section 9 lists the files to copy for the RL policy.) Fall reflex also works when pushed over mid-wiggle. prototype2 v2: rear-left sag reduced but still a concern. RQD2 has an MJLab RL walking policy to plug into walk forward. |
| 8 | 12-07 | "say hi" arrived late (sender side) + 129 s model load; fall reflex fired (rear-right knee out of position, fixed by RQD2). `tools/pose_tune.py` written; RQD2 tuned sit + lie_down; poses + front knee max 75 in `legs_prototype2.h`; compiles. |
| 8b | 12-07 | lie_down -> stand failed (front lifted). Sketch: anything starting from lying goes via P_SIT first (`viaSit`). Compiles; RQD2 to restart + test. |
| 8c | 12-07 | Still struggled getting up. RQD2: lie_down rested on the rear knees -> P_LIE rear knee 70 -> 65. Compiled, app restarted (flashed): PCA9685 ok, MPU6050 ok. RQD2 to test lie_down -> stand. |
| 8d | 12-07 | Still failed. P_LIE -> {38,70,18,60}; get-up now rear first: P_RISE (front lie, rear sit) -> P_SIT -> skill/motion. Compiled, flashed (PCA9685 ok, MPU6050 ok). RQD2 to test. |
| 8e | 12-07 | Rear-first get-up still failed. RQD2: keep the new sit, revert lie_down to {43,-70,-43,70}, remove the get-up code, keep front knee max 75. Compiled, flashed. |
| 8f | 12-07 | RL walk: rl_walk.h + policy_weights.h (export_policy.py, rl_reference.py), IMU gyro + sim-frame read, `WALK_RL` switch, rl_selftest/rl_imu, pose_test `rltest`/`rlimu`. Flashed: self-test OK, motion_check OK. Not run on the robot. |
| 9 | 12-07 | Read-only board checks before the RL robot test: self-test + motion_check OK; found ~4% all-0xFF IMU reads accepted as data -> `accelPlausible()` guard in both IMU reads. Flashed (RQD2 OK): checks OK, bad reads now rejected. RQD2: 53.134 mm lower leg is correct -> retrain in sim; rl_walk.h / rl_reference.py leg constants to follow the new walk_task.py. mpuReady re-init on one glitch noted, not fixed. |
| 9b | 12-07 | RQD2: revert sit to the original pose; don't fix the LLM. P_SIT reverted, compiled, not flashed (restart pending RQD2's OK). Robot fell in wave and other motions over MQTT. |
| 9c | 12-07 | RQD2: RL walk didn't work -> WALK_RL 0 (IK walk). Compiled, app restarted: flashed with old sit + IMU guard; checks OK. |
| 10 | 12-08 | RQD2: prototype2 IK walk, rear legs drag. bias 6 -> 0, sway 6 -> 10, turnSway 7 -> 10 (legs_prototype2.h) + faster sway ramp-in (gait.h, shared). Python port (scratch) + support-triangle margin: walk first/steady rear step -3.1/0.6 -> 5.6/6.3 mm, turn -3.1/-0.8 -> 4.8/4.0; all 11 motion checks OK (peak 157). Compiles LEGS 1 and 2, tests pass. Flashed (RQD2 OK): MCU motion_check all 11 OK, same peaks. Not yet run on the robot. |
| 10b | 12-08 | Robot test of v3 (RQD2): fore/aft balance right, but rear feet still scrape, and FR lifts ~0.5 mm while RL swings (body rolls about the FL-RR diagonal toward the lifted corner) -> FR unloaded, robot slips when RR swings. Suggested live (pose_test, not in GAIT_DEFAULT yet): `g period 5.0`, `g lift 9`, `g sway 12`, `g bias -2` (port: rear-step margin 6.3 -> 8.6 mm, front 6.4 unchanged, turn 4.0 -> 5.1 rear / 3.0 front, lift 7 -> 9, peak 172 deg/s, 4.8 mm/s). FR knee: 1 deg = 0.25 mm foot height at 116, so 0.5 mm = ~2 deg (offset error or servo sag) - test `j 3 -28` in stand. Waiting for RQD2's results. |
| 10c | 12-08 | Live `g period 5.0 / lift 9 / sway 12 / bias -2`: FR/RL slips gone, but RR slides while FL is up. `g sway 13 / bias -1` (check OK, peak 172) didn't fix it. Every slip so far is with a LEFT leg up; imu_watch in stand, both directions on the floor: roll -1.2 deg (left side ~2.4 mm low), pitch -3.3 (nose up; chip mount or rear low, not looked at). New gait param `roll` (legs.h, last member so prototype1 gets 0): walk/turn only, right feet raised by roll mm (body leans right), same envelope as sway, so home and other motions unchanged; `g roll`, gait_get, pose_test help, README. Port (COM 2.4 mm left, live values): FL/FR/RL/RR margin roll 0: 2.8/6.8/4.0/7.9 mm, roll 2: 4.6/5.0/5.7/6.1, roll 3: 5.5/4.1/6.6/5.3; all motions OK, peak 172. Compiles LEGS 1 and 2. Flashed 12-08 (RQD2 OK): hw ok, gait_get shows roll=0.0; live period 5.0 / lift 9 / sway 13 / bias -1 / roll 2 set via gait_set, MCU motion_check all 11 OK (walk 172, backward 166, turn 130/133, wave/kick 157). Not yet walked with roll; values not in GAIT_DEFAULT yet. |
| 10d | 12-08 | With the live values (period 5.0, lift 9, sway 13, bias -1, roll 2) the robot walks without slipping (RQD2). Asked about less sway: options given (sway 12/11, gap 0.4 + period 5.4); RQD2 keeps sway 13. Saved as GAIT_DEFAULT v4, compiles, port check all OK (same peaks as the MCU). |
| 10e | 12-08 | GAIT_DEFAULT v4 flashed (RQD2 OK): gait_get shows it, motion_check all OK. MQTT topics switched to `ME193/q/ryan/...`; status round trip verified on the new topic. Tests pass (test_skills own-cmd test now uses the new topic). Prompt still mentions RQD2 / ME193/q/RQD2 (not changed, rule 9). |
