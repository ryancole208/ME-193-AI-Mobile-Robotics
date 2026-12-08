"""Validator/parser unit tests. Run: python3 tests/test_skills.py"""
import sys; from pathlib import Path; sys.path.insert(0, str(Path(__file__).resolve().parent.parent / "python"))
import skills
from skills import validate_plan, parse_plan, PlanError
OK = {"posture": "standing", "battery_v": 5.1, "battery_ok": True, "pitch": 2, "roll": -1, "upright": True}
FALLEN = dict(OK, upright=False); LOW = dict(OK, battery_v=4.2, battery_ok=False)
fails = 0
def check(name, raw, state=OK, expect=None, reject=None, allowed=skills.ALL_SKILLS):
    global fails
    try:
        acts, reply, notes = validate_plan(parse_plan(raw), state, allowed)
        good = reject is None and (expect is None or acts == expect)
        res = f"actions={acts} reply={reply!r} notes={notes}"
    except PlanError as e:
        good = reject is not None and (reject is True or reject in str(e)); res = f"REJECT {e}"
    fails += not good
    print(("PASS " if good else "FAIL ") + name + ": " + res)
# Session 1 real outputs
check("sit+times dropped", '{"actions": [{"skill": "walk", "direction": "forward", "steps": 3}, {"skill": "sit", "times": 1}], "reply": "ok"}',
      expect=[{"skill": "walk", "direction": "forward", "steps": 3}, {"skill": "sit"}])
check("emoji show_text dropped", '```json\n{"actions": [{"skill":"wiggle","times":2},{"skill":"show_text","text":"🎉🎉🎉"},{"skill":"bow","times":2}], "reply":"Yay 🎉"}\n```',
      expect=[{"skill": "wiggle", "times": 2}, {"skill": "bow"}])
check("garbage", "I think I should walk", reject="rephrase")
check("unknown skill", '{"actions":[{"skill":"jump"}],"reply":"x"}', reject="rephrase")
check("steps too big", '{"actions":[{"skill":"walk","direction":"forward","steps":11}]}', reject="rephrase")
check("steps string ok", '{"actions":[{"skill":"walk","direction":"Forward","steps":"3"}]}', expect=[{"skill":"walk","direction":"forward","steps":3}])
check("bool steps", '{"actions":[{"skill":"walk","direction":"forward","steps":true}]}', reject="rephrase")
check("missing arg", '{"actions":[{"skill":"turn","direction":"left"}]}', reject="rephrase")
check("bad direction", '{"actions":[{"skill":"turn","direction":"up","steps":2}]}', reject="rephrase")
check("walk when fallen", '{"actions":[{"skill":"walk","direction":"forward","steps":2}]}', FALLEN, reject="not upright")
check("walk low battery", '{"actions":[{"skill":"sit"},{"skill":"turn","direction":"left","steps":2}]}', LOW, reject="battery is low")
check("sit low battery ok", '{"actions":[{"skill":"sit"}],"reply":"Resting."}', LOW, expect=[{"skill":"sit"}])
check("send ok", '{"actions":[{"skill":"send","topic":"ME193/q/RQD2","message":"I am done"}]}', expect=[{"skill":"send","topic":"ME193/q/RQD2","message":"I am done"}])
check("send other prefix", '{"actions":[{"skill":"send","topic":"ME193/RQ-D2/blue","message":"hi"}]}', reject="can't send")
check("send to own cmd", '{"actions":[{"skill":"send","topic":"ME193/q/ryan/cmd","message":"walk"}]}', reject="can't send")
check("send wildcard", '{"actions":[{"skill":"send","topic":"ME193/q/#","message":"x"}]}', reject="can't send")
check("long text cut", '{"actions":[{"skill":"show_text","text":"HELLO EVERYONE IN ME193 CLASS"}]}', expect=[{"skill":"show_text","text":"HELLO EVERYONE IN ME"}])
check("empty actions question", '{"actions":[],"reply":"I am fine."}', expect=[])
check("no reply key", '{"actions":[{"skill":"bow"}]}', expect=[{"skill":"bow"}])
check("actions not list", '{"actions":"bow","reply":"x"}', reject="rephrase")
check("too many actions cut", '{"actions":' + str([{"skill":"bow"}]*12).replace("'", '"') + '}', expect=[{"skill":"bow"}]*8)
check("event: walk not allowed", '{"actions":[{"skill":"walk","direction":"forward","steps":1}]}', allowed=skills.EVENT_SKILLS, reject="rephrase")
check("event: stand ok", '{"actions":[{"skill":"stand"},{"skill":"send","topic":"ME193/q/RQD2","message":"I fell"}]}', allowed=skills.EVENT_SKILLS)
check("number text", '{"actions":[{"skill":"show_text","text":42}]}', expect=[{"skill":"show_text","text":"42"}])

check("missing final brace", '{"actions": [{"skill": "show_text", "text": "HI"}, {"skill": "wiggle", "times": 3}]\n, "reply": "Sent"', expect=[{"skill":"show_text","text":"HI"},{"skill":"wiggle","times":3}])
check("unterminated reply", '{"actions": [{"skill": "bow"}], "reply": "Celebrating!', expect=[{"skill":"bow"}])
check("truncated mid-array", '{"actions": [{"skill": "bow"}, {"skill": "wig', reject="rephrase")

check("wait times alias", '{"actions":[{"skill":"sit","times":1},{"skill":"wait","times":5}]}', expect=[{"skill":"sit"},{"skill":"wait","seconds":5}])
check("wait 9 still rejected", '{"actions":[{"skill":"wait","times":9}]}', reject="rephrase")
check("new motions", '{"actions":[{"skill":"pushup","times":2},{"skill":"bounce","times":3},{"skill":"nod","times":1},{"skill":"kick","times":1},{"skill":"shake_paw"}]}',
      expect=[{"skill":"pushup","times":2},{"skill":"bounce","times":3},{"skill":"nod","times":1},{"skill":"kick","times":1},{"skill":"shake_paw"}])
check("pushup times 4 rejected", '{"actions":[{"skill":"pushup","times":4}]}', reject="rephrase")
check("shake_paw extra arg dropped", '{"actions":[{"skill":"shake_paw","times":2}]}', expect=[{"skill":"shake_paw"}])
print("FAILURES:", fails)
