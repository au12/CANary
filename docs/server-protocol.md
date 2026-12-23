# Server protocol

What the device sends to a server, for anyone who wants to receive it with something other
than Glovebox. Glovebox's side is described in its
[docs/canary.md](https://github.com/au12/glovebox/blob/CANary/docs/canary.md).

The device is always the client. It talks to exactly one server, the one entered under
**Settings > Glovebox**, over HTTP or HTTPS. With HTTPS the server's certificate must chain to a
public certificate authority.

## Authentication

If an API key is set, every request carries it in an `x-api-key` header. A server may answer a
missing or wrong key with `401`, `403`, or a redirect to its login page; the device reports
all three to the user as a key problem and does not follow the redirect.

## Which car it is

A CANary stays in its car, whoever drives it and whichever phone brings its drives. It can still be moved,
so what decides where something belongs is the VIN it reads from the car every time the ignition comes on:

- The check-in carries `vin`, the car the device is in now. Each drive carries the VIN it was recorded
  with, in the recording itself and as `vin=` with every request about it. That can be another one: a drive
  recorded in the last car may be sent from the next.
- After the device has been unplugged it doesn't know which car it is in until it has read the VIN again.
  Until then the check-in says `"unsure": true`, with an empty `vin` and no odometer reading.
- `vin=-` on a drive means that the car gives no VIN and never did. `vin=?` means that this car gives none
  although the one before did: the device was moved, and nobody can say where to from the VIN.
- `vehicleId` is the number someone entered on the device. A server that goes by the VIN needs it only for
  a car that gives none. From 0.10.0 it can be left empty (`0`) when the server says `routes_by_vin`.

Glovebox does this from 0.14. When the VIN is in nobody's garage, it keeps the drives apart and offers to
add the car.

## A sync

A sync runs when the device joins Wi-Fi, when a drive ends, on **Sync now**, and every
fifteen minutes while the device stays connected. After a failure it tries again a minute
later.

```
GET  /api/canary/hello
POST /api/canary/checkin?vehicleId=N
PUT  /api/canary/profile?hash=H                  only if the server lacks the profile
GET  /api/canary/trips/{id}/status?vehicleId=N   for each drive not yet uploaded
POST /api/canary/trips/{id}/chunk?…              repeated until the drive is complete
```

### `GET /api/canary/hello`

A reply with status 200 whose JSON contains the key `canary_api` means the server implements
this protocol:

```json
{ "canary_api": 1, "server": "Glovebox", "version": "0.14.0", "routes_by_vin": 1 }
```

`routes_by_vin` says that the server works out the car from the VIN.

Anything else and the device checks whether the server is a LubeLogger: it asks
`GET /api/vehicle/odometerrecords/latest?vehicleId=N` and, if that works, adds an odometer
record through `POST /api/vehicle/odometerrecords/add` whenever the reading has gone up. No
drives are uploaded in that mode.

### `POST /api/canary/checkin?vehicleId=N`

The body describes the device and the car as they are now. A server uses what it understands.

```json
{
  "device": "canary-51m0a7", "name": "CANary", "fw": "0.1.0", "board": "wican-pro",
  "vin": "3VV2B7AX5JM012345",
  "profile": { "id": "vw-tiguan-mk2", "name": "Volkswagen Tiguan (2018+, 2.0 TSI)", "hash": "9e697770" },
  "odometer_km": 165766.4, "odometer_time": 1795409950,
  "battery_v": 12.6, "state": "off",
  "time": 1795412906, "tz_offset_min": -300,
  "pending_trips": 1,
  "storage": { "total": 31914983424, "free": 31902400512 },
  "worst": "warning", "mil": false,
  "findings": [ … ], "dtcs": [ … ]
}
```

`odometer_km` is always kilometres; `odometer_time` is when it was read. `findings` and
`dtcs` have the same shape as in a drive's [summary](log-format.md#the-summary-json); a stored engine
code may carry `frame`, the conditions when it was set.

Since 0.2.0 the check-in can also carry, when the device has them:

| Field | Meaning |
| --- | --- |
| `selftests`, `selftests_time` | The car's own self-test results (OBD service 06): `name`, `value`, `min`, `max`, `unit`, `passed`, plus `mid` and `tid`; since 0.5 also `uas`, `limits` and `close` (see [device-api.md](device-api.md)) |
| `battery` | `rest_v` (before the last start, after standing four hours or more), `crank_v` (lowest while starting), `off_h` (how long it stood) |
| `service` | The car's own service counters: `item` (`oil`, `spark_plugs`), `name`, and `km` and/or `days` left; negative is overdue |
| `unsure` | `true` (0.10.0): the device was unplugged since it last read a VIN. `vin` is empty and `odometer_km` 0 until it has read this car's |

A drive's recording has a `selftests` event with the same results when they were read on that drive.

Reply:

```json
{ "ok": true, "have_profile": false, "time": 1795412906, "tz_offset_min": -300,
  "odometer": { "recorded": true, "value": 103002, "unit": "mi" } }
```

| Field | Meaning |
| --- | --- |
| `have_profile` | `false` asks the device to upload the profile named in the check-in |
| `time` | The server's clock in Unix seconds. The device also reads the `Date` header. Either sets the device's clock if it has none. |
| `odometer` | What the server did with the reading, shown to the user |
| `tz_offset_min` | Optional. The server's offset from UTC today, in minutes. Sent only by a server that knows its time zone; the device adopts it, which keeps local dates right across daylight saving changes. |
| `packed_uploads` | Optional. `1`: the server takes packed drives (below). |
| `vehicle_id`, `vehicle` | Optional (0.10.0). The number and name of the vehicle the server filed this under. The device keeps the number for this VIN, so it is right for older servers too. |
| `new_car` | Optional. No vehicle has this VIN: `id`, `vin` and what the server makes of it as `name`. |
| `moved_from` | Optional. The device was in another car before: `vehicle_id` and `vehicle`. |

When the engine runs in a phone app with an OBD dongle, the check-in also has the `dongle` object of
[`GET /api/status`](device-api.md#get-apistatus) and `phone`, that phone's name (0.10.0), and the device's id
begins with `phone-`.

### `PUT /api/canary/profile?hash=H`

The body is the resolved vehicle profile as JSON. `H` is the FNV-1a 32-bit hash of the body,
as eight hex digits; it is the hash named in check-ins and in every recording's header, so a
server can keep several versions side by side.

### `GET /api/canary/trips/{id}/status?vehicleId=N&device=D&vin=V`

```json
{ "ok": true, "received": 65536, "complete": false }
```

`received` is how many bytes of this drive's recording the server holds. The device continues
from there.

### `POST /api/canary/trips/{id}/chunk?vehicleId=N&offset=O&total=T&crc=C&device=D&start=S&vin=V`

The body is the next piece of the recording, raw (`application/octet-stream`).

| Parameter | Meaning |
| --- | --- |
| `offset` | Position of this piece in the recording |
| `total` | Size of the whole recording |
| `crc` | CRC-32 of this piece (polynomial 0xEDB88320, as in zlib), in hex |
| `device` | The device's id |
| `vin` | The VIN the drive was recorded with, `-` or `?` (0.10.0; see [Which car it is](#which-car-it-is)) |
| `phone` | Only when a phone brings it: its name towards CANary |
| `start` | The drive's start time in Unix seconds, `0` if unknown |

Reply, as for the status request. If `offset` is not where the server is, it changes nothing
and says where it is; the device carries on from there. The piece that makes `received` reach
`total` completes the drive. The device sends pieces of 64 KB.

Uploading the same drive again is harmless: a server that already has it answers
`"complete": true` straight away.

**Two that send the same drive.** A phone may have copied a drive that CANary is sending over Wi-Fi, or two
phones may hold it. The first piece gives its sender the drive for a minute and a half after its last piece;
anyone else gets

```json
{ "ok": false, "code": "busy", "by": "Pixel 9 3f2", "retry_s": 74, "received": 262144 }
```

with status `409` for the status and the chunk request, goes on with other drives and asks again after
`retry_s` seconds. By then the drive is usually complete.

**A drive of someone else's car** on the same server is answered with `403` and `"code": "not_yours"`. The
device leaves that drive for an hour and goes on with the others.

### Packed drives

A server that puts `"packed_uploads": 1` in its check-in reply takes long drives packed, about a
sixth of the bytes, which matters most when the drive goes through the phone's Bluetooth link.
The device packs a recording larger than 32 KB once, keeps the packed copy until the server has
all of it, and adds to the status and chunk requests:

| Parameter | Meaning |
| --- | --- |
| `enc` | `cnz` |
| `rawsize` | Size of the recording itself, in bytes |
| `rawcrc` | CRC-32 of the recording itself, in hex |

`offset`, `total` and `crc` then count the packed bytes. The packed form is the recording with the
time of every data line (`<ms> <reading> <value>`) written as the step from the data line before
(the first from 0), every other byte unchanged, deflated in pieces that are each a complete gzip
member, one after another: any gzip reader reads them as one stream. To unpack, add the steps back
up. The result must have `rawsize` bytes and the CRC `rawcrc`; a server that gets anything else
answers 422, and the device then sends drives unpacked until it restarts. The same drive may
arrive packed after an unpacked start or the other way round; a server keeps the two apart.

## Errors

Any reply that is not a 200 with the expected JSON ends the sync. The device shows the reason
under **Settings > Glovebox**, keeps everything, and tries again at the next opportunity.

## After the upload

The device notes when each drive was fully uploaded. After the number of days set under
**Settings > Storage** (seven by default) it deletes the recording from the card and keeps the
summary.
