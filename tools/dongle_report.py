#!/usr/bin/env python3
"""What a dongle report says, and the entry it would make in dongles/known.json.

  tools/dongle_report.py glovebox-dongle-....json [more.json ...]

The report comes from "Test an OBD dongle" in the Glovebox apps (components/canary_core/src/dongle.c makes it);
docs/dongles.md says what everything in it means.
"""
import fnmatch
import json
import pathlib
import re
import sys

KNOWN = pathlib.Path(__file__).resolve().parent.parent / "dongles" / "known.json"
# What the driver (elm.c) can do without, and what it costs.
WITHOUT = {
    "headers": "it can't show who answers: nothing beyond the simplest cars works",
    "header": "it can't address one control unit: only standard readings",
    "adaptive_1": "it waits its full time after every answer: slow",
    "adaptive_2": "slower than it could be",
    "timeout": "no waiting time of our own: slow units may be missed",
    "can_format": "it can't hand over raw frames: long answers may break",
    "reply_filter": "it can't listen for one unit: more to sort out, slower",
    "extended_address": "no BMW and Mini addressing: standard readings only on those",
    "flow_id": "long answers from units with unusual addresses fail (BMW, transmissions)",
    "flow_data": "long answers from units with unusual addresses fail (BMW, transmissions)",
    "flow_own": "long answers from units with unusual addresses fail (BMW, transmissions)",
    "search": "it can't look for the car's bus: every kind is tried in turn, the first connection takes longer",
}


def short(u):
    m = re.fullmatch(r"0000([0-9a-f]{4})-0000-1000-8000-00805f9b34fb", u or "")
    return m.group(1).upper() if m else (u or "").upper()


def known_as(name, known):
    for d in known["dongles"]:
        if any(fnmatch.fnmatch((name or "").lower(), p.lower()) for p in d["names"]):
            return d
    return None


def show(path, known):
    r = json.loads(pathlib.Path(path).read_text())
    if r.get("format") != "canary-dongle":
        print(f"{path}: not a dongle report")
        return False
    c, d, car = r.get("connection") or {}, r.get("dongle") or {}, r.get("car")
    print(f"── {path}\n{r['summary']}\n")
    print(f"  Verdict        {r['verdict']}   (tested with {r.get('app')}, engine {r.get('engine')})")
    print(f"  Name           {c.get('name') or '(none)'}   connection {c.get('kind')}, signal {c.get('rssi')} dBm, maker {c.get('maker')}")
    if c.get("advertised"):
        print(f"  Advertises     {', '.join(short(u) for u in c['advertised'])}")
    for s in c.get("services") or []:
        print(f"  Service        {short(s['uuid'])}: " + ", ".join(f"{short(x['uuid'])} ({'/'.join(x['props'])})" for x in s["chars"]))
    used = c.get("used") or {}
    if used.get("service"):
        print(f"  Talks through  {short(used['service'])}: notify {short(used['notify'])}, write {short(used['write'])}" + (" with response" if used.get("response") else " without response"))
    for t in c.get("tried") or []:
        print(f"  Silent on      {short(t.get('service'))}: {short(t.get('notify'))} / {short(t.get('write'))}")
    if not r.get("dongle"):
        print("  Is             not known: the app found nothing to talk through\n" if c.get("services") else "  Is             not known: no connection\n")
        return True
    missing = [k for k, v in (d.get("knows") or {}).items() if not v]
    print(f"  Is             {d.get('id') or 'silent'}, {d.get('command_ms')} ms a command, " + ("measures the battery" if d.get("voltage") else "can't measure the battery: an iPhone can't notice the engine by itself"))
    for k in missing:
        print(f"  Lacks          {k}" + (f": {WITHOUT[k]}" if k in WITHOUT else ""))
    if car:
        print(f"  Car            {car.get('protocol_name')}, found in {car.get('search_ms')} ms, VIN {car.get('vin') or 'not given'}")
        ms = car.get("reading_counted_ms") if car.get("counts_replies") else car.get("reading_ms")
        per = 6 if car.get("six_in_one") else 2 if car.get("two_in_one") else 1
        if ms:
            print(f"  Pace           {ms} ms a request, {per} standard reading{'s' if per > 1 else ''} in one: about {1000 / ms * per:.0f} readings a second")
        for k, words in (("long_answers", "long answers (VIN, codes)"), ("engine_address", "asking the engine alone"), ("manufacturer_requests", "the maker's own readings (22)"), ("bmw_addressing", "BMW addressing")):
            print(f"  {'Works' if car.get(k) else 'Fails':<14} {words}")
    else:
        print("  Car            none answered: ask for the test again with the ignition on")

    d0 = known_as(c.get("name"), known)
    print()
    if d0:
        print(f"  Known as \"{d0['name']}\"" + (", and used there: " + "; ".join(d0["verified"]) if d0.get("verified") else ", but nobody has used one yet: add this report under \"verified\""))
        l = d0.get("link")
        if l and used.get("service") and [short(used[k]) for k in ("service", "notify", "write")] != [l[k].upper() for k in ("service", "notify", "write")]:
            print("  Its link is different from the list's: correct it")
    else:
        slug = re.sub(r"[^a-z0-9]+", "-", (c.get("name") or "unnamed").lower()).strip("-")
        e = {"id": slug, "name": c.get("name") or "?", "names": [(c.get("name") or "?") + "*"]}
        if used.get("service"):
            e["link"] = {k: short(used[k]) for k in ("service", "notify", "write")}
        if r["verdict"] in ("full", "good", "basic"):
            e["verified"] = ["<car>, tested <month year>"]
        print("  New. For dongles/known.json (put its real name in, and check the pattern isn't too wide):\n    " + json.dumps(e, ensure_ascii=False))
    print()
    return True


if __name__ == "__main__":
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    known = json.loads(KNOWN.read_text())
    sys.exit(0 if all([show(p, known) for p in sys.argv[1:]]) else 1)
