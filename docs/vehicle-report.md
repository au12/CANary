# The vehicle report

**Settings > Test this car for a profile** asks the car everything it can answer and saves it as one
JSON file. It is what is needed to add a car to CANary or to fix its profile: send it in
[an issue](https://github.com/au12/CANary/issues/new?template=car-report.md), or use it to write the
profile yourself ([profiles.md](profiles.md)).

## Running it

- **Ignition on, engine off.** The test stops if the engine is started or the car goes to sleep. Leave
  the doors shut so the car stays awake, and connect a battery charger for the longer plans: the test
  stops by itself if the battery falls below 11.8 V.
- **Only reads.** Every request goes through the same allow-list as everything else (services 01, 03,
  06, 07, 09, 0A and 22). Nothing in the car changes.
- The page can be closed while it runs; the report stays on the device until the next test, a
  restart included.

| Plan | Takes | Asks |
| --- | --- | --- |
| Quick | about 2 minutes | The standard OBD-II data, the control units and what each says about itself |
| Standard | about 20 minutes | Also the identifier ranges most cars use. Recommended for a new profile. |
| Thorough | about an hour | Further ranges, round every unit |
| Everything | hours | Every identifier (0000 to FFFF) of every unit. Stop it any time; what it found is kept. |

It works through an OBD dongle too, from the Glovebox app (**Car device**, open the dongle's live data, then **Settings**), and
takes several times as long.

## What it asks

1. **Standard OBD-II.** The support lists (`01 00`, `01 20`, …) from every unit that answers the
   broadcast address, each supported reading once, vehicle information (service 09: calibration IDs,
   CVNs, the unit's name), the car's self-test results (service 06) and its stored, pending and
   permanent codes.
2. **Control units.** Every 11-bit address from 600 to 7F7 is asked `22 F1 90` (about 50 ms each).
   Any reply, a refusal included, shows a unit is there and where it answers from. Cars on 29-bit
   addressing are searched at `18DAxxF1`, and BMW-style extended addressing through 6F1 when the
   profile uses it. Through the WiCAN Pro's interpreter chip (cars without CAN on the port) only the
   standard addresses 7E0 to 7E7 and the profile's own units can be asked.
3. **Identification.** Identifiers F100 to F1FF of every unit found: part numbers, software and
   hardware versions, the ODX file name, the system name.
4. **Identifiers** (Standard and up). Service 22 over one range of 4,096 identifiers at a time, the
   likeliest first for the unit's kind (engine: 1000–1FFF, 2000–2FFF, then the rest; transmission:
   1000–1FFF, 7000–7FFF; other units: 2000–2FFF, 0000–0FFF), going round the units until the plan's
   time is up. Each identifier is asked once; a unit that stops answering is left alone.

## What it leaves out

- The VIN's serial part (the last six characters) wherever it appears, as `******`. The first eleven
  name the model, which is what a profile needs.
- Unit serial numbers and fingerprints: F18C (serial number), F17C (Volkswagen's FAZIT), F183 to F185
  (fingerprints), F198 and F19A (workshop codes). Only their length is kept, with `left_out`.
- Wi-Fi names, addresses, keys and the Glovebox address are never in it.

Identifiers found in the search (step 4) are kept as answered, up to 255 bytes each. A manufacturer's
own identifier may hold something personal (a coding, a key number); look through `identifiers`
before posting a report publicly if that matters to you.

## Format

```json
{
  "format": "canary-vehicle-report",
  "format_version": 1,
  "firmware": "0.7.0", "board": "wican-pro", "made": "2026-12-21T16:01:12Z",
  "plan": "standard", "complete": true, "took_s": 1214, "identifiers_asked": 41000,
  "car": { "vin_model": "3VV2B7AX5JM", "profile": "vw-tiguan-mk2", "profile_name": "Volkswagen Tiguan (2018+, 2.0 TSI)",
           "profile_hash": "5cb07c7f", "tuned": false, "odometer_km": 165766, "battery_v": 12.4 },
  "bus": { "bitrate": 500000, "id_bits": 11, "adapter": false },
  "obd": [ … ],
  "units": [ … ],
  "not_found": [ { "profile_unit": "bcm", "name": "Body control", "address": "70E" } ]
}
```

`complete` is false when the test was stopped or the car stopped it; `stopped` then says why.

### `obd`: one entry per unit that answers standard OBD-II

| Field | Holds |
| --- | --- |
| `address`, `reply` | Where it is asked and where it answers (hex) |
| `pids` | The service 01 readings it says it supports |
| `readings` | Each one once: `pid`, `hex` (the data bytes), and where CANary's standard profile knows it, `reading`, `name`, `value` and `unit` |
| `info` | Service 09: `type`, `hex` and, where it is text, `text` |
| `self_tests` | Service 06: `mid`, `tid`, `uas` (the unit and scaling), `name`, `value`, `min`, `max`, `unit`, `hex` |
| `codes` | `stored`, `pending` and `permanent` trouble codes |

### `units`: every control unit found

| Field | Holds |
| --- | --- |
| `name`, `address`, `reply` | The unit's name (from the profile, or the address when the profile does not know it), where it is asked and where it answers |
| `profile_unit`, `role` | The profile's id for it, if any, and `engine`, `transmission` or `other` |
| `asked`, `answered`, `out_of_range` | Identifiers asked, answered, and refused as not there (NRC 31) |
| `searched` | The ranges asked, such as `"F100-F1FF"` |
| `identification` | F100 to F1FF: `did`, `len`, `hex` and `text` |
| `identifiers` | What the search found: `did`, `len`, `hex` (up to 255 bytes) and `text` when it reads as text |
| `refused` | Identifiers refused for another reason than "not there": `did` and `nrc` (for example 33, security access needed, or 22, conditions not correct) |

`not_found` lists the units the profile expects that did not answer.

## From report to profile

The report says what answers; it does not say what a number means. Writing a profile from it is
matching identifiers to readings: a published database ([OBDb](https://github.com/OBDb)), a scan
tool's live data side by side, or a recording of a drive where the value moves the way a known
reading does. [profiles.md](profiles.md) has the format and the tools.
