"""Skill benchmark: does the LLM plan the skills each request asks for?

Sends each request straight to llama.cpp (the app must be running; NOTHING is sent
to the robot), with the same system prompt, state line, temperature and max_tokens
as the app, no memory. Each plan goes through the real validator, then is scored:

  EXACT    every requested skill is there (in order, with the asked numbers), nothing else
  EXTRA    every requested skill is there, plus extra actions (the robot's "attitude")
  MISSED   a requested skill (or its number/direction/text) is missing
  REJECT   the validator rejected the plan (no motion on the robot)

followed = EXACT + EXTRA. Requests with no required skills (e.g. "celebrate") only
need a valid, non-empty plan.

usage: python3 tests/bench_skills.py [PROMPTS_PY] [RUNS] [FILTER]
  PROMPTS_PY  prompt file to test (default python/prompts.py); lets you compare a
              changed prompt without restarting the app
  RUNS        repeats of the whole list (default 1); the model samples (temp 0.2),
              so 3+ runs give a fairer picture
  FILTER      only requests containing this text
"""
import importlib.util
import json
import sys
import time
import urllib.request
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent / "python"))
import config  # noqa: E402
import skills  # noqa: E402

URL = "http://127.0.0.1:9999/v1/chat/completions"

# (request, required actions in order). Each required action is (skill, {arg: value});
# only the listed args are checked; show_text text is matched case-insensitively.
REQUESTS = [
    # basic skills (12-03)
    ("stand up", [("stand", {})]),
    ("sit down", [("sit", {})]),
    ("lie down", [("lie_down", {})]),
    ("bow", [("bow", {})]),
    ("do a stretch", [("stretch", {})]),
    ("walk forward 4 steps", [("walk", {"direction": "forward", "steps": 4})]),
    ("walk backward 2 steps", [("walk", {"direction": "backward", "steps": 2})]),
    ("turn left 3 steps", [("turn", {"direction": "left", "steps": 3})]),
    ("turn right", [("turn", {"direction": "right"})]),
    ("wave", [("wave", {})]),
    ("wiggle 3 times", [("wiggle", {"times": 3})]),
    ("show HELLO on your screen", [("show_text", {"text": "HELLO"})]),
    # 12-05 motions
    ("do 2 push-ups", [("pushup", {"times": 2})]),
    ("bounce three times", [("bounce", {"times": 3})]),
    ("nod yes", [("nod", {})]),
    ("kick the ball", [("kick", {})]),
    ("shake my hand", [("shake_paw", {})]),
    # multi-part / demo
    ("give me a high five, then do 2 push-ups", [("shake_paw", {}), ("pushup", {"times": 2})]),
    ("wave hello and show HI on your screen", [("wave", {}), ("show_text", {"text": "HI"})]),
    ("wiggle twice, then sit down", [("wiggle", {"times": 2}), ("sit", {})]),
    ("walk forward 3 steps then turn left", [("walk", {"direction": "forward", "steps": 3}), ("turn", {"direction": "left"})]),
    ("you did great, celebrate!", []),
]

STATE = dict(posture="standing", battery_v=None, battery_ok=True, pitch=0, roll=0, upright=True)


def load_prompts(path):
    spec = importlib.util.spec_from_file_location("bench_prompts", path)
    mod = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(mod)
    return mod


def matches(action, skill, args):
    if action["skill"] != skill:
        return False
    for k, v in args.items():
        got = action.get(k)
        if k == "text":
            if not isinstance(got, str) or v.lower() not in got.lower():
                return False
        elif got != v:
            return False
    return True


def score(actions, required):
    """EXACT / EXTRA / MISSED, plus the indexes of the actions that matched."""
    used, i = [], 0
    for skill, args in required:                     # in-order subsequence match
        while i < len(actions) and not matches(actions[i], skill, args):
            i += 1
        if i == len(actions):
            return "MISSED", used
        used.append(i)
        i += 1
    if not required:
        return ("EXTRA" if actions else "MISSED"), used
    return ("EXACT" if len(actions) == len(required) else "EXTRA"), used


def ask(P, request):
    state = P.state_string(STATE["posture"], STATE["battery_v"], STATE["battery_ok"],
                           STATE["pitch"], STATE["roll"], STATE["upright"])
    msgs = [{"role": "system", "content": P.SYSTEM_PROMPT},
            {"role": "user", "content": P.build_user_message(state, request)}]
    body = json.dumps({"model": config.LLM_MODEL.split(":", 1)[-1],   # "llamacpp:X" -> "X"
                       "messages": msgs, "temperature": config.LLM_TEMPERATURE,
                       "max_tokens": config.LLM_MAX_TOKENS}).encode()
    req = urllib.request.Request(URL, body, {"Content-Type": "application/json"})
    r = json.load(urllib.request.urlopen(req, timeout=600))
    return r["choices"][0]["message"]["content"].strip()


def main():
    path = sys.argv[1] if len(sys.argv) > 1 else str(HERE.parent / "python" / "prompts.py")
    runs = int(sys.argv[2]) if len(sys.argv) > 2 else 1
    flt = sys.argv[3].lower() if len(sys.argv) > 3 else ""
    P = load_prompts(path)
    reqs = [r for r in REQUESTS if flt in r[0].lower()]
    counts = {"EXACT": 0, "EXTRA": 0, "MISSED": 0, "REJECT": 0}
    times = []
    print(f"prompt: {path}  runs: {runs}  requests: {len(reqs)}", flush=True)
    for run in range(1, runs + 1):
        for request, required in reqs:
            t = time.time()
            raw = ask(P, request)
            dt = time.time() - t
            times.append(dt)
            try:
                actions, reply, _ = skills.validate_plan(skills.parse_plan(raw), STATE)
                verdict, used = score(actions, required)
                plan = ", ".join(skills.describe(a) + ("" if k in used or not required else " (+)")
                                 for k, a in enumerate(actions)) or "(no actions)"
                detail = f"{plan}  | {reply}"
            except skills.PlanError as e:
                verdict, detail = "REJECT", f"{e}  raw={raw[:160]!r}"
            counts[verdict] += 1
            print(f"[{run}] {dt:5.1f}s {verdict:6} {request!r}: {detail}", flush=True)
    n = sum(counts.values())
    followed = counts["EXACT"] + counts["EXTRA"]
    print(f"\nSUMMARY  {n} plans: followed {followed}/{n} ({100 * followed / n:.0f}%)  "
          f"exact {counts['EXACT']}  extra {counts['EXTRA']}  missed {counts['MISSED']}  "
          f"rejected {counts['REJECT']}")
    later = sorted(times[1:]) or times
    print(f"time per plan: median {later[len(later) // 2]:.1f}s (first call {times[0]:.1f}s incl. load/uncached prompt)")


if __name__ == "__main__":
    main()
