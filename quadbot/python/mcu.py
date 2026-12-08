"""MCU interface used by the pipeline: MockMCU (no hardware) and BridgeMCU (real sketch).

Both classes have the same methods:
    get_state()               -> dict(posture, battery_v, battery_ok, pitch, roll, upright)
                                 (battery_v None = not measured; battery_ok is then True)
    run_skill(action, stop)   -> True if finished, False if interrupted by stop (threading.Event)
    halt()                    -> stop all motion now and sit (called from the MQTT thread)

`wait` and `send` are handled in Python (brain.py) and never reach the MCU.
"""

import threading
import time

import config

# Rough durations (seconds) used by the mock, so status/stop can be tested.
_MOCK_SECONDS = {"stand": 1.5, "sit": 1.5, "lie_down": 2.0, "bow": 2.5, "stretch": 3.0,
                 "show_text": 2.0}
_MOCK_PER_REP = {"walk": 1.0, "turn": 1.0, "wave": 1.5, "wiggle": 1.0,   # per step / per time
                 "pushup": 1.7, "bounce": 0.6, "nod": 1.0, "kick": 1.5}
_MOCK_SECONDS["shake_paw"] = 5.1
_POSTURE_AFTER = {"sit": "sitting", "lie_down": "lying"}                 # everything else -> standing


class MockMCU:
    """Fake robot: logs each skill, sleeps for a plausible time, tracks posture.
    battery_v / upright can be changed at runtime over MQTT (TOPIC_MOCK) for tests."""

    def __init__(self, log):
        self.log = log
        self._lock = threading.Lock()
        self.posture = "sitting"
        self.battery_v = config.MOCK_BATTERY_V
        self.upright = True

    def get_state(self):
        with self._lock:
            return {
                "posture": self.posture,
                "battery_v": self.battery_v,
                "battery_ok": self.battery_v >= config.LOW_BATTERY_V,
                "pitch": 2.0 if self.upright else 80.0,
                "roll": -1.0,
                "upright": self.upright,
            }

    def run_skill(self, action, stop):
        skill = action["skill"]
        reps = action.get("steps", action.get("times", 1))
        duration = _MOCK_SECONDS.get(skill, _MOCK_PER_REP.get(skill, 1.0) * reps)
        self.log(f"[MOCK MCU] {action}  (~{duration:.1f}s)")
        if stop.wait(duration * config.MOCK_SPEED):     # returns True if stop was set
            return False
        with self._lock:
            if skill != "show_text":
                self.posture = _POSTURE_AFTER.get(skill, "standing")
        return True

    def halt(self):
        with self._lock:
            self.posture = "sitting"
        self.log("[MOCK MCU] HALT -> sit")

    def set_mock(self, command):
        """Test hook. command: 'battery=4.2' | 'upright=no' | 'upright=yes' | 'reset'.
        Returns a short description of the new state."""
        key, _, value = command.strip().lower().partition("=")
        with self._lock:
            if key == "battery":
                self.battery_v = float(value)
            elif key == "upright":
                self.upright = value in ("yes", "true", "1")
                if not self.upright:
                    self.posture = "lying"
            elif key == "reset":
                self.battery_v, self.upright, self.posture = config.MOCK_BATTERY_V, True, "sitting"
            else:
                raise ValueError(f"unknown mock command {command!r}")
        return f"mock state: battery={self.battery_v}V upright={self.upright} posture={self.posture}"


class BridgeMCU:
    """Real robot through the Router Bridge (sketch side: run_skill / halt / get_state /
    skill_state in sketch/sketch.ino).

    run_skill on the sketch only STARTS a skill; this class polls skill_state until it is
    idle. So the MCU never blocks, `halt` (MQTT thread) is handled at once, and the polling
    doubles as the heartbeat (the sketch sits if Python is silent > 5 s while moving).
    No battery sensing (RQD2, 12-03): battery_v is None and battery_ok always True.
    IMU (12-07): the sketch reports real pitch/roll/upright; its fall reflex (tilt > 45 deg
    for 0.3 s -> stop + lie_down) ends a running skill with skill_state '... fell'.
    """

    POLL_S = 0.1
    # Timeout per skill = BASE + PER_REP * steps/times (walk 10 steps ~ 24 s + moves to/from home).
    TIMEOUT_BASE_S = 20
    TIMEOUT_PER_REP_S = 4
    TEXT_TIMEOUT_S = 15          # 20 chars scroll in ~8 s

    def __init__(self, log):
        from arduino.app_utils import Bridge
        self.Bridge = Bridge
        self.log = log
        self._imu_warned = False

    def get_state(self):
        import json
        try:
            s = json.loads(self.Bridge.call("get_state", timeout=2))
        except Exception as e:
            self.log(f"get_state failed: {e!r}")
            # Unknown state: report it as unsafe so walking is refused.
            return {"posture": "unknown", "battery_v": None, "battery_ok": True,
                    "pitch": 0.0, "roll": 0.0, "upright": False}
        if not s.get("imu") and not self._imu_warned:
            self.log("IMU not available: pitch/roll = 0 and upright assumed (no fall detection)")
            self._imu_warned = True
        return {"posture": s["posture"], "battery_v": None, "battery_ok": True,
                "pitch": float(s["pitch"]), "roll": float(s["roll"]), "upright": bool(s["upright"])}

    def run_skill(self, action, stop):
        """True when the skill finished, False if stopped. Raises RuntimeError on MCU errors."""
        import time
        if stop.is_set():
            return False
        skill = action["skill"]
        reps = int(action.get("steps", action.get("times", 1)))
        arg = action.get("text", "") if skill == "show_text" else action.get("direction", "")
        reply = self.Bridge.call("run_skill", skill, arg, reps, timeout=2)
        if not str(reply).startswith("started"):
            raise RuntimeError(f"robot can't do '{skill}' ({reply})")
        timeout = (self.TEXT_TIMEOUT_S if skill == "show_text"
                   else self.TIMEOUT_BASE_S + self.TIMEOUT_PER_REP_S * reps)
        t_end = time.time() + timeout
        while time.time() < t_end:
            if stop.wait(self.POLL_S):
                return False         # brain.stop() already called halt()
            state = self.Bridge.call("skill_state", timeout=2)
            if state.startswith("idle"):
                if state.endswith(" fell"):   # MCU fall reflex (12-07): it stopped and lay down
                    raise RuntimeError("I fell over, so I stopped and lay down")
                return True
        self.halt()
        raise RuntimeError(f"'{skill}' did not finish in {timeout} s, halted")

    def halt(self):
        reply = self.Bridge.call("halt", timeout=2)
        self.log(f"MCU halt: {reply}")
