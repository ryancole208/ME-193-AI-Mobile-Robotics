"""MQTT test client: publish to quadbot and print everything on ME193/q/RQD2.
usage: mq.py WAIT_S [suffix:payload ...]
  cmd:walk 2 steps   send, then wait up to WAIT_S for the next message
  cmd!:stop          send without waiting      sleep:5   pause 5 s
  status:?  mock:battery=4.2  mock:upright=no  mock:reset
Host python has no paho; run it in the App Lab base image:
  docker run --rm --network host -v ~/ArduinoApps/quadbot/tests:/t:ro --entrypoint python \
    ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /t/mq.py 60 "cmd:wave hello"
"""
import sys, time, threading
import paho.mqtt.client as mqtt
OUT = "ME193/q/RQD2"
wait_s = float(sys.argv[1]); msgs = sys.argv[2:]
got = threading.Event(); t0 = time.time()
def on_msg(c, u, m):
    print(f"[{time.time()-t0:6.1f}s] {m.topic}: {m.payload.decode(errors='replace')}", flush=True); got.set()
c = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2); c.on_message = on_msg
c.connect("test.mosquitto.org", 1883); c.subscribe(OUT, qos=1); c.loop_start(); time.sleep(1.5)
for m in msgs:
    suffix, payload = m.split(":", 1)
    if suffix == "sleep":
        time.sleep(float(payload)); continue
    nowait = suffix.endswith("!")          # 'cmd!:x' = send without waiting for a reply
    suffix = suffix.rstrip("!")
    got.clear(); print(f"[{time.time()-t0:6.1f}s] >> {OUT}/{suffix}: {payload}", flush=True)
    c.publish(f"{OUT}/{suffix}", payload, qos=1)
    if not nowait: got.wait(wait_s); time.sleep(0.5)
time.sleep(1 if msgs else wait_s); c.loop_stop()
