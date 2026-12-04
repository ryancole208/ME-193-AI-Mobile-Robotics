"""The Linux-side pipeline (spec sections 3-4).

Threads:
  - paho MQTT thread: on_message. Handles the FAST PATHS directly
    (`stop`, `/status`, mock test commands) so they never wait on the LLM.
  - worker thread: takes one command at a time from the queue,
    asks the LLM, validates the plan and executes it.

Stop handling: `stop` bumps a generation counter, sets `stop_event`, empties the
queue, cancels the LLM stream and halts the MCU. The worker checks the event
between every step, so a running or thinking command is abandoned.
"""

import json
import queue
import threading
import time

import paho.mqtt.client as mqtt

import config
import prompts
import skills


def log(msg):
    print(msg, flush=True)


class Brain:
    def __init__(self, mcu, llm):
        self.mcu = mcu
        self.llm = llm
        self.queue = queue.Queue(maxsize=config.MAX_QUEUE)
        self.stop_event = threading.Event()
        self._lock = threading.Lock()   # guards the fields below
        self._gen = 0                   # bumped by every stop
        self.state = "idle"             # idle | thinking | executing
        self.current = ""
        self.last_cmd = ""
        # compact LLM memory: last request whose plan passed validation, and its actions
        self.prev_request = None
        self.prev_actions = None

        self.client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
        self.client.on_connect = self._on_connect
        self.client.on_connect_fail = self._on_connect_fail
        self.client.on_disconnect = self._on_disconnect
        self.client.on_message = self._on_message
        self.client.reconnect_delay_set(1, 30)

    # ------------------------------------------------------------ start
    def start(self):
        threading.Thread(target=self._worker, name="worker", daemon=True).start()
        # connect_async + loop_start: keeps retrying in the background if the network is down
        self.client.connect_async(config.BROKER, config.PORT, keepalive=30)
        self.client.loop_start()
        log(f"Brain started (MOCK_MCU={config.MOCK_MCU}), connecting to {config.BROKER}:{config.PORT}")

    # ------------------------------------------------------------ MQTT callbacks
    def _on_connect(self, client, userdata, flags, reason_code, properties):
        log(f"MQTT connected to {config.BROKER}:{config.PORT} ({reason_code})")
        topics = [(config.TOPIC_CMD, 1), (config.TOPIC_STATUS, 1)]
        if config.MOCK_MCU:
            topics.append((config.TOPIC_MOCK, 1))
        client.subscribe(topics)

    def _on_connect_fail(self, client, userdata):
        log(f"MQTT FAILED to connect to {config.BROKER}:{config.PORT} (will retry)")

    def _on_disconnect(self, client, userdata, flags, reason_code, properties):
        log(f"MQTT disconnected ({reason_code}), will reconnect")

    def _on_message(self, client, userdata, msg):
        text = msg.payload.decode("utf-8", errors="replace").strip()
        log(f"MQTT rx [{msg.topic}] {text!r}")
        try:
            if msg.topic == config.TOPIC_STATUS:
                self.publish(json.dumps(self.status()))
            elif msg.topic == config.TOPIC_MOCK:
                self.publish(self.mcu.set_mock(text))
            elif msg.topic == config.TOPIC_CMD:
                self._on_cmd(text)
        except Exception as e:   # never let one bad message kill the MQTT thread
            log(f"error handling {msg.topic}: {e!r}")
            self.publish(f"Error: {e}")

    def _on_cmd(self, text):
        if text.lower() == "stop":
            self.stop()
            return
        if not text:
            return
        with self._lock:
            gen = self._gen
            busy = self.state != "idle" or not self.queue.empty()
        try:
            self.queue.put_nowait((gen, text))
        except queue.Full:
            self.publish("I'm busy, try again soon.")
            return
        if busy:
            self.publish(f"Queued ({self.queue.qsize()} waiting): {text}")

    # ------------------------------------------------------------ fast paths
    def stop(self):
        with self._lock:
            self._gen += 1
            self.stop_event.set()
            dropped = 0
            while True:
                try:
                    self.queue.get_nowait()
                    dropped += 1
                except queue.Empty:
                    break
            was = self.state
        if was == "thinking":
            self.llm.stop_stream()       # stop token generation now
        try:
            self.mcu.halt()
        except Exception as e:
            log(f"halt failed: {e!r}")
        log(f"STOP (was {was}, dropped {dropped} queued)")
        self.publish("Stopped.")

    def status(self):
        st = self.mcu.get_state()
        with self._lock:
            state, current, last = self.state, self.current, self.last_cmd
        if not st["upright"]:
            state = "fallen"
        elif not st["battery_ok"]:
            state = "low_battery"
        return {"state": state, "current": current, "queue": self.queue.qsize(),
                "posture": st["posture"],
                "battery_v": None if st["battery_v"] is None else round(st["battery_v"], 2),
                "upright": st["upright"], "last_cmd": last}

    def publish(self, text, topic=config.TOPIC_OUT):
        log(f"MQTT tx [{topic}] {text}")
        self.client.publish(topic, text, qos=1)

    # ------------------------------------------------------------ worker
    def _set(self, **kw):
        with self._lock:
            for k, v in kw.items():
                setattr(self, k, v)

    def _worker(self):
        while True:
            gen, text = self.queue.get()
            with self._lock:
                if gen != self._gen:      # a stop came after this was queued
                    continue
                self.stop_event.clear()
                self.state, self.current, self.last_cmd = "thinking", "", text
            try:
                self._handle(text)
            except Exception as e:
                log(f"command failed: {e!r}")
                self.publish(f"Error: {e}")
            finally:
                self._set(state="idle", current="")

    def _ask_llm(self, user_msg):
        """Stream the answer so stop_stream() can cut it short. Returns (text, seconds)."""
        t0 = time.time()
        parts = []
        for chunk in self.llm.chat_stream(user_msg):
            parts.append(chunk)
        return "".join(parts), time.time() - t0

    def _handle(self, text):
        st = self.mcu.get_state()
        state_line = prompts.state_string(st["posture"], st["battery_v"], st["battery_ok"],
                                          st["pitch"], st["roll"], st["upright"])
        user_msg = prompts.build_user_message(state_line, text, self.prev_request, self.prev_actions)
        raw, dt = self._ask_llm(user_msg)
        log(f"LLM {dt:.1f}s for {text!r}: {raw.strip()}")
        if self.stop_event.is_set():
            log("plan discarded (stopped while thinking)")
            return

        try:
            actions, reply, notes = skills.validate_plan(skills.parse_plan(raw), st)
        except skills.PlanError as e:
            log(f"plan rejected: {e}")
            self.publish(str(e))
            return
        for n in notes:
            log(f"validator: {n}")
        self.prev_request, self.prev_actions = text, actions

        self._set(state="executing")
        for i, a in enumerate(actions):
            if self.stop_event.is_set():
                return                    # stop() already replied "Stopped."
            # State can change mid-plan (fall, battery sag): re-check before moving.
            reason = skills.safety_reason(a["skill"], self.mcu.get_state())
            if reason:
                self.publish(f"Stopped the plan: {reason}")
                return
            self._set(current=f"{skills.describe(a)} (step {i + 1} of {len(actions)})")
            if not self._execute(a):
                return
        if not self.stop_event.is_set():
            self.publish(reply)

    def _execute(self, a):
        """Run one action. Returns False if interrupted."""
        if a["skill"] == "wait":
            return not self.stop_event.wait(a["seconds"])
        if a["skill"] == "send":
            self.publish(a["message"], topic=a["topic"])
            return True
        return self.mcu.run_skill(a, self.stop_event)
