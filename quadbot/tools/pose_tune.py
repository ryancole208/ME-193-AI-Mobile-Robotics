"""Tune the sit / lie_down poses by hand with + / - (like calibrate.py), then save them.

Robot in the AIR (feet off the ground), servo battery ON, quadbot app running.
Needs the whole app folder (reads the CAL table from the sketch, saves to tools/):

  docker run --rm -it -v /var/run/arduino-router.sock:/var/run/arduino-router.sock \
    -v ~/ArduinoApps/quadbot:/q --entrypoint python \
    ghcr.io/arduino/app-bricks/python-apps-base:0.12.0 /q/tools/pose_tune.py   # add sit or lie_down to do only that one

A pose is 4 numbers in JOINT degrees: front hip, front knee, rear hip, rear knee
(+ = toward the front; hip 0 = leg straight down, knee 0 = lower leg straight).
Left and right legs of a pair move together; the CAL offset/direction of each servo
does the mirroring, so the numbers saved here go straight into P_SIT / P_LIE.

The CAL min/max limits are NOT applied here (RQD2 12-07: the old limits were for the
old legs). Only the servo's own 0-180 deg range is checked. When the poses go into the
sketch, Claude widens the CAL limits just enough that the skill can reach them.

Per pose: the tool first runs the existing skill (smooth, slew limited) so the robot
starts from the current pose, then asks for each of the 4 values in turn.
Movement keys (type, then Enter):
    +  / -      1 deg            ++ / --   5 deg
    =N          go to joint angle N (limited to 15 deg per jump)
    ok          accept this value, go to the next one
    q           quit (everything limp; poses already accepted are saved)
Saved to tools/poses.json; the C lines to paste are printed at the end.
"""

import json
import os
import re
import sys
import time

from arduino.app_utils import Bridge

HERE = os.path.dirname(os.path.abspath(__file__))
SKETCH = os.path.join(HERE, "..", "sketch")
SAVE = os.path.join(HERE, "poses.json")

CHANNEL = [14, 15, 0, 1, 12, 13, 2, 3]   # joint index -> PCA9685 channel (JOINT_CH in sketch, 12-07)
MAX_JUMP = 15                            # deg per =N, so a typo can't swing a leg across the frame
SERVO_MIN, SERVO_MAX = 0, 180

POSES = {"sit": "P_SIT", "lie_down": "P_LIE"}          # skill name -> C constant
# The 4 pose values and the two joints (left, right) each one drives.
VALUES = [
    ("front hip",  (0, 2), "hip"),
    ("front knee", (1, 3), "knee"),
    ("rear hip",   (4, 6), "hip"),
    ("rear knee",  (5, 7), "knee"),
]


class Quit(Exception):
    pass


def call(name, *args):
    return Bridge.call(name, *args, timeout=5)


# ---- read the sketch (so the tool uses exactly what the robot runs) ----

def legs_file():
    """legs_prototypeN.h picked by '#define LEGS N' in sketch.ino."""
    with open(os.path.join(SKETCH, "sketch.ino")) as f:
        m = re.search(r"^#define\s+LEGS\s+(\d+)", f.read(), re.M)
    if not m:
        sys.exit("No '#define LEGS N' in sketch.ino")
    return os.path.join(SKETCH, f"legs_prototype{m.group(1)}.h")


def read_sketch():
    """Returns (cal, poses): cal = 8 x (offset, dir, min, max); poses = {skill: [4 ints]}."""
    path = legs_file()
    with open(path) as f:
        text = f.read()
    block = re.search(r"JointCal\s+CAL\[N_JOINTS\]\s*=\s*\{(.*?)\n\};", text, re.S)
    if not block:
        sys.exit(f"CAL[] not found in {path}")
    cal = [tuple(int(x) for x in row) for row in
           re.findall(r"^\s*\{\s*(-?\d+),\s*([+-]?\d+),\s*(-?\d+),\s*(-?\d+)\s*\}", block.group(1), re.M)]
    if len(cal) != 8:
        sys.exit(f"Expected 8 CAL rows in {path}, found {len(cal)}")
    poses = {}
    for skill, const in POSES.items():
        m = re.search(r"^const Pose " + const + r"\s*=\s*\{([^}]*)\}", text, re.M)
        if not m:
            sys.exit(f"{const} not found in {path}")
        poses[skill] = [int(x) for x in m.group(1).split(",")]
    print(f"Read {os.path.basename(path)}: CAL + {', '.join(POSES.values())}")
    return cal, poses


