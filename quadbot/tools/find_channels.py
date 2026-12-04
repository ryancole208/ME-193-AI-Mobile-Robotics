"""Find which PCA9685 channels drive a working servo.

Sweeps channels 0-15 one at a time (90 -> 60 -> 120 -> 90 deg, ~5 s), turns each
off afterwards, and asks whether a servo moved. Prints a summary at the end.
Needs the quadbot app running and the servo battery on. Same docker command as
mount_servos.py (README "Mount servos"), with find_channels.py instead.
"""

import time

from arduino.app_utils import Bridge


def call(name, *args):
    return Bridge.call(name, *args, timeout=5)


def sweep(ch):
    print(f"  {call('servo_test', ch)}")
    t0 = time.time()
    while call("servo_busy") == "yes" and time.time() - t0 < 15:
        time.sleep(0.2)
    print(f"  {call('servo_off', ch)}")


def main():
    status = call("hw_status")
    print(f"MCU: {status}")
    if "PCA9685 ok" not in status:
        print("PCA9685 not found - check the I2C wires. Stopping.")
        return
    call("servos_all_off")

    moved = []
    for ch in range(16):
        ans = input(f"\nChannel {ch}: Enter = sweep, s = skip, q = quit: ").strip().lower()
        if ans == "q":
            break
        if ans == "s":
            continue
        while True:
            sweep(ch)
            ans = input("  Did a servo move? y / n / r = sweep again: ").strip().lower()
            if ans != "r":
                break
        if ans == "y":
            moved.append(ch)

    print(f"\nServos moved on channels: {moved if moved else 'none'}")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nInterrupted.")
    finally:
        try:
            print(f"Safety: {call('servos_all_off')}")
        except Exception as e:
            print(f"Could not turn servos off ({e!r}) - switch the battery off.")
