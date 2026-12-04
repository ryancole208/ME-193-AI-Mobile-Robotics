"""Hardware smoke test (Session 1): Bridge ping, I2C scan, IMU print, one-servo sweep.

Run it by setting RUN_BRIDGE_SMOKE_TEST = True and MOCK_MCU = False in config.py.
Prints clear PASS/FAIL lines so `arduino-app-cli app logs` is easy to read.
(The Session 1 LLM and MQTT echo tests passed and were removed; see handoff.md.)
"""

import time

import config


def log(msg):
    print(msg, flush=True)


# ---------------------------------------------------------------- Bridge
def bridge_smoke_test():
    """Python calls MCU functions that return values."""
    from arduino.app_utils import Bridge

    log("=== Bridge smoke test ===")
    try:
        t = time.time()
        reply = Bridge.call("ping", 42, timeout=5)
        log(f"Bridge PASS: ping(42) -> {reply!r} in {(time.time() - t) * 1000:.0f} ms")
        log(f"MCU hardware: {Bridge.call('hw_status', timeout=5)}")
    except Exception as e:
        log(f"Bridge FAIL: {e!r}")
        return

    # IMU: pitch/roll from the MCU, once per 0.5 s
    end = time.time() + config.IMU_PRINT_SECONDS
    while time.time() < end:
        log(f"IMU: {Bridge.call('get_imu', timeout=5)}")
        time.sleep(0.5)

    if config.SERVO_TEST_CHANNEL is not None:
        ch = int(config.SERVO_TEST_CHANNEL)
        log(f"Servo test on channel {ch}: 90 deg, slow sweep 60-120, back to 90")
        log(f"  -> {Bridge.call('servo_test', ch, timeout=5)}")
