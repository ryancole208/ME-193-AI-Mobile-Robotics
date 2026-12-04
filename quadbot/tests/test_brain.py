"""Offline executor tests: fake LLM (fixed plans), MockMCU, MQTT publish captured.
Needs paho, so run it in the App Lab base image (host python has no paho):
  docker run --rm -v ~/ArduinoApps/quadbot:/q:ro --entrypoint python \
    ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /q/tests/test_brain.py
"""
import time, threading
import sys; from pathlib import Path; sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "python"))
import config; config.MOCK_SPEED = 0.2
import brain, mcu
out = []
class FakeLLM:
    def __init__(self): self.plans = []; self.delay = 0.5; self.stopped = threading.Event()
    def chat_stream(self, msg):
        self.last_msg = msg; time.sleep(self.delay); yield self.plans.pop(0)
    def stop_stream(self): self.stopped.set()
llm = FakeLLM(); m = mcu.MockMCU(lambda s: None)
b = brain.Brain(m, llm); b.publish = lambda text, topic=config.TOPIC_OUT: out.append((round(time.time()-T0,1), topic, text))
threading.Thread(target=b._worker, daemon=True).start()
def wait_idle(t=20):
    end = time.time() + t
    while time.time() < end and (b.state != "idle" or not b.queue.empty()): time.sleep(0.05)
fails = 0
def check(name, cond):
    global fails; fails += not cond; print(("PASS " if cond else "FAIL ") + name, flush=True)

# 1. normal plan incl. send + compact memory
T0 = time.time(); out.clear()
llm.plans = ['{"actions":[{"skill":"stand"},{"skill":"send","topic":"ME193/q/RQD2/x","message":"hi"}],"reply":"Done!"}']
b._on_cmd("stand and say hi"); time.sleep(0.1); wait_idle()
check("send + reply", [o[1:] for o in out] == [("ME193/q/RQD2/x", "hi"), (config.TOPIC_OUT, "Done!")])
check("posture standing", m.get_state()["posture"] == "standing")
llm.plans = ['{"actions":[],"reply":"ok"}']; b._on_cmd("again"); time.sleep(0.1); wait_idle()
check("compact memory in prompt", 'Previous request: stand and say hi' in llm.last_msg and '"skill": "stand"' in llm.last_msg)

# 2. fall in the middle of a plan -> remaining walk refused
T0 = time.time(); out.clear()
llm.plans = ['{"actions":[{"skill":"sit"},{"skill":"wait","seconds":2},{"skill":"walk","direction":"forward","steps":2}],"reply":"Done"}']
b._on_cmd("sit wait walk"); time.sleep(1.0); m.set_mock("upright=no"); wait_idle()
check("mid-plan fall stops plan", out and "not upright" in out[-1][2] and not any(o[2] == "Done" for o in out)); m.set_mock("reset")

# 3. stop during wait -> quick, no reply, queue dropped
T0 = time.time(); out.clear()
llm.plans = ['{"actions":[{"skill":"wait","seconds":5},{"skill":"bow"}],"reply":"Bowed"}', '{"actions":[{"skill":"bow"}],"reply":"queued one"}']
b._on_cmd("wait then bow"); b._on_cmd("queued"); time.sleep(1.5); b._on_cmd("STOP"); wait_idle()
texts = [o[2] for o in out]; check("stop during wait", len(texts) == 2 and texts[0].startswith("Queued") and texts[1] == "Stopped." and b.state == "idle")

# 4. stop while thinking -> plan discarded, stop_stream called
T0 = time.time(); out.clear(); llm.delay = 1.5
llm.plans = ['{"actions":[{"skill":"bow"}],"reply":"Bowed"}']
b._on_cmd("bow"); time.sleep(0.5); b._on_cmd("stop"); wait_idle(); llm.delay = 0.5
check("stop while thinking", [o[2] for o in out] == ["Stopped."] and llm.stopped.is_set())

# 5. after stop, new commands work again
T0 = time.time(); out.clear(); llm.plans = ['{"actions":[{"skill":"sit"}],"reply":"Sat"}']
b._on_cmd("sit"); time.sleep(0.1); wait_idle()
check("works after stop", [o[2] for o in out] == ["Sat"])

# 6. queue full
T0 = time.time(); out.clear(); llm.delay = 1.0
llm.plans = ['{"actions":[],"reply":"a"}'] * 4
b._on_cmd("a"); time.sleep(0.1)
for c in "bcde": b._on_cmd(c)
check("busy when full", out[-1][2] == "I'm busy, try again soon.")
end = time.time() + 10
while time.time() < end and [o[2] for o in out].count("a") < 4: time.sleep(0.05)
check("4 answered", [o[2] for o in out].count("a") == 4)

# 7. status JSON
st = b.status(); check("status keys", set(st) == {"state","current","queue","posture","battery_v","upright","last_cmd"})
m.set_mock("battery=4.2"); check("status low_battery", b.status()["state"] == "low_battery"); m.set_mock("reset")
print("FAILURES:", fails)
