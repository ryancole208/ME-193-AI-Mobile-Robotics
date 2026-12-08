"""Skill table, LLM-output parser and plan validator (spec section 5).

Policy (decision log 11-30, Session 2): REPAIR harmless/cosmetic problems,
REJECT anything that affects motion or where a message goes.
  repaired : extra/unknown arguments are dropped; wait's 'times' is read as 'seconds'; show_text/send text is cleaned
             to printable ASCII and cut to its max length; a show_text that is
             empty after cleaning (e.g. emoji only) is dropped; plans longer than
             MAX_ACTIONS are cut; a missing reply gets a default.
  rejected : unknown skill, missing argument, wrong type, number out of range,
             bad direction, bad send topic, walk/turn while fallen or on low battery.
A rejected plan causes no motion at all.
"""

import json

import config

# arg spec: ("int", lo, hi) | ("choice", [options]) | ("text", max_len) | ("topic",)
SKILLS = {
    "stand": {},
    "sit": {},
    "lie_down": {},
    "bow": {},
    "stretch": {},
    "walk": {"direction": ("choice", ["forward", "backward"]), "steps": ("int", 1, 10)},
    "turn": {"direction": ("choice", ["left", "right"]), "steps": ("int", 1, 10)},
    "wave": {"times": ("int", 1, 3)},
    "wiggle": {"times": ("int", 1, 3)},
    "pushup": {"times": ("int", 1, 3)},       # 12-05: front down/up (sketch/gait.h)
    "bounce": {"times": ("int", 1, 3)},       # whole body dips and comes back up
    "nod": {"times": ("int", 1, 3)},          # "yes": nose down / up
    "kick": {"times": ("int", 1, 3)},         # rear-right leg kicks backward
    "shake_paw": {},                          # front-right paw held out, handshake
    "wait": {"seconds": ("int", 1, 5)},
    "show_text": {"text": ("text", 20)},
    "send": {"topic": ("topic",), "message": ("text", 100)},
}

# Argument names the model mixes up, mapped to the real name (harmless repairs only).
ALIASES = {"wait": {"seconds": ("times", "duration", "time", "secs")}}

ALL_SKILLS = set(SKILLS)
# Skills the LLM may use when reacting to an event (spec section 6, Session 5).
EVENT_SKILLS = {"stand", "lie_down", "wait", "show_text", "send"}
# Skills refused when the robot is fallen or the battery is low.
LOCOMOTION = {"walk", "turn"}

MSG_REPHRASE = "I didn't understand, please rephrase."


class PlanError(Exception):
    """Raised with the reply text to send to RQD2."""


def parse_plan(text):
    """Spec section 6: strip code fences, take first '{' to last '}', json.loads.
    Small repair (Session 2): the model sometimes stops before the final '}' or
    '"}', so those endings are tried too. Returns a dict or None."""
    text = text.replace("```json", "").replace("```", "")
    start, end = text.find("{"), text.rfind("}")
    if start < 0:
        return None
    candidates = [text[start:end + 1]] if end > start else []
    candidates += [text[start:].rstrip() + "}", text[start:].rstrip() + '"}']
    for c in candidates:
        try:
            plan = json.loads(c)
        except json.JSONDecodeError:
            continue
        if isinstance(plan, dict):
            return plan
    return None


def clean_text(s):
    """Keep printable ASCII only (the LED matrix font and MQTT readers expect it)."""
    return "".join(ch for ch in s if 32 <= ord(ch) <= 126).strip()


def _as_int(v):
    """Accept 3, 3.0 or "3". Reject bools and anything else."""
    if isinstance(v, bool):
        return None
    if isinstance(v, int):
        return v
    if isinstance(v, float) and v.is_integer():
        return int(v)
    if isinstance(v, str) and v.strip().isdigit():
        return int(v.strip())
    return None


def _check_topic(v):
    if not isinstance(v, str):
        raise PlanError(MSG_REPHRASE)
    t = v.strip()
    ok = (t.startswith("ME193/q/") and len(t) <= 64 and clean_text(t) == t
          and "#" not in t and "+" not in t
          # never let the robot command itself (would loop through the LLM)
          and t not in (config.TOPIC_CMD, config.TOPIC_STATUS))
    if not ok:
        raise PlanError(f"I can't send to topic '{clean_text(t)[:40]}'.")
    return t


