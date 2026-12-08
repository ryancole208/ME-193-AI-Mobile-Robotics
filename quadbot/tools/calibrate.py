"""Joint calibration: find offset, direction and min/max for each of the 8 joints.

Robot in the AIR (feet off the ground), servo battery ON, quadbot app running.
See README "Calibrate joints" for the docker command (needs -it for typing).

Joint angle convention (used everywhere from now on):
    servo_deg = 90 + offset + direction * joint_deg
    joint_deg = 0  -> neutral: hip = leg straight down, knee = lower leg 90 deg to upper leg
    joint_deg > 0  -> hip: leg swings toward the FRONT of the robot
                      knee: lower leg (foot) swings toward the FRONT of the robot
    min/max are joint_deg limits, set where the leg is just short of hitting anything.

For each joint the tool asks you to:
  1. NEUTRAL: nudge the servo until the leg is exactly at neutral -> offset
  2. DIRECTION: it moves +10 deg; you say if the leg went toward the front -> direction
  3. LIMITS: nudge toward the front until just before it hits/binds -> max,
             then toward the back -> min
The servo goes limp after each joint. Results are saved to tools/calibration.json
(re-running skips joints already saved unless you choose to redo them) and printed
as a C++ table for sketch.ino.

QUICK MODE (`calibrate.py quick`, the default plan since Session 3a): offset 0 for every
joint (horns were fitted at 90 deg - close enough for a creep gait), default limits
(hips +-45, knees +-60), and only the DIRECTION is asked: each joint moves +15 deg and
you answer y/n. Tighten a limit or measure an offset later only where needed.

OFFSET MODE (`calibrate.py offset`, added 12-03): measures only the neutral offset of
each joint (nudge until hip = leg straight down, knee = lower leg straight). Keeps the
saved direction and limits. Use after refitting a horn (one spline tooth ~ 18 deg).
Add JOINT numbers (0-7, not PCA channels) to do only those, e.g. `calibrate.py offset 4`
(rear-left hip, PCA channel 12). calibration.json is keyed by joint number.

Movement keys (type, then Enter):
    +  / -      1 deg            ++ / --   5 deg
    =N          go to joint angle N (limited to 15 deg per jump)
    ok          accept this position
    q           quit (everything limp, progress so far is saved)
"""

import json
import os
import sys

from arduino.app_utils import Bridge

JOINTS = [  # joint index 0-7 (same order as CAL[] in the sketch)
    "front-left hip", "front-left knee", "front-right hip", "front-right knee",
    "rear-left hip", "rear-left knee", "rear-right hip", "rear-right knee",
]
CHANNEL = [14, 15, 0, 1, 12, 13, 2, 3]   # joint index -> PCA9685 channel (JOINT_CH in sketch, 12-07)
NEUTRAL_HINT = {
    "hip": "leg pointing straight DOWN",
    "knee": "lower leg STRAIGHT, in line with the upper leg",   # knee 0 = straight (Session 3a)
}
SAVE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "calibration.json")
MAX_JUMP = 15          # deg per command, so a typo can't swing a leg across the frame
SERVO_MIN, SERVO_MAX = 0, 180


class Quit(Exception):
    pass


def call(name, *args):
    return Bridge.call(name, *args, timeout=5)


def hold(ch, servo_deg):
    """Command one servo; returns the (clamped) angle actually sent."""
    servo_deg = max(SERVO_MIN, min(SERVO_MAX, int(round(servo_deg))))
    call("servo_hold", ch, servo_deg)
    return servo_deg


def jog(ch, start, prompt, to_servo):
    """Let the user nudge a value with + / - / =N until 'ok'. Returns the value.

    `start` and the returned value are in the units shown to the user;
    `to_servo(v)` converts that to the servo angle to command.
    """
    v = start
    hold(ch, to_servo(v))
    while True:
        cmd = input(f"  {prompt} [now {v:+d}] (+ - ++ -- =N ok q): ").strip().lower()
        new = v
        if cmd == "ok":
            return v
        if cmd == "q":
            raise Quit()
        if cmd in ("+", "-", "++", "--"):
            step = 5 if len(cmd) == 2 else 1
            new = v + (step if cmd[0] == "+" else -step)
        elif cmd.startswith("="):
            try:
                new = int(cmd[1:])
            except ValueError:
                print("  ? =N needs a whole number, e.g. =20")
                continue
            if abs(new - v) > MAX_JUMP:
                new = v + (MAX_JUMP if new > v else -MAX_JUMP)
                print(f"  (limited to {MAX_JUMP} deg per jump)")
        else:
            print("  ? use + - ++ -- =N ok q")
            continue
        s = to_servo(new)
        if not SERVO_MIN <= s <= SERVO_MAX:
            print(f"  servo would be at {s} deg - outside 0-180, not moving")
            continue
        v = new
        hold(ch, s)


