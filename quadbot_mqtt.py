"""Talk to the quadbot (UNO Q) over MQTT from your computer.

Run:  python quadbot_mqtt.py
Then type commands at the prompt:
    wave hello            -> sent to ME193/q/RQD2/cmd
    ?                     -> sent to ME193/q/RQD2/status (asks for a status reply)
    stop               say   -> halts the robot at once
    quit                  -> exit this program (Ctrl+C also works)
Everything the robot says (on ME193/q/RQD2) is printed as it arrives.
"""
import time

from mqttlib import MQTTClient

BASE = "ME193/q/ryan"
CMD_TOPIC = BASE + "/cmd"
STATUS_TOPIC = BASE + "/status"


def on_message(topic, payload):
    print(f"\n[robot] {payload}\n> ", end="", flush=True)


with MQTTClient() as client:
    client.subscribe(BASE, on_message)
    time.sleep(1)  # let the subscription reach the broker
    print(f"Connected to test.mosquitto.org, listening on {BASE}")
    print("Type a command (or ? for status, quit to exit). "
          "Replies take ~20 s, ~100 s for the first one.")
    try:
        while True:
            text = input("> ").strip()
            if not text:
                continue
            if text.lower() in ("quit", "exit"):
                break
            topic = STATUS_TOPIC if text == "?" else CMD_TOPIC
            client.publish(topic, text).wait_for_publish(5)
            print(f"sent to {topic}: {text}")
    except KeyboardInterrupt:
        pass
    print("Exiting...")