def validate_action(raw, allowed, notes):
    """Return a clean action dict, None to drop it, or raise PlanError."""
    if not isinstance(raw, dict) or not isinstance(raw.get("skill"), str):
        raise PlanError(MSG_REPHRASE)
    skill = raw["skill"].strip().lower()
    if skill not in SKILLS or skill not in allowed:
        raise PlanError(MSG_REPHRASE)
    spec = SKILLS[skill]
    raw = dict(raw)
    for name, alts in ALIASES.get(skill, {}).items():
        alt = next((a for a in alts if a in raw), None)
        if name not in raw and alt:
            notes.append(f"{skill}: used '{alt}' as '{name}'")
            raw[name] = raw.pop(alt)
    extra = set(raw) - set(spec) - {"skill"}
    if extra:
        notes.append(f"dropped extra args {sorted(extra)} from {skill}")

    action = {"skill": skill}
    for name, rule in spec.items():
        if name not in raw:
            raise PlanError(MSG_REPHRASE)
        v = raw[name]
        kind = rule[0]
        if kind == "int":
            n = _as_int(v)
            if n is None or not rule[1] <= n <= rule[2]:
                raise PlanError(MSG_REPHRASE)
            action[name] = n
        elif kind == "choice":
            if not isinstance(v, str) or v.strip().lower() not in rule[1]:
                raise PlanError(MSG_REPHRASE)
            action[name] = v.strip().lower()
        elif kind == "text":
            if not isinstance(v, (str, int, float)) or isinstance(v, bool):
                raise PlanError(MSG_REPHRASE)
            t = clean_text(str(v))
            if len(t) > rule[1]:
                notes.append(f"cut {skill} text to {rule[1]} chars")
                t = t[:rule[1]].rstrip()
            if not t:
                notes.append(f"dropped {skill} with no printable text ({v!r})")
                return None
            action[name] = t
        elif kind == "topic":
            action[name] = _check_topic(v)
    return action


def safety_reason(skill, state):
    """Reason string if this skill is not allowed in this robot state, else None."""
    if skill in LOCOMOTION:
        if not state["upright"]:
            return "I can't walk right now: I'm not upright."
        if not state["battery_ok"]:
            return "I can't walk right now: my battery is low."
    return None


def validate_plan(plan, state, allowed=ALL_SKILLS):
    """Check a parsed plan. Returns (actions, reply, notes).
    Raises PlanError(reply_text) if the whole plan is rejected."""
    if plan is None or not isinstance(plan.get("actions", []), list):
        raise PlanError(MSG_REPHRASE)
    notes = []
    raw_actions = plan.get("actions", [])
    if len(raw_actions) > config.MAX_ACTIONS:
        notes.append(f"cut plan from {len(raw_actions)} to {config.MAX_ACTIONS} actions")
        raw_actions = raw_actions[:config.MAX_ACTIONS]

    actions = []
    for raw in raw_actions:
        a = validate_action(raw, allowed, notes)
        if a is None:
            continue
        reason = safety_reason(a["skill"], state)
        if reason:
            raise PlanError(reason)
        actions.append(a)

    reply = plan.get("reply")
    reply = clean_text(reply) if isinstance(reply, str) else ""
    if not reply:
        reply = "Done." if actions else "OK."
    return actions, reply[:200], notes


def describe(a):
    """Short human text for status messages, e.g. 'walk forward 3 steps'."""
    s = a["skill"]
    if s in ("walk", "turn"):
        return f"{s} {a['direction']} {a['steps']} step{'s' if a['steps'] != 1 else ''}"
    if s in ("wave", "wiggle", "pushup", "bounce", "nod", "kick"):
        return f"{s} x{a['times']}"
    if s == "wait":
        return f"wait {a['seconds']}s"
    if s == "show_text":
        return f"show '{a['text']}'"
    if s == "send":
        return f"send to {a['topic']}"
    return s