def calibrate_joint(ch, name):
    kind = name.split()[-1]
    print(f"\n=== Channel {ch}: {name} ===")

    # 1. neutral -> offset (shown as servo offset from 90)
    offset = jog(ch, 0, f"NEUTRAL: nudge until {NEUTRAL_HINT[kind]}. Offset",
                 lambda o: 90 + o)

    # 2. direction: move +10 servo deg from neutral and ask
    hold(ch, 90 + offset + 10)
    while True:
        ans = input("  DIRECTION: servo moved +10 deg. Did the "
                    f"{'leg' if kind == 'hip' else 'foot'} swing toward the FRONT? (y/n/q): ").strip().lower()
        if ans in ("y", "n"):
            break
        if ans == "q":
            raise Quit()
    direction = 1 if ans == "y" else -1
    to_servo = lambda j: 90 + offset + direction * j
    hold(ch, to_servo(0))

    # 3. limits in joint degrees (front = positive)
    print("  LIMITS: move until the leg is just short of touching the body/other parts or binding.")
    jmax = jog(ch, 0, "FRONT limit (joint deg, positive)", to_servo)
    hold(ch, to_servo(0))
    jmin = jog(ch, 0, "BACK limit (joint deg, negative)", to_servo)
    hold(ch, to_servo(0))
    if jmin > jmax:
        jmin, jmax = jmax, jmin

    print(f"  {call('servo_off', ch)}")
    return {"channel": ch, "joint": name, "offset_deg": offset, "direction": direction,
            "min_deg": jmin, "max_deg": jmax}


DEFAULT_LIMITS = {"hip": (-45, 45), "knee": (-60, 60)}   # joint deg, quick mode


def quick_joint(ch, name):
    """Quick mode: offset 0, default limits, ask only the direction."""
    kind = name.split()[-1]
    part = "leg" if kind == "hip" else "foot"
    print(f"\n=== Channel {ch}: {name} ===")
    while True:
        hold(ch, 90)
        input("  At 90 deg. Watch the joint, press Enter to move it +15 deg... ")
        hold(ch, 105)
        ans = input(f"  Did the {part} swing toward the FRONT? (y/n, r = repeat, q = quit): ").strip().lower()
        hold(ch, 90)
        if ans in ("y", "n"):
            break
        if ans == "q":
            raise Quit()
    print(f"  {call('servo_off', ch)}")
    jmin, jmax = DEFAULT_LIMITS[kind]
    return {"channel": ch, "joint": name, "offset_deg": 0, "direction": 1 if ans == "y" else -1,
            "min_deg": jmin, "max_deg": jmax}


def offset_joint(ch, name, old):
    """Offset mode: measure only the neutral offset, keep direction and limits."""
    kind = name.split()[-1]
    print(f"\n=== Channel {ch}: {name} (saved offset {old['offset_deg']:+d}) ===")
    offset = jog(ch, old["offset_deg"], f"NEUTRAL: nudge until {NEUTRAL_HINT[kind]}. Offset",
                 lambda o: 90 + o)
    print(f"  {call('servo_off', ch)}")
    return dict(old, channel=ch, offset_deg=offset)


def load():
    try:
        with open(SAVE) as f:
            return {int(k): v for k, v in json.load(f).items()}
    except (FileNotFoundError, ValueError):
        return {}


def save(cal):
    with open(SAVE, "w") as f:
        json.dump({str(k): v for k, v in sorted(cal.items())}, f, indent=2)


def print_table(cal):
    print("\n// Paste into sketch.ino CAL[] (offset, direction, min, max), joint order 0-7:")
    for j, name in enumerate(JOINTS):
        c = cal.get(j)
        if c:
            print(f"  {{{c['offset_deg']:4d}, {c['direction']:+d}, {c['min_deg']:4d}, {c['max_deg']:4d}}},  // {j} {name} (ch {CHANNEL[j]})")
        else:
            print(f"  // {j} {name}: NOT CALIBRATED")


def main():
    status = call("hw_status")
    print(f"MCU: {status}")
    if "PCA9685 ok" not in status:
        print("PCA9685 not found - check wiring. Stopping.")
        return
    call("servos_all_off")
    cal = load()
    if cal:
        print(f"Already saved: joints {sorted(cal)}")
    args = sys.argv[1:]
    quick = "quick" in args
    offset_mode = "offset" in args
    only = [int(a) for a in args if a.isdigit()]   # optional: calibrate only these joints (0-7)
    if offset_mode:
        print("OFFSET mode: neutral offset only, direction and limits kept.")
    else:
        print("QUICK mode: direction only, offset 0, default limits." if quick else "FULL mode.")
    input("Robot in the air, servo battery ON? Press Enter to start... ")

    for j, name in enumerate(JOINTS):          # cal is keyed by joint index j
        if only and j not in only:
            continue
        ch = CHANNEL[j]                         # the PCA channel that joint is plugged into
        if offset_mode:
            if j not in cal:
                print(f"\n{name} (joint {j}): no saved direction - run quick mode first. Skipped.")
                continue
            cal[j] = offset_joint(ch, name, cal[j])
            save(cal)
            print(f"  saved: {cal[j]}")
            continue
        if j in cal and not only:
            if input(f"\n{name} (joint {j}) already saved {cal[j]}. Redo? (y/N): ").strip().lower() != "y":
                continue
        cal[j] = quick_joint(ch, name) if quick else calibrate_joint(ch, name)
        save(cal)
        print(f"  saved: {cal[j]}")

    print_table(cal)


if __name__ == "__main__":
    try:
        main()
    except (KeyboardInterrupt, Quit):
        print("\nStopped.")
    finally:
        try:
            print(f"Safety: {call('servos_all_off')}")
        except Exception as e:  # MCU unreachable: servos keep their last command
            print(f"Could not turn servos off ({e!r}) - switch the battery off.")
        try:
            print_table(load())
        except Exception:
            pass
