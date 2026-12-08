"""Servo mounting helper: test each servo, then hold it at 90 deg while you fit the horn.

For each joint 0-7 in turn (driven on its PCA channel, see CHANNEL):
  1. slow sweep 90 -> 60 -> 120 -> 90 deg (shows the servo works),
  2. hold 90 deg - attach the horn now,
  3. press Enter -> that servo goes limp, next joint starts.

Needs the quadbot sketch running on the MCU (start the quadbot app first) and the
servo battery switched on. Runs in the App Lab Python image so it can use Bridge;
see README "Mount servos" for the docker command. Ctrl-C or 'q' turns every servo off.

Optional JOINT numbers (0-7, not PCA channels) do only those, e.g. `mount_servos.py 4` =
rear-left hip only (PCA channel 12).
"""

import sys
import time

from arduino.app_utils import Bridge

JOINTS = [  # joint index 0-7 (same order as CAL[] in the sketch)
    "front-left hip", "front-left knee", "front-right hip", "front-right knee",
    "rear-left hip", "rear-left knee", "rear-right hip", "rear-right knee",
]
CHANNEL = [14, 15, 0, 1, 12, 13, 2, 3]   # joint index -> PCA9685 channel (JOINT_CH in sketch, 12-07)
HORN_HINT = {
    "hip": "leg pointing straight DOWN",
    "knee": "lower leg STRAIGHT, in line with the upper leg",   # knee 0 = straight (Session 3a)
}


def call(name, *args):
    return Bridge.call(name, *args, timeout=5)


def sweep(ch):
    """Start the sweep and wait until the servo is back at 90 deg (holding)."""
    print(f"  {call('servo_test', ch)}")
    t0 = time.time()
    while call("servo_busy") == "yes":
        if time.time() - t0 > 15:          # sweep takes ~5 s at 30 deg/s
            print("  sweep did not finish - check the MCU monitor")
            break
        time.sleep(0.2)


def main():
    status = call("hw_status")
    print(f"MCU: {status}")
    if "PCA9685 ok" not in status:
        print("PCA9685 not found on I2C (0x40) - check SDA/SCL/3.3V/GND. Stopping.")
        return
    call("servos_all_off")
    only = [int(a) for a in sys.argv[1:] if a.isdigit()]   # optional: only these joints (0-7)
    input(f"Switch the servo battery ON, then press Enter to start with joint {only[0] if only else 0}... ")

    for j, joint in enumerate(JOINTS):
        if only and j not in only:
            continue
        ch = CHANNEL[j]
        hint = HORN_HINT[joint.split()[-1]]
        print(f"\n=== Joint {j}: {joint} (PCA channel {ch}) ===")
        while True:
            sweep(ch)
            ans = input(f"  Holding 90 deg. Attach horn ({hint}).\n"
                        "  Enter = done, next servo | r = redo sweep | q = quit: ").strip().lower()
            if ans == "r":
                continue
            print(f"  {call('servo_off', ch)}")
            if ans == "q":
                return
            break

    print("\nDone. Everything is limp.")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nInterrupted.")
    finally:
        try:
            print(f"Safety: {call('servos_all_off')}")
        except Exception as e:  # MCU unreachable: servos keep their last command
            print(f"Could not turn servos off ({e!r}) - switch the battery off.")
