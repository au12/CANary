# Device API

The device's web page is a client of a small JSON API, and anything else on your network can
use it the same way: a Home Assistant sensor, a script, a dashboard. Everything is under
`http://canary.local/api/`.

If a page password is set, send it with HTTP Basic authentication (any user name). Replies
are JSON. An error is `{"ok": false, "error": "…"}` with a 4xx or 5xx status.

Values are in the profile's units (metric), whatever the page is set to show.

## Reading

| Request | Returns |
| --- | --- |
| `GET /api/status` | One snapshot of everything: device, car, current drive, health, network, sync, storage, power |
| `GET /api/live` | The current value of every signal: `{"state": "running", "v": {"rpm": 2250, "speed": 45, …}}`. Cheap; made for polling once or twice a second. |
| `GET /api/signals` | Every signal of the profile: name, unit, group, rate, where it comes from, whether this car reports it, and its current, lowest, highest and average value. With `?hist=1`, a few minutes of history per signal. |
| `GET /api/findings` | Every check: verdict, figure, sentence, limits, what it is waiting for |
| `GET /api/dtcs` | Trouble codes, when they were last read, and which control units were asked. A stored engine code carries `frame`: the conditions when it was set, by reading id. |
| `GET /api/selftests` | The car's own self-test results (OBD service 06) from the last drive: name, value, limits, unit and whether it passed; the battery's resting and starting voltage; and the car's own service counters (`service`: item, name, `km` and/or `days` left) |
| `GET /api/discover` | How a search for identifiers is going, and what answered (see below) |
| `GET /api/trips` | Recorded drives, newest first |
| `GET /api/trips/{id}` | A drive's [summary](log-format.md#the-summary-json) |
| `GET /api/trips/{id}/log` | A drive's [raw recording](log-format.md#the-recording-cnl) |
| `GET /api/trips/{id}/series?sig=rpm,speed&points=300` | The named signals of a drive, reduced to at most `points` steps (20 to 800): time, mean, lowest and highest per step |
| `GET /api/config` | Settings (passwords and keys are never returned, only whether they are set) and the list of profiles |
| `GET /api/profile` | The vehicle profile in use, with inheritance resolved |
| `GET /api/events` | The activity list |
| `GET /api/devicelog` | The activity log, as text, with network names, the Glovebox address and the VIN's serial part replaced |
| `GET /api/support` | Every request in the profile and how the car has answered it |
| `GET /api/support/debug` | Debug info as one JSON file: firmware, hardware, memory, storage, which settings are set (never their values), the car's state and bus, which units answer, the profile's requests, recent events |
| `GET /api/support/snapshot` | Everything at this moment: status, findings, codes, every reading the car reports with its lowest, highest and average since the engine started, self-tests |
| `GET /api/support/log` | The device log as a file (`device.log.1` then `device.log`), cleaned as `/api/devicelog` |
| `GET /api/support/trace` | Debug mode's detailed record as a file, from storage and memory, cleaned the same way |
| `GET /api/support/bundle` | Debug info, the snapshot, the newest 3,000 lines of the log and the newest of debug mode's record in one file, and the last two crashes if there were any (`crash`): what to attach to a problem report |
| `GET /api/units` | The control units CANary knows on this car: from the profile and from the last vehicle report. `id`, `name`, `address`, `reply`, `from`. |
| `GET /api/report` | How "Test this car for a profile" is going, or the last report: `running`, `done`, `can_start`, `why_not`, `progress`, `left_s`, `doing`, counts and the units found |
| `GET /api/report/file` | The last vehicle report. Its format is in [vehicle-report.md](vehicle-report.md). |
| `GET /api/update` | The firmware version, the newest release on GitHub when last checked, and how an update is going (`state`: `idle`, `checking`, `downloading`, `receiving`, `restarting` or `failed`) |
| `GET /api/system` | Firmware, board, memory, SD card. In recovery mode also `crash`: what kept it from starting |
| `GET /api/wifi/scan` | Networks in range |

Everything a person might send someone (the support files, drive recordings, the vehicle report)
leaves out passwords, keys, Wi-Fi names, addresses and the VIN's serial part (its last six
characters). A file download names itself with `Content-Disposition`.

### Big answers in parts

Any `GET` takes `?offset=N&length=M` and answers only those bytes of the whole, with the whole's size
in the `X-Canary-Total` header (and `; total=N` on the content type over the phone link). Answers that
are made on request, such as `/api/support/bundle`, are kept so the parts fit together: the last three
of them, for two minutes after they were last asked for. If the size changes in between, start over.
The phone link carries at most 64 KB a message, so the pages fetch anything bigger in 48 KB parts, and
in smaller ones where the connection is slow.