# ---- servo moves ----

def to_servo(cal, j, joint_deg):
    offset, direction = cal[j][0], cal[j][1]
    return 90 + offset + direction * joint_deg


def hold_pair(cal, joints, joint_deg):
    """Both joints of a pair to joint_deg (each through its own offset/direction)."""
    for j in joints:
        call("servo_hold", CHANNEL[j], int(round(to_servo(cal, j, joint_deg))))


def wait_skill(timeout=40):
    t0 = time.time()
    while time.time() - t0 < timeout:
        st = call("skill_state")
        if not st.startswith("running"):
            return st
        time.sleep(0.2)
    return f"still running after {timeout} s"


def jog_pair(cal, label, joints, start):
    """Nudge one pose value (both joints of the pair) until 'ok'. Returns the value."""
    v = start
    hold_pair(cal, joints, v)
    while True:
        servos = "/".join(str(to_servo(cal, j, v)) for j in joints)
        cmd = input(f"  {label:10s} [now {v:+d}, servos {servos}] (+ - ++ -- =N ok q): ").strip().lower()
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
        bad = [j for j in joints if not SERVO_MIN <= to_servo(cal, j, new) <= SERVO_MAX]
        if bad:
            print(f"  joint {bad} servo would leave 0-180 deg at {new:+d} - not moving")
            continue
        v = new
        hold_pair(cal, joints, v)


def tune(cal, skill, start):
    print(f"\n=== {skill} (now {{{', '.join(str(x) for x in start)}}}) ===")
    print(f"  going to the current {skill} pose: {call('skill', skill)}")
    print(f"  {wait_skill()}")
    while True:
        vals = [jog_pair(cal, label, joints, start[i]) for i, (label, joints, _) in enumerate(VALUES)]
        ans = input(f"  {skill} = {{{', '.join(str(x) for x in vals)}}}. Save (y), redo (r), skip (n)? ").strip().lower()
        if ans == "y":
            return vals
        if ans == "n":
            return None
        start = vals   # redo from where you are


# ---- save / print ----

def load():
    try:
        with open(SAVE) as f:
            return json.load(f)
    except (FileNotFoundError, ValueError):
        return {}


def save(poses):
    with open(SAVE, "w") as f:
        json.dump(poses, f, indent=2)


def print_result(cal, saved):
    if not saved:
        print("\nNothing saved.")
        return
    print(f"\nSaved in tools/poses.json. Tell Claude to put these into the sketch:")
    for skill, vals in saved.items():
        print(f"  const Pose {POSES[skill]} = {{{', '.join(f'{x:3d}' for x in vals)}}};")
    # which CAL limits the sketch will clamp (they need widening, see docstring)
    for skill, vals in saved.items():
        for i, (label, joints, _) in enumerate(VALUES):
            for j in joints:
                lo, hi = cal[j][2], cal[j][3]
                if not lo <= vals[i] <= hi:
                    print(f"  note: {skill} {label} {vals[i]:+d} is outside CAL[{j}] {lo}..{hi} (needs widening)")


def main():
    cal, current = read_sketch()
    status = call("hw_status")
    print(f"MCU: {status}")
    if "PCA9685 ok" not in status:
        print("PCA9685 not found - check wiring. Stopping.")
        return
    only = [a for a in sys.argv[1:] if a in POSES]
    todo = only or list(POSES)
    input("Robot in the AIR, servo battery ON? Press Enter to start... ")
    saved = load()
    try:
        for skill in todo:
            vals = tune(cal, skill, current[skill])
            if vals is not None:
                saved[skill] = vals
                save(saved)
                print(f"  saved {skill}: {vals}")
    finally:
        print_result(cal, {k: v for k, v in saved.items() if k in todo})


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
