"""PCA9685 output pin test with a multimeter (DC volts, black probe on GND).

Step 1: channel fully ON  -> PWM (yellow) pin should read ~3.3 V (VCC).
Step 2: 90 deg servo pulse -> ~0.25 V (1.5 ms high every 20 ms, the meter averages it).
Step 3: off               -> 0 V.
0 V in step 1 means the chip's outputs are disabled (check OE: tie it to GND) or the
board is faulty. Unplug the servo from the channel under test for step 1.
"""

import sys

from arduino.app_utils import Bridge


def call(name, *args):
    return Bridge.call(name, *args, timeout=5)


ch = int(sys.argv[1]) if len(sys.argv) > 1 else 0
try:
    print(f"MCU: {call('hw_status')}")
    call("servos_all_off")
    input(f"Unplug the servo from channel {ch}, probe its PWM pin vs GND. Enter = full ON... ")
    print(f"  {call('pca_full_on', ch)}  -> expect ~3.3 V")
    print(f"  registers: {call('pca_dump', ch)}")
    input("Note the reading. Enter = 90 deg pulse... ")
    print(f"  {call('servo_hold', ch, 90)}  -> expect ~0.25 V; plug the servo back in, it should hold 90")
    input("Note the reading. Enter = off... ")
except KeyboardInterrupt:
    print()
finally:
    print(f"Safety: {call('servos_all_off')}")
