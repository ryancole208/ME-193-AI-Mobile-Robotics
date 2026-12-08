"""Pure-Python reference for the RL walk (no PyTorch, no numpy): what the sketch must compute.

Source of truth: policy/walk_task.py (mjlab task "Quad-Walk") + policy/model_999.pt (rsl_rl actor).
Used by tools/export_policy.py to write sketch/policy_weights.h and its self-test vectors.

The policy is a RESIDUAL on the sim's "firmware gait" (walk_task.firmware_gait):
    joint_deg[j] = gait_deg[j](t) + SIGN[j] * degrees(ACTION_SCALE * action[j])
(walk_task: sim target = sim(gait) + scale * action, and joint_deg = OFFSET + SIGN * sim_deg, so the
OFFSET cancels and only SIGN is left.) Joint order here = sketch joint index 0-7 = lr.JOINTS:
fl_hip, fl_knee, fr_hip, fr_knee, rl_hip, rl_knee, rr_hip, rr_knee.

Observation (20, walk_task actor_terms, in this order):
    0-2   base_ang_vel      gyro, rad/s, sim trunk frame (x = robot LEFT, y = robot BACK, z = UP)
    3-5   projected_gravity unit gravity direction, same frame (level: 0, 0, -1)
    6-13  last_action       the policy's previous raw output, in ACTION order (below)
    14-15 gait_clock        sin, cos of 2*pi*t / GAIT_PERIOD
    16-19 desired_swing     1 while that foot should be in the air, FEET order fl, fr, rl, rr
ACTION order = mjlab's joint order in robot.xml (verified in mjlab 1.6.1 find_joints_by_actuator_names):
    rr_hip, rr_knee, fr_hip, fr_knee, rl_hip, rl_knee, fl_hip, fl_knee
Network: x = (obs - mean) / (std + 0.01) (rsl_rl EmpiricalNormalization, eps 1e-2);
         Linear 20->128, ELU, Linear 128->128, ELU, Linear 128->8 (deterministic = mean of the Gaussian).
"""
import math

# ---- walk_task.py constants (copied verbatim; do not tune here) ----
FW = dict(period=2.7, stride=39.5, lift=9.9, height=125.2, sway=9.9, gap=0.30, bias=9.9)
ACTION_SCALE = 0.15
GAIT_PERIOD = FW["period"]
SWING_FRAC = (1 - FW["gap"]) / 4
L_UPPER, L_LOWER = 67.2, 67.8
SIGN = [1, -1, -1, 1, 1, -1, -1, 1]                     # fl_hip, fl_knee, fr_hip, fr_knee, rl_hip, rl_knee, rr_hip, rr_knee
CAL_MIN = [-45, -65, -45, -65, -50, -60, -50, -60]      # walk_task _CAL_MIN (clamp of the reference gait only)
CAL_MAX = [50, 60, 50, 60, 45, 75, 45, 75]
SWING_QUARTER = (1, 3, 0, 2)                            # legs FL, FR, RL, RR
FEET_SWING_START = [(q + FW["gap"]) / 4 for q in SWING_QUARTER]   # FEET order fl, fr, rl, rr = same legs
ACTION_TO_JOINT = [6, 7, 2, 3, 4, 5, 0, 1]              # action k drives sketch joint ACTION_TO_JOINT[k]
NORM_EPS = 1e-2


def _smooth(x):
    x = min(max(x, 0.0), 1.0)
    return x * x * (3 - 2 * x)


def _rem1(x):
    """torch.remainder(x, 1.0): result in [0, 1)."""
    return x - math.floor(x)


