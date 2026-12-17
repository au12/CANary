# Importing readings from OBDb

[OBDb](https://github.com/OBDb) is a community database of manufacturer-specific readings, one
repository per model, licensed CC BY-SA 4.0. `tools/obdb_import.py` turns a model's signal set
into a CANary profile layer, so a new car starts from hundreds of readings instead of none.

```
git clone --depth 1 https://github.com/OBDb/BMW-4-Series /tmp/BMW-4-Series
python3 tools/obdb_import.py tools/obdb/bmw-f3x.json /tmp/BMW-4-Series
```

That writes `profiles/bmw-f3x-obdb.json`. The file is generated: change the settings and run the
tool again rather than editing it.

## The settings file

| Key | Meaning |
| --- | --- |
| `id`, `name`, `description` | Of the profile to write |
| `extends` | The base profile that defines the control units, for example `["bmw-f-series"]` |
| `year` | The model year to import for. OBDb marks which years each reading applies to. |
| `rate` | How often the imported readings are asked for (`rare` unless there is a reason) |
| `ecus` | Which of the base profile's control units each OBDb address is: `"6F1/612/12": "engine"` is request address, reply address and, for BMW, the unit's own address |
| `skip` | Patterns for names to leave out |
| `canon` | Readings that become one of CANary's own, listed below |
| `include_debug` | `true` also imports readings OBDb marks as debug-only |

`canon` maps `"<control unit>:<identifier>"` to a reading CANary already knows (`oil_temp`,
`boost_actual`, `rail_pressure`, ...) or to a new one with a `name`, `group`, `rate` and `dec`. This
is how the checks come to apply to a car: they are written against those names. Several entries
with the same `id` become alternative sources, tried in the order they are listed.

Everything else is imported under its OBDb name with `"tier": "extended"`: recorded and shown, but
asked for rarely and not used by any check.

## What importing does not do

It does not confirm anything. OBDb collects what owners of many model years and engines have
worked out, and a given car answers only some of it. CANary drops a reading the car does not
answer, and **Device > Advanced > What this car answers** shows which ones did. A profile is
confirmed on a car by comparing its readings with a scan tool, at idle and on a drive.

## Licence

The imported files are adaptations of OBDb's work. They are offered under GPL-3.0-or-later, which
Creative Commons lists as a compatible licence for adaptations of BY-SA 4.0 material, and remain
available under CC BY-SA 4.0. Each file names the repository and commit it came from.
