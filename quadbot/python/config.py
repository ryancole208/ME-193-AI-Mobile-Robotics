"""All tunable settings in one place."""

# ---- Mode flags ----
MOCK_MCU = False            # True = fake the MCU (mcu.MockMCU). False = real sketch over the Bridge.

# ---- Hardware smoke test (Session 1 leftover b; run once the I2C chips are wired) ----
RUN_BRIDGE_SMOKE_TEST = False   # ping, I2C scan, IMU print, optional servo sweep (needs MOCK_MCU=False)
IMU_PRINT_SECONDS = 20      # log pitch/roll from the MCU for this long (0 = skip)
# Servo sweep test: set to a PCA9685 channel (0-7) to sweep ONE servo, or None to skip.
# The sweep stays within 90 +/- 30 deg so it is safe even with a horn attached.
SERVO_TEST_CHANNEL = None

# ---- Mock MCU ----
MOCK_BATTERY_V = 5.1        # starting fake battery voltage
MOCK_SPEED = 1.0            # multiplies the fake skill durations (0.1 = 10x faster)

# ---- Robot ----
LOW_BATTERY_V = 4.4         # below this: battery_ok = False, walking refused (spec section 6)

# ---- LLM ----
LLM_MODEL = "llamacpp:Qwen3.5-0.8B-Q4_0"   # must match app.yaml
LLM_TEMPERATURE = 0.2
LLM_MAX_TOKENS = 160        # longest valid plan seen: 98 tokens. Also caps the stall after a stop during prefill (handoff s11)
# Memory: the brick's chat history is OFF (with_memory(0)). Instead brain.py puts the
# previous request + validated actions into each user message ("compact memory"):
# ~90 prompt tokens instead of 140-260, and less copying of old answers.

# ---- Pipeline ----
MAX_QUEUE = 3               # commands waiting behind the running one; more -> "I'm busy"
MAX_ACTIONS = 8             # longer plans are cut to this many actions

# ---- MQTT broker (same setup as door-to-door-tracker: public broker, no login, no TLS) ----
BROKER = "test.mosquitto.org"
PORT = 1883

# ---- MQTT topics (spec section 4) ----
TOPIC_CMD = "ME193/q/ryan/cmd"
TOPIC_STATUS = "ME193/q/ryan/status"
TOPIC_OUT = "ME193/q/ryan"   # 12-08: was ME193/q/RQD2 (RQD2 asked to switch to ryan)
TOPIC_MOCK = "ME193/q/ryan/mock"   # only subscribed when MOCK_MCU: "battery=4.2", "upright=no", "reset"
