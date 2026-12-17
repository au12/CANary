#!/usr/bin/env python3
"""Turns an OBDb signal set into a CANary profile layer.

OBDb (https://github.com/OBDb) is a community database of manufacturer-specific readings, one
repository per model, licensed CC BY-SA 4.0. This reads a model's `signalsets/v3/default.json`
and writes a CANary profile that holds every reading which applies to one model year, so a car
profile can build on it with `extends`.

    python3 tools/obdb_import.py tools/obdb/bmw-f3x.json /path/to/OBDb/BMW-4-Series

The first argument is a small settings file (see tools/obdb/README.md); the second is a checkout of
the OBDb repository it names. The output is written to profiles/<id>.json. It is generated: change
the settings file and run this again rather than editing it.

What it does with a reading:
  - one named in the settings' "canon" list becomes (or adds a source to) one of CANary's own
    readings, such as oil_temp, so the checks that use that name apply to the car
  - every other one is added under its OBDb name with "tier": "extended", asked for rarely
  - units are converted to the ones CANary writes (bar and psi to kPa, kelvin to °C)
  - readings OBDb marks as debug-only, and ones matching the settings' "skip" patterns, are left out

Nothing here is confirmed on a car by being imported. CANary drops a reading the car does not
answer, and the profile that builds on this layer says which ones were confirmed.
"""
import json
import math
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]

# OBDb unit -> (CANary unit, multiply, add). CANary profiles are written in metric.
UNITS = {
    "celsius": ("°C", 1, 0), "kelvin": ("°C", 1, -273.15), "fahrenheit": ("°C", 5 / 9, -160 / 9),
    "kilopascal": ("kPa", 1, 0), "bars": ("kPa", 100, 0), "psi": ("kPa", 6.894757, 0), "millibars": ("kPa", 0.1, 0),
    "hectopascal": ("kPa", 0.1, 0), "pascal": ("kPa", 0.001, 0),
    "percent": ("%", 1, 0), "normal": ("%", 100, 0), "scalar": ("", 1, 0), "offon": ("", 1, 0), "noyes": ("", 1, 0), "yesno": ("", 1, 0),
    "volts": ("V", 1, 0), "millivolts": ("V", 0.001, 0), "amps": ("A", 1, 0), "milliamps": ("A", 0.001, 0),
    "ampereHours": ("Ah", 1, 0), "watts": ("W", 1, 0), "kilowatts": ("kW", 1, 0), "kilowattHours": ("kWh", 1, 0), "ohms": ("Ω", 1, 0),
    "degrees": ("°", 1, 0), "radians": ("°", 57.29578, 0), "rpm": ("rpm", 1, 0),
    "kilometersPerHour": ("km/h", 1, 0), "milesPerHour": ("km/h", 1.609344, 0), "metersPerSecond": ("km/h", 3.6, 0),
    "kilometers": ("km", 1, 0), "miles": ("km", 1.609344, 0), "meters": ("m", 1, 0), "millimeters": ("mm", 1, 0), "centimeters": ("mm", 10, 0),
    "seconds": ("s", 1, 0), "milliseconds": ("ms", 1, 0), "minutes": ("min", 1, 0), "hours": ("h", 1, 0), "days": ("d", 1, 0),
    "newtonMeters": ("Nm", 1, 0), "liters": ("L", 1, 0), "milliliters": ("L", 0.001, 0), "gallons": ("L", 3.785412, 0),
    "litersPerHour": ("L/h", 1, 0), "gramsPerSecond": ("g/s", 1, 0), "kilogramsPerHour": ("kg/h", 1, 0),
    "milligramsPerStroke": ("mg/stroke", 1, 0), "metersPerSecondSquared": ("m/s²", 1, 0), "gravity": ("g", 1, 0),
    "grams": ("g", 1, 0), "kilograms": ("kg", 1, 0), "hertz": ("Hz", 1, 0), "ppm": ("ppm", 1, 0),
}
GROUPS = {"Engine": "engine", "Transmission": "transmission", "Tires": "tires", "Movement": "chassis", "Control": "chassis",
          "Electrical": "electrical", "Battery": "electrical", "Climate": "climate", "Fuel": "fuel", "Trips": "status",
          "Doors": "body", "Windows": "body", "Lights": "body", "Safety": "body", "ECU": "status", "Emissions": "exhaust"}


