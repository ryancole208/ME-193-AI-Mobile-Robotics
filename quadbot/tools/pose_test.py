"""Try the sketch's poses/skills one at a time (robot in the AIR first, then on the floor).

Quadbot app running, servo battery ON. See README "Try poses" for the docker command.
Type a skill name and Enter: stand, sit, lie_down, bow, stretch.
    walk forward|backward [n]   turn left|right [n]   wave [n]   wiggle [n]
    pushup [n]   bounce [n]   nod [n]   kick [n]   shake_paw
    text <words>      scroll text on the LED matrix
    check walk forward 3        motion math only, NOTHING moves (limits / joint speed)
    gait              show gait parameters
    g <name> <value>  set one: period stride lift height sway gap bias turn_sway roll (or "g reset"); lost on reset
    j <joint> <deg>   move one joint (calibrated joint degrees, clamped), e.g. "j 1 -20"
    rltest            RL walk self-test: C policy + reference gait vs tools/rl_reference.py (nothing moves)
    rlimu [s]         print what the RL policy reads from the IMU, live for s seconds (default 10; nothing moves)
    s <deg/s>         joint speed limit (default 60)
    off               everything limp
    q                 quit (everything limp)
The first skill turns the servos on one at a time (~2 s) straight into that pose.
Pose numbers live in sketch.ino (P_STAND, P_SIT, ...): tell Claude what looks wrong.
"""

import time

from arduino.app_utils import Bridge

SKILLS = ("stand", "sit", "lie_down", "bow", "stretch")
MOTIONS = ("walk", "turn", "wave", "wiggle", "shake_paw", "pushup", "bounce", "nod", "kick")


def call(name, *args):
    return Bridge.call(name, *args, timeout=5)


def wait_skill(timeout=40):
    t0 = time.time()
    while time.time() - t0 < timeout:
        st = call("skill_state")
        if not st.startswith("running"):
            return st
        time.sleep(0.2)
    return "still running after %d s" % timeout


def main():
    print(f"MCU: {call('hw_status')}")
    print(f"Joints: {call('joints_state')}")
    print("Skills: " + ", ".join(SKILLS) + "  |  walk/turn <dir> [n]  wave/wiggle/pushup/bounce/nod/kick [n]  shake_paw  text ..  check ..  gait  g ..")
    print("        j <joint> <deg>  |  s <deg/s>  |  rltest  |  rlimu [s]  |  off  |  q")
    while True:
        line = input("> ").strip()
        cmd = line.lower().split()
        if not cmd:
            continue
        if cmd[0] == "q":
            return
        if cmd[0] == "off":
            print(call("servos_all_off"))
        elif cmd[0] in SKILLS:
            print(call("skill", cmd[0]))
            print(wait_skill())
            print(call("joints_state"))
        elif cmd[0] in MOTIONS:
            arg = cmd[1] if cmd[0] in ("walk", "turn") and len(cmd) > 1 else ""
            nums = [int(c) for c in cmd[1:] if c.isdigit()]
            print(call("run_skill", cmd[0], arg, nums[0] if nums else 1))
            print(wait_skill())
            print(call("joints_state"))
        elif cmd[0] == "text" and len(cmd) > 1:
            print(call("run_skill", "show_text", line.split(None, 1)[1], 1))
            print(wait_skill())
        elif cmd[0] == "check" and len(cmd) > 1:
            arg = cmd[2] if cmd[1] in ("walk", "turn") and len(cmd) > 2 else ""
            nums = [int(c) for c in cmd[2:] if c.isdigit()]
            print(call("motion_check", cmd[1], arg, nums[0] if nums else 1).replace(" | ", "\n  "))
        elif cmd[0] == "gait":
            print(call("gait_get"))
        elif cmd[0] == "g" and len(cmd) == 2 and cmd[1] == "reset":
            print(call("gait_set", "reset", 0.0))
        elif cmd[0] == "g" and len(cmd) == 3:
            print(call("gait_set", cmd[1], float(cmd[2])))
        elif cmd[0] == "j" and len(cmd) == 3:
            print(call("set_joint", int(cmd[1]), int(cmd[2])))
        elif cmd[0] == "rltest":
            print(call("rl_selftest"))
        elif cmd[0] == "rlimu":
            t_end = time.time() + (float(cmd[1]) if len(cmd) > 1 else 10)
            while time.time() < t_end:
                print(call("rl_imu"))
                time.sleep(0.5)
        elif cmd[0] == "s" and len(cmd) == 2:
            print(call("set_slew", int(cmd[1])))
        else:
            print("?")


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print()
    finally:
        try:
            print(f"Safety: {call('servos_all_off')}")
        except Exception as e:
            print(f"Could not turn servos off ({e!r}) - switch the battery off.")
