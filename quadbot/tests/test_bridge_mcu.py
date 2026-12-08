"""Offline tests for mcu.BridgeMCU with a fake Bridge (no hardware, host python):
    python3 tests/test_bridge_mcu.py
"""
import json, threading, time
import sys; from pathlib import Path; sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "python"))
import mcu


class FakeBridge:
    """Sketch stand-in: run_skill starts a skill that is 'running' for `dur` seconds."""
    def __init__(self):
        self.calls = []; self.dur = 0.5; self.until = 0; self.imu = False; self.fail_state = False; self.fell = False
    def call(self, name, *args, timeout=None):
        self.calls.append(name)
        if name == "run_skill":
            self.last_run = args
            if args[0] in ("stand", "sit", "lie_down", "bow", "stretch", "walk", "turn", "wave", "wiggle", "show_text",
                           "pushup", "bounce", "nod", "kick", "shake_paw"):
                self.until = time.time() + self.dur
                return "started " + args[0]
            return "error: unknown skill " + args[0]
        if name == "skill_state":
            if time.time() < self.until: return "running x"
            return "idle posture=lying fell" if self.fell else "idle posture=standing"
        if name == "halt":
            self.until = 0
            return "halted, sitting"
        if name == "get_state":
            if self.fail_state:
                raise TimeoutError("no reply")
            return json.dumps({"posture": "standing", "moving": False, "skill": "", "imu": self.imu,
                               "pitch": 3.0, "roll": -2.0, "upright": True})
        raise ValueError(name)


fails = 0
def check(name, cond):
    global fails; fails += not cond; print(("PASS " if cond else "FAIL ") + name, flush=True)

m = mcu.BridgeMCU.__new__(mcu.BridgeMCU)   # skip __init__ (it imports the real Bridge)
logs = []
m.log, m._imu_warned, m.Bridge = logs.append, False, FakeBridge()
stop = threading.Event()

t0 = time.time(); ok = m.run_skill({"skill": "sit"}, stop)
check("run_skill waits until idle", ok and 0.45 < time.time() - t0 < 1.0)
check("run_skill polls skill_state", m.Bridge.calls.count("skill_state") >= 3)

m.Bridge.dur = 5
threading.Timer(0.3, lambda: (stop.set(), m.halt())).start()
t0 = time.time(); ok = m.run_skill({"skill": "stretch"}, stop)
check("stop interrupts within 0.2 s", ok is False and time.time() - t0 < 0.6)
check("halt reached the MCU", "halt" in m.Bridge.calls)
stop.clear()

m.Bridge.dur = 0.2
check("walk passes direction + steps", m.run_skill({"skill": "walk", "direction": "backward", "steps": 3}, stop)
      and m.Bridge.last_run == ("walk", "backward", 3))
m.Bridge.fell = True
try:
    m.run_skill({"skill": "walk", "direction": "forward", "steps": 1}, stop); raised = ""
except RuntimeError as e:
    raised = str(e)
check("fall reflex (skill_state '... fell') stops the plan", "fell over" in raised)
m.Bridge.fell = False
check("wave passes times", m.run_skill({"skill": "wave", "times": 2}, stop) and m.Bridge.last_run == ("wave", "", 2))
check("show_text passes the text", m.run_skill({"skill": "show_text", "text": "HI"}, stop)
      and m.Bridge.last_run == ("show_text", "HI", 1))
try:
    m.run_skill({"skill": "fly"}, stop); check("unknown skill raises", False)
except RuntimeError as e:
    check("unknown skill raises", "fly" in str(e))

st = m.get_state()
check("get_state keys", set(st) == {"posture", "battery_v", "battery_ok", "pitch", "roll", "upright"})
check("battery not measured -> ok", st["battery_v"] is None and st["battery_ok"] is True)
check("imu warning logged once", sum("IMU not available" in l for l in logs) == 1 and (m.get_state(), sum("IMU not available" in l for l in logs))[1] == 1)
m.Bridge.fail_state = True
check("get_state failure -> not upright", m.get_state()["upright"] is False)

import prompts
check("state string without battery", "battery=ok," in prompts.state_string("standing", None, True, 0, 0, True))

print("ALL PASS" if not fails else f"{fails} FAILED")
sys.exit(1 if fails else 0)