### `GET /api/status`

```json
{
  "device":  { "id": "canary-51m0a7", "name": "CANary", "fw": "0.1.0", "board": "wican-pro",
               "uptime_s": 2605, "time": 1795414541, "time_set": true, "tz_offset_min": -300 },
  "vehicle": { "state": "running", "state_for_s": 259, "vin": "3VV2B7AX5JM012345",
               "profile": { "id": "vw-tiguan-mk2", "name": "Volkswagen Tiguan (2018+, 2.0 TSI)", "hash": "9e697770" },
               "can_bitrate": 500000, "can_id_bits": 11, "learning": 0,
               "signals_live": 55, "signals_total": 64 },
  "battery_v": 14.25,
  "odometer_km": 165797.0, "odometer_time": 1795414521,
  "units_imperial": true,
  "trip":    { "active": true, "id": "20261123T061121Z-386f", "duration_s": 259, "distance_km": 4.03,
               "recording": true, "count": 2 },
  "health":  { "worst": "warning", "attention": 6, "assessed": 18, "monitors": 19,
               "mil": false, "dtc_count": 2 },
  "net":     { "connected": true, "ssid": "HomeNet", "ip": "10.0.10.50", "rssi": -52, "ap_active": false },
  "sync":    { "configured": true, "mode": "canary", "busy": false, "last_ok": 1795414147,
               "last_error": "", "pending_trips": 0, "odometer_sent_km": 165793.6 },
  "storage": { "present": true, "total": 31914983424, "free": 31902400512, "logging": true, "retention_days": 7 },
  "power":   { "sleep_enabled": true, "can_sleep": false, "why": "vehicle is awake" }
}
```

`vehicle.vin` is empty and `vehicle.unsure` `true` from the moment the device is plugged in after having been
unplugged until it has read this car's VIN; there is no odometer either then, since the last one may be another
car's. `vehicle.state` is one of `starting`, `detecting`, `identifying`, `ignition_on`, `running`,
`off`. `health.worst` is `ok`, `advisory`, `warning`, `critical` or `nodata`. `sync.mode` is
`canary` (Glovebox), `lubelogger` (odometer only) or `none`.

In a phone app, reading the car through an OBD dongle, there is also

```json
"dongle": { "id": "ELM327 v1.5", "ready": true, "protocol": 6, "protocol_name": "CAN 500 kbit/s, 11-bit",
            "ms": 71, "requests": 5210, "no_data": 12, "errors": 0, "timeouts": 0, "combined": 1833, "too_slow": 0 }
```

`ms` is what one request takes, `combined` how many requests asked for several readings at once, `too_slow` how many sets of
readings that belong together took too long to compare.

### A check, from `GET /api/findings`

```json
{ "id": "fuel_trim_idle", "title": "Fuel mixture at idle", "headline": "Running lean at idle",
  "category": "Fuel mixture", "status": "advisory", "value": 12.62, "unit": "%", "dec": 1,
  "text": "The engine is adding 12.6% fuel at idle to keep the mixture right.",
  "tpl": "The engine is adding {value} fuel at idle to keep the mixture right.",
  "stat": "mean", "seen_s": 69, "need_s": 30, "needs": "idling with a warm engine",
  "detail": "…", "causes": ["…"],
  "levels": [ { "severity": "warning", "op": "gt", "value": 15 }, { "severity": "advisory", "op": "gt", "value": 9 } ] }
```

`status` adds two values to the verdicts: `nodata` (waiting; `seen_s` of `need_s` gathered)
and `unavailable` (the car does not report something the check needs; `why` names it). A waiting
check that has `stuck` (a reading id) is held back because that reading, marked `"moves"` in the
profile, has not changed at all during the drive; `text` says so.

### A self-test result, from `GET /api/selftests`

```json
{ "mid": 2, "tid": 150, "name": "Oxygen sensor, bank 1 sensor 2", "value": 0.2916, "min": 0, "max": 0.3001,
  "unit": "V", "passed": true, "uas": 10, "limits": "max", "close": true }
```

`limits` says which limits mean anything: `both`, `min`, `max` or `none`. A limit at the end of what
the result's unit and scaling (`uas`, SAE J1979) can hold, such as a count "allowed 0 to 65535",
limits nothing. `close` is a pass within 10 % of a real limit: of the span between two, or of the
only one's own size. Cars often check one figure twice, once against an upper and once against a
lower limit (the same monitor, unit and value); such a pair is judged against the window the two make.