def firmware_gait(t):
    """walk_task.firmware_gait for one t (s) -> 8 joint degrees (sketch joint order), after the CAL clamp."""
    P, g = FW["period"], FW["gap"]
    a = _smooth(t / (P * 0.5))
    ph = _rem1(t / P)
    sw = (1 - g) / 4
    q = math.floor(ph * 4)
    w = ph * 4 - q
    sway_now = FW["sway"] if q % 2 == 1 else -FW["sway"]
    sway = a * (-sway_now + 2 * sway_now * _smooth(w / g))
    out = []
    for leg in range(4):
        s = a * FW["stride"]
        u = _rem1(ph - (SWING_QUARTER[leg] + g) / 4)
        swing = u < sw
        k_sw, k_st = u / sw, (u - sw) / (1 - sw)
        x = (-s / 2 + s * (0.5 - 0.5 * math.cos(math.pi * k_sw))) if swing else (s / 2 - s * k_st)
        lift = a * FW["lift"] * math.sin(math.pi * k_sw) if swing else 0.0
        fx, fy = x + sway + FW["bias"], FW["height"] - lift
        d = min(max(math.hypot(fx, fy), abs(L_UPPER - L_LOWER) + 1.0), L_UPPER + L_LOWER - 0.01)
        phi = math.atan2(fx, fy)
        alpha = math.acos(min(max((L_UPPER**2 + d * d - L_LOWER**2) / (2 * L_UPPER * d), -1), 1))
        bend = math.pi - math.acos(min(max((L_UPPER**2 + L_LOWER**2 - d * d) / (2 * L_UPPER * L_LOWER), -1), 1))
        front = leg < 2
        out += [math.degrees(phi + alpha if front else phi - alpha), math.degrees(-bend if front else bend)]
    return [min(max(v, CAL_MIN[i]), CAL_MAX[i]) for i, v in enumerate(out)]


def clock_and_swing(t):
    """Observation entries 14-19 at time t."""
    ph = 2 * math.pi * t / GAIT_PERIOD
    cyc = _rem1(t / GAIT_PERIOD)
    swing = [1.0 if _rem1(cyc - s) < SWING_FRAC else 0.0 for s in FEET_SWING_START]
    return [math.sin(ph), math.cos(ph)] + swing


def load_policy(path):
    """{'mean','std','W0','b0','W1','b1','W2','b2'} as nested lists (W[out][in])."""
    import os, sys
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import read_checkpoint
    ck = read_checkpoint.load(path)

    def mat(key):
        (rows, cols), v = ck[key]
        return [v[r * cols:(r + 1) * cols] for r in range(rows)]

    p = "actor_state_dict."
    return {
        "mean": ck[p + "obs_normalizer._mean"][1], "std": ck[p + "obs_normalizer._std"][1],
        "W0": mat(p + "mlp.0.weight"), "b0": ck[p + "mlp.0.bias"][1],
        "W1": mat(p + "mlp.2.weight"), "b1": ck[p + "mlp.2.bias"][1],
        "W2": mat(p + "mlp.4.weight"), "b2": ck[p + "mlp.4.bias"][1],
    }


def _elu(x):
    return x if x > 0 else math.exp(x) - 1


def policy(pol, obs):
    """Raw action (8, ACTION order) for one observation (20)."""
    x = [(o - m) / (s + NORM_EPS) for o, m, s in zip(obs, pol["mean"], pol["std"])]
    h = [_elu(sum(w * v for w, v in zip(row, x)) + b) for row, b in zip(pol["W0"], pol["b0"])]
    h = [_elu(sum(w * v for w, v in zip(row, h)) + b) for row, b in zip(pol["W1"], pol["b1"])]
    return [sum(w * v for w, v in zip(row, h)) + b for row, b in zip(pol["W2"], pol["b2"])]


def targets(t, action):
    """Joint degrees (sketch order) = reference gait + residual, before the robot's own CAL clamp."""
    j = firmware_gait(t)
    for k, a in enumerate(action):
        i = ACTION_TO_JOINT[k]
        j[i] += SIGN[i] * math.degrees(ACTION_SCALE * a)
    return j


if __name__ == "__main__":
    import sys
    pol = load_policy(sys.argv[1] if len(sys.argv) > 1 else "policy/model_999.pt")
    # Open-loop rollout with a perfectly level, still IMU: what the policy does with no disturbance.
    last = [0.0] * 8
    vmax = [0.0] * 8
    prev = firmware_gait(0)
    lo, hi = prev[:], prev[:]
    for k in range(int(3 * GAIT_PERIOD * 50) + 1):
        t = k / 50
        obs = [0, 0, 0, 0, 0, -1] + last + clock_and_swing(t)
        last = policy(pol, obs)
        j = targets(t, last)
        for i in range(8):
            vmax[i] = max(vmax[i], abs(j[i] - prev[i]) * 50)
            lo[i], hi[i] = min(lo[i], j[i]), max(hi[i], j[i])
        prev = j
        if k % 25 == 0:
            print(f"t={t:5.2f} action={' '.join(f'{a:+.2f}' for a in last)}")
    for i in range(8):
        print(f"joint {i}: {lo[i]:6.1f} .. {hi[i]:6.1f} deg, peak {vmax[i]:5.0f} deg/s")
