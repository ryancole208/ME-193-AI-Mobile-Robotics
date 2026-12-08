"""Print the MCU's IMU pitch/roll 5x per second (nothing moves). Ctrl-C to stop.

Sign check (12-07, IMU_UPSIDE_DOWN in sketch.ino): robot level -> pitch ~0, roll ~0;
nose DOWN -> pitch positive; roll RIGHT side down -> roll positive. Same docker command
as the other tools (README), with imu_watch.py.
"""

import time

from arduino.app_utils import Bridge

try:
    while True:
        print(Bridge.call("get_imu", timeout=5), flush=True)
        time.sleep(0.2)
except KeyboardInterrupt:
    pass