## Changing things

| Request | Does |
| --- | --- |
| `POST /api/config` | Changes settings. Send only what should change, in the shape `GET /api/config` returns. Passwords and keys are written as `ui_password`, `wifi.ap_pass`, `wifi.networks[].pass` and `glovebox.api_key`. |
| `POST /api/sync` | Syncs with Glovebox now |
| `POST /api/wake` | Looks for the car now instead of waiting for the battery voltage to rise |
| `POST /api/time` | `{"unix": 1795414541, "tz_offset_min": -300}`. Sets the time zone, and the clock if it was never set. |
| `POST /api/ap` | Turns the device's own Wi-Fi network on for 15 minutes |
| `POST /api/reboot` | Restarts |
| `POST /api/storage/format` | Erases the SD card. Refused while a drive is being recorded. |
| `POST /api/ota` | Installs a firmware image sent as the raw request body, then restarts |
| `POST /api/diag/request` | Sends one read request to a control unit and returns its reply: `{"unit": "engine", "data": "22F190"}`, where `unit` is a unit of `/api/units`, an address (`"7E0"`, `"714/77E"`, `"18DA10F1"`) or, as before, `"tx"` and optionally `"rx"`. Without a reply address the first answer from any diagnostic address (600 to 7FF) is taken and named in `from`. Only read services (01, 02, 03, 06, 07, 09, 0A, 19, 22) are sent; anything else is refused with status 403. A refusal by the unit comes back as its code and what it means. |
| `POST /api/report/start` | Starts "Test this car for a profile": `{"plan": "quick"}`, `"standard"`, `"thorough"` or `"everything"`. Only with the ignition on, the engine off and the battery at 12 V or more (`409` with the reason otherwise). |
| `POST /api/report/stop` | Stops it and keeps what it found |
| `POST /api/update/check` | Asks GitHub for the newest release now (needs Wi-Fi with internet) |
| `POST /api/update/install` | Downloads the newest release, checks it against the release's `SHA256SUMS` and installs it, then restarts. Only with the car parked. |
| `POST /api/update/begin`, `/chunk?offset=N`, `/finish`, `/abort` | An update sent by the phone app, for a device without internet: `begin` takes `{"size", "sha256", "version"}` and answers the piece size; each `chunk` is that many bytes in base64; `finish` checks the SHA-256 and that it is CANary firmware, then restarts into it. |
| `GET /api/link` | The Bluetooth pairing code (`code`), how many phones are paired (`phones`), whether the first phone can pair without the code (`open_setup`), and how the link has been doing: how many phones collect drives right now (`collecting`), which phone has CANary (`seat`: `taken`, `phone`, `connected`, `since_s`, how often that changed and how many were `turned_away`), counts since the start, and the last 16 connections (`sessions`: when, how long, bytes each way, requests, and `reason`, why it ended). See [phone-link.md](phone-link.md). |
| `POST /api/link/new-code` | Makes a new pairing code and forgets every paired phone. Not accepted over the Bluetooth link itself. |
| `POST /api/mark` | "Mark this moment": `{"note": "..."}` (optional) puts a marker in the drive being recorded, shown on its charts in Glovebox, and in debug mode's record. `409` when there is neither. |
| `POST /api/codes/clear` | `{"confirm": "clear"}`. Clears stored trouble codes (OBD service 04) and replies with the codes it cleared. Only from the Glovebox phone app, with the ignition on and the engine off: `403` from anywhere else, `400` without the confirmation, `409` when the engine is running or the car refuses. |

### Settings

```json
{
  "device_name": "CANary", "units_imperial": true, "tz_offset_min": -300,
  "wifi":     { "ap_mode": 0, "networks": [ { "ssid": "HomeNet" } ] },
  "glovebox": { "url": "http://192.168.1.20:8080", "vehicle_id": 1, "upload_logs": true,
                "odometer_unit": "mi", "odometer_offset": 0 },
  "vehicle":  { "profile": "auto" },
  "power":    { "sleep_enabled": true, "wake_voltage": 13.3, "sleep_delay_s": 300 },
  "log":      { "enabled": true, "retention_days": 7 },
  "debug":    { "on": false, "until": 0 }
}
```