def applies(command, year):
    """OBDb's year filter: "from" and "to" bound a range (from > to means outside the gap), "years" lists single years."""
    f = command.get("filter")
    if not f:
        return True
    ok = year in f.get("years", [])
    lo, hi = f.get("from"), f.get("to")
    if lo is not None and hi is not None:
        ok = ok or (lo <= year <= hi if lo <= hi else (year >= lo or year <= hi))
    elif lo is not None:
        ok = ok or year >= lo
    elif hi is not None:
        ok = ok or year <= hi
    return ok


def number(x):
    """Whole numbers as int, others rounded to something a person can read in a diff."""
    if abs(x - round(x)) < 1e-9:
        return int(round(x))
    return float(f"{x:.7g}")


def source(did, ecu, fmt):
    unit, k, add = UNITS.get(fmt.get("unit"), (fmt.get("unit") or "", 1, 0))
    mul = fmt.get("mul", 1) * k
    div = fmt.get("div", 1)
    if float(mul).is_integer() and float(div).is_integer():
        g = math.gcd(int(mul), int(div)) or 1
        mul, div = mul / g, div / g
    off = fmt.get("add", 0) * k + add
    src = {"uds": did, "ecu": ecu}
    if fmt.get("bix"):
        src["bit"] = fmt["bix"]
    if fmt.get("len", 8) != 8:
        src["len"] = fmt["len"]
    if fmt.get("sign"):
        src["sign"] = True
    if mul != 1:
        src["mul"] = number(mul)
    if div != 1:
        src["div"] = number(div)
    if off:
        src["add"] = number(off)
    step = abs(mul / div)
    dec = 0 if step >= 1 else min(3, math.ceil(-math.log10(step)))
    return src, unit, dec


def short_id(obdb_id, taken):
    base = re.sub(r"^[0-9A-Z]+?_", "", obdb_id, count=1).lower()
    base = re.sub(r"[^a-z0-9_]", "_", base).strip("_") or "reading"
    if base[0].isdigit():
        base = "x" + base
    base = base[:27]
    name, n = base, 2
    while name in taken:
        tail = f"_{n}"
        name = base[:27 - len(tail)] + tail
        n += 1
    taken.add(name)
    return name


