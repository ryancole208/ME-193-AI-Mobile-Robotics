"""Run the demo sequence against llama.cpp directly, emulating the llm brick's
windowed memory (system + last K messages + new user msg).
usage (app must be running): python3 tests/bench.py python/prompts.py K [TEMP]
  K = brick-style memory window (messages), or -1 for compact memory (what the app uses)."""
import json, sys, time, urllib.request, importlib.util
from pathlib import Path; sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "python"))
spec = importlib.util.spec_from_file_location("p", sys.argv[1]); P = importlib.util.module_from_spec(spec); spec.loader.exec_module(P)
import skills
K = int(sys.argv[2]); TEMP = float(sys.argv[3]) if len(sys.argv) > 3 else 0.2
OK = dict(posture="standing", battery_v=5.1, battery_ok=True, pitch=2, roll=-1, upright=True)
LOW = dict(OK, battery_v=4.2, battery_ok=False)
SEQ = [(OK, "walk forward 3 steps then sit"),
       (OK, "do that again but twice as many steps"),
       (OK, "do that again but backwards"),
       (OK, "You did great, celebrate!"),
       (OK, "Show me you're tired"),
       (LOW, "Only walk if your battery is fine"),
       (OK, "Only walk if your battery is fine"),
       (OK, "Type Hi on the LED matrix and then send 'I am done' to ME193/q/ryan")]
hist = []; tot = []; COMPACT = K < 0; K = max(K, 0); prev = (None, None)
for st, req in SEQ:
    sl = P.state_string(st["posture"], st["battery_v"], st["battery_ok"], st["pitch"], st["roll"], st["upright"])
    user = P.build_user_message(sl, req, prev[0], prev[1]) if COMPACT else P.build_user_message(sl, req)
    msgs = [{"role": "system", "content": P.SYSTEM_PROMPT}] + (hist[-K:] if K else []) + [{"role": "user", "content": user}]
    body = json.dumps({"model": "Qwen3.5-0.8B-Q4_0", "messages": msgs, "temperature": TEMP, "max_tokens": 256}).encode()
    t = time.time()
    r = json.load(urllib.request.urlopen(urllib.request.Request("http://127.0.0.1:9999/v1/chat/completions", body, {"Content-Type": "application/json"}), timeout=300))
    dt = time.time() - t; tot.append(dt)
    out = r["choices"][0]["message"]["content"]; tm = r.get("timings", {})
    try:
        acts, reply, notes = skills.validate_plan(skills.parse_plan(out), st); prev = (req, acts); verdict = f"OK {[skills.describe(a) for a in acts]} reply={reply!r} notes={notes}"
    except skills.PlanError as e:
        verdict = f"REJECT {e}"
    print(f"\n### {req}  [{'LOW batt' if st is LOW else 'ok'}]\n  {dt:.1f}s  prompt_n={tm.get('prompt_n')} cache_n={tm.get('cache_n')} gen_n={tm.get('predicted_n')} "
          f"pp={tm.get('prompt_per_second',0):.1f}t/s gen={tm.get('predicted_per_second',0):.1f}t/s\n  raw: {out.strip()}\n  -> {verdict}", flush=True)
    hist += [{"role": "user", "content": user}, {"role": "assistant", "content": out}]
print(f"\nTOTAL K={K}: mean {sum(tot)/len(tot):.1f}s  max {max(tot):.1f}s  (first includes load if model was unloaded)")