`power.wake_voltage` is kept between 12.8 and 14.4 V. `wifi.ap_mode` is `0` to run the device's own network only when no known network is in range
and `1` to keep it on. `vehicle.profile` is `auto` or a profile id. `vehicle.profile`, the tuned-engine setting, `glovebox.vehicle_id` and
`glovebox.odometer_offset` belong to the car, not to the device: CANary keeps them for each VIN, and has the right
ones again when it is moved back. `glovebox.odometer_unit`
and `odometer_offset` apply only to a plain LubeLogger server. `debug.on` switches the detailed record
on; it ends by itself at `until` (unix seconds), or after a week when that isn't given.

### Collecting drives

What a phone uses to collect the drives and bring them to Glovebox (see
[phone-link.md](phone-link.md)). Anything else on your network can use it too, for example to copy
drives to a computer.

`GET /api/outbox` lists every drive Glovebox doesn't have yet, newest first (at most 40; `more` counts
the rest):

```json
{ "device": "canary-51m0a7", "fw": "0.8.0", "boot": 12, "uptime_s": 340, "time": 1798000000, "rev": 57,
  "vin": "3VV2B7AX5JM012345", "car": "off", "driving": false, "can_sleep": false,
  "awake_because": "a phone is collecting drives", "wifi": false, "profile": "9e697770", "debug": false, "share": true,
  "drives": [
    { "id": "20261221T170609Z-7313", "start": 1797872769, "duration_s": 1510, "distance_km": 19.4, "raw": 1911204,
      "vin": "3VV2B7AX5JM012345",
      "state": "ready", "enc": "cnz", "size": 181151, "final": true, "crc": "5c1b07aa", "rawcrc": "90ab44d1",
      "held_by": "Pixel 9 3f2", "held_at": 1798000000 } ],
  "more": 0 }
```

- `rev` goes up whenever something in the list changes. `profile` is the hash of the vehicle profile in
  use. `share` is false when **Upload recorded drives** is switched off; the list is then empty.
- `vin` at the top is the car CANary is in now; on a drive it is the car that drive was recorded in (0.10.0).
  `unsure` with it, `true`: unplugged since a VIN was last read, and this car hasn't given one.
- `state` is `recording` (growing), `packing` or `ready`. Only a `final` drive has its checksums: `crc`
  of the packed file, `rawcrc` of the recording inside it (CRC-32). `pct` says how far packing is.
  `enc` is `cnz` for a packed drive, empty for one that goes as it was recorded.
- `held_by` and `held_at`: a phone has all of it and is delivering it. `copying_by`: a phone is copying
  it right now. `uploading`: CANary is sending it over Wi-Fi right now.

| Request | Does |
| --- | --- |
| `GET /api/outbox/file?id=…&from=N&max=M` | A piece of a drive, at most 32 KB, as bytes. The content type says more: `application/octet-stream; enc=cnz; final=1; total=181151`. A drive that is still growing can be read up to where it is. `by=<name>` says who copies it, so another phone takes a different one. |
| `POST /api/outbox/ack` | `{"by": "Pixel 9 3f2", "drives": [{"id": "…", "state": "held"}]}`. `held`: this phone has all of it. `delivered`: Glovebox has it, and CANary may let go of it. |
| `GET /api/checkin` | The check-in as CANary would send it to Glovebox |
| `GET /api/trace?from=N&max=M` | Debug mode's record from memory, from byte `N` on. The first line is `# from=… next=… total=… boot=… now=+ms wall=… on=1`; ask again with `from` set to `next`. The others are `+<ms since the start> <category> <what happened>`. |

### Finding what a control unit answers

`POST /api/discover` with `{"unit": "engine", "from": "F100", "to": "F1FF"}` asks one control unit
for every service 22 identifier in the range, at most 4096 at a time, and only with the ignition on
and the engine off (the reply is `409` otherwise). `unit` takes the same forms as for
`/api/diag/request` (`"ecu"` still works). `GET /api/discover` then reports `running`, `progress`,
`at`, `unit`, `found` (identifier, length and the reply's first 24 bytes in hex), and how many were
`refused` and `no_answer`. It reads only, like everything else.

For a whole car at once, use "Test this car for a profile" (`/api/report`), which searches every
unit it finds.

## Example: the odometer in Home Assistant

```yaml
rest:
  - resource: http://canary.local/api/status
    scan_interval: 300
    sensor:
      - name: Tiguan odometer
        value_template: "{{ value_json.odometer_km | round(0) }}"
        unit_of_measurement: km
        device_class: distance
      - name: Tiguan health
        value_template: "{{ value_json.health.worst }}"
```

The device sleeps when the car is parked, so expect it to be unreachable most of the day.
Glovebox, which the device reports to before sleeping, is the better source for anything that
should always be there.