def main():
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    settings_path, repo = Path(sys.argv[1]).resolve(), Path(sys.argv[2]).resolve()
    cfg = json.loads(settings_path.read_text(encoding="utf-8"))
    data = json.loads((repo / "signalsets" / "v3" / "default.json").read_text(encoding="utf-8"))
    year = cfg["year"]
    skip = [re.compile(p, re.I) for p in cfg.get("skip", [])]
    canon = cfg.get("canon", {})
    order = {k: i for i, k in enumerate(canon)}
    try:
        commit = subprocess.run(["git", "-C", str(repo), "rev-parse", "--short=12", "HEAD"], capture_output=True, text=True, check=True).stdout.strip()
    except (OSError, subprocess.CalledProcessError):
        commit = "unknown"

    # Readings the profiles underneath already define: a canon entry adds a source to one of them,
    # and no imported reading may take one of their names by accident.
    def inherited(profile_id, seen):
        if profile_id in seen:
            return set()
        seen.add(profile_id)
        doc = json.loads((ROOT / "profiles" / f"{profile_id}.json").read_text(encoding="utf-8"))
        ids = {s["id"] for s in doc.get("signals", [])}
        for parent in doc.get("extends", []):
            ids |= inherited(parent, seen)
        return ids

    generic = set()
    for parent in cfg["extends"]:
        generic |= inherited(parent, set())
    taken = set(generic) | {c["id"] for c in canon.values()}
    signals, by_id, left_out = [], {}, {"other year": 0, "debug only": 0, "skipped by pattern": 0, "unknown control unit": 0,
                                        "not a service 22 read": 0, "byte order not supported": 0}
    used_canon = set()
    for command in data["commands"]:
        if not applies(command, year):
            left_out["other year"] += 1
            continue
        service, did = next(iter(command["cmd"].items()))
        if service != "22":
            left_out["not a service 22 read"] += 1
            continue
        key = "/".join(x for x in (command.get("hdr"), command.get("rax"), command.get("eax")) if x)
        ecu = cfg["ecus"].get(key)
        if not ecu:
            left_out["unknown control unit"] += 1
            continue
        chosen = any(k == f"{ecu}:{did.upper()}" or k.startswith(f"{ecu}:{did.upper()}:") for k in canon)
        if command.get("dbg") and not cfg.get("include_debug") and not chosen:
            left_out["debug only"] += 1  # a reading named in the canon list was picked on purpose and stays
            continue
        for sig in command["signals"]:
            fmt = sig["fmt"]
            if any(p.search(sig["name"]) or p.search(sig["id"]) for p in skip):
                left_out["skipped by pattern"] += 1
                continue
            if fmt.get("blsb"):
                left_out["byte order not supported"] += 1
                continue
            src, unit, dec = source(did.upper(), ecu, fmt)
            want_key = next((k for k in (f"{ecu}:{did.upper()}:{sig['id']}", f"{ecu}:{did.upper()}") if k in canon), None)
            want = canon.get(want_key)
            if want:
                used_canon.add(want["id"])
                entry = by_id.get(want["id"])
                if entry is None:
                    entry = {"id": want["id"]}
                    if want["id"] not in generic:
                        entry.update({"name": want.get("name", sig["name"]), "unit": want.get("unit", unit), "group": want.get("group", "engine"),
                                      "rate": want.get("rate", "medium"), "dec": want.get("dec", dec)})
                    else:
                        entry.update({k: want[k] for k in ("rate",) if k in want})
                    entry["src"] = []
                    by_id[want["id"]] = entry
                    signals.append(entry)
                entry["src"].append((order[want_key], src))
                continue
            entry = {"id": short_id(sig["id"], taken), "name": sig["name"], "unit": unit,
                     "group": GROUPS.get(sig.get("path"), "other"), "rate": cfg.get("rate", "rare"), "dec": dec, "tier": "extended"}
            if fmt.get("map"):
                entry["values"] = {str(k): (v.get("description") or v.get("value") or "") for k, v in fmt["map"].items()}
            if sig.get("description") and sig["description"].strip().rstrip(".").lower() != sig["name"].lower():
                entry["about"] = sig["description"].strip()
            entry["src"] = [src]
            signals.append(entry)

    # A reading with several possible sources tries them in the order the settings list them.
    for entry in by_id.values():
        entry["src"] = [src for _, src in sorted(entry["src"], key=lambda pair: pair[0])]
        first = min((order[k] for k, c in canon.items() if c["id"] == entry["id"]))
        lead = list(canon.values())[first]
        if entry["id"] not in generic:
            for k in ("name", "unit", "group", "rate", "dec"):
                if k in lead:
                    entry[k] = lead[k]
    missing = sorted({c["id"] for c in canon.values()} - used_canon)
    if missing:
        raise SystemExit("These readings in the settings' canon list matched nothing: " + ", ".join(missing))
    profile = {
        "schema": 1, "id": cfg["id"], "name": cfg["name"],
        "description": cfg["description"],
        "extends": cfg["extends"],
        "generated": {"by": "tools/obdb_import.py", "from": f"https://github.com/OBDb/{repo.name}", "commit": commit, "year": year,
                      "settings": str(settings_path.relative_to(ROOT)) if settings_path.is_relative_to(ROOT) else settings_path.name,
                      "license": "CC BY-SA 4.0 (OBDb contributors); offered here under GPL-3.0-or-later as an adaptation"},
        "signals": signals,
    }
    out = ROOT / "profiles" / f"{cfg['id']}.json"
    lines = ["{"]
    for k, v in profile.items():
        if k != "signals":
            lines.append(f"  {json.dumps(k)}: {json.dumps(v, ensure_ascii=False)},")
    lines.append('  "signals": [')
    lines += ["    " + json.dumps(s, ensure_ascii=False) + ("," if i < len(signals) - 1 else "") for i, s in enumerate(signals)]
    lines += ["  ]", "}"]
    out.write_text("\n".join(lines) + "\n", encoding="utf-8")
    kept_canon = sum(1 for s in signals if s.get("tier") != "extended")
    print(f"{out.relative_to(ROOT)}: {len(signals)} readings ({kept_canon} of CANary's own, {len(signals) - kept_canon} extended) from {repo.name}@{commit} for {year}")
    for why, n in left_out.items():
        if n:
            print(f"  left out, {why}: {n}")


if __name__ == "__main__":
    main()
