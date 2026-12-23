# How it works

## The parts

```
profiles/            what to ask each car, how to decode it, what to check   (JSON)
firmware/components/canary_core/
                     the engine: bus protocol, polling, checks, drives, sync (portable C11)
firmware/main/       the WiCAN Pro around it: Wi-Fi, web server, SD card, clock, sleep
firmware/web/        the page the device serves
host/sim/            the same engine on a desktop, against a modelled car
host/tests/          automated checks that run the engine through whole drives
```

The engine knows nothing about ESP32s. It talks to the outside through one small interface
(send a CAN frame, read the clock, make an HTTP request, store a value), so exactly the same
code runs on the device, in the simulator and in the tests.

## Talking to the car

**Finding it.** CANary sends one standard request at 500 kbit/s and, failing that, 250 kbit/s,
with 11-bit and then 29-bit identifiers. Whatever the car answers is remembered for next time.
If nothing answers, the car is taken to be off and left alone.

**Identifying it.** It reads which standard readings the car supports and its VIN, then picks
a vehicle profile: the one whose VIN patterns match with the highest priority, or the one
chosen under **Settings > Vehicle**.

**Knowing when it is another car.** CANary reads the VIN every time the ignition comes on, not once. If it was
unplugged in between, it takes nothing for granted until then: no odometer, no codes and no fuel level from
before, since they may be another car's. When the VIN is a different one it says so in the activity list, picks
the profile for the new car, forgets what belonged to the old one, and brings back the settings it had for this
car if it has been here before. A changed VIN has to be read twice to be believed. Every drive carries the VIN it
was recorded with, so drives that are still waiting go to the right car wherever CANary is by then.

**Learning what it answers.** A profile lists more requests than any one car will answer.
Each is tried; one the car refuses or ignores is dropped. The result is stored, so later
drives start at full speed. A reading can name several places to get the same value, most
specific first, and the first one that works is used.

**Polling.** Readings are sorted into rates: *fast* (as often as the bus allows, in turn),
*medium* (every second), *slow* (every 10 seconds), *rare* (every minute) and *once*. A
request the car has not answered within 160 ms is given up on and retried later. A reading
that has not been refreshed within its shelf life (5 seconds for fast and medium, 30 for slow,
3 minutes for rare) counts as unknown rather than as its last value.

**Trouble codes** are read when a drive starts and every ten minutes: stored, pending and
permanent codes from the engine, and the stored and pending codes of every other control unit
the profile lists.

**Through an OBD dongle** the same engine runs in the phone, and everything above goes more slowly: how it makes do is in
[dongles.md](dongles.md#how-a-slow-connection-is-used).

## Read-only, by construction

Every request passes through one function that sends it only if its service is on this list:

| Service | What it reads |
| --- | --- |
| 01, 02 | Current readings and freeze frames |
| 03, 07, 0A | Stored, pending and permanent trouble codes |
| 06, 09 | Self-test results; VIN and calibration IDs |
| 19 | Trouble codes of a control unit (UDS) |
| 22 | A reading by identifier (UDS) |

Clearing codes, actuator tests, coding, adaptation and programming are different services and
cannot be sent, whatever a profile or the **Advanced** page asks for.

## Staying out of the way

| The car is | CANary |
| --- | --- |
| Running | Polls at full rate, runs the checks, records |
| Ignition on, engine off | Polls for 3 minutes, then one heartbeat request every 2 seconds, and nothing at all after 15 minutes. Opening the web page keeps full polling going while you look. |
| Stopped at a light with start-stop | Keeps the drive open for up to 5 minutes |
| Not answering | Stops asking. It looks again only when the battery voltage shows the alternator is charging. |

## Checks

A check is a few lines in a profile:

```json
{
  "id": "boost_under_target",
  "title": "Boost pressure",
  "alert": "Boost below target",
  "when": "accel_pedal > 60 && rpm > 2000 && boost_target > baro + 35",
  "needs": "hard acceleration above 2000 rpm",
  "value": "boost_target - boost_actual",
  "stat": "p90", "settle_s": 2, "min_time_s": 6, "unit": "kPa",
  "levels": [ { "severity": "critical", "gt": 35 }, { "severity": "warning", "gt": 20 }, { "severity": "advisory", "gt": 12 } ]
}
```

Twice a second the engine evaluates `when`. Once it has held for `settle_s`, `value` is added
to the check's statistic. When the conditions have held for `min_time_s` in total, the
statistic is compared with the levels. Until then the check says what it is waiting for and
how much it has seen. If a reading the check needs is one the car does not report, the check
is marked not available.

Using a statistic over the right conditions, rather than a momentary value, is what keeps the
findings calm: one gear change does not raise a boost warning, and an engine that is still
cold is not judged on its fuel trims.

Checks start afresh with every drive. The device's Health page shows the latest drive;
Glovebox combines the week.

## What the car says about itself

Besides live readings, CANary reads what the car keeps about itself, each at a moment when it
costs the car nothing:

- **Self-tests (OBD service 06).** Three minutes into a drive, once per drive, it asks which
  results the engine computer has and reads each: catalytic converter efficiency, oxygen sensor
  response, EGR and more, each with the limits the maker set. A result that passes but sits within
  a tenth of its range from a limit is marked: that is often how a tired catalytic converter shows
  up months before the warning light.
- **Freeze frames (service 02).** After a stored engine code is first read, it reads the
  conditions saved with it: engine speed, road speed, load, temperatures and fuel trims.
- **Battery health.** The adapter samples the supply voltage five times a second while the car is
  off and the ignition is coming on. When the engine starts, the lowest point of the dip is the
  starting voltage, and the highest reading in the seconds before is the resting voltage, counted
  only if the car stood four hours or more (before that the battery still holds surface charge).
- **Service counters.** A profile can mark readings as the car's own service countdown (BMW's oil
  and spark plug service). They go to Glovebox with each check-in.

## Drives

A drive begins when the engine starts and ends when the ignition goes off. Everything the car
reports during it is written to one text file on the SD card, each reading with its time. A
reading that has not changed is written again only now and then, which keeps a twelve-minute
commute around half a megabyte. The file is flushed every five seconds, so pulling the
device out loses at most that. Drives shorter than 20 seconds are discarded.

When a drive ends, a small summary is written next to it: distance, duration, fuel used,
every check's verdict and the trouble codes seen. The format of both files is in
[log-format.md](log-format.md).

## Syncing

Drives reach Glovebox in two ways, and either is enough.

**Through a phone** with the Glovebox app: the phone copies them over Bluetooth while it is in the car,
the current one as it is being recorded, and delivers them with its own sign-in whenever it is online.
One phone has CANary at a time, and the drive notes which. How that works is in [phone-link.md](phone-link.md).

**Over Wi-Fi**, on its own: when the device joins a known network, and again whenever a drive ends in
range:

1. It asks the server what it is. Glovebox answers that it speaks CANary. A plain LubeLogger
   server gets odometer records through its standard API and nothing more.
2. It checks in with the odometer reading and its state. Glovebox records the odometer.
3. It uploads the vehicle profile if the server does not have it. One the server won't take is left
   for later; it never holds back the drives.
4. It uploads each drive not yet on the server, 64 KB at a time. A lost connection resumes
   from where the server says it stopped. One that a phone is sending already is left to it.

Which car a drive belongs to is in its VIN, not in who sends it: see
[server-protocol.md](server-protocol.md#which-car-it-is).

A week after a drive was uploaded (configurable under **Settings > Storage**), its raw file is
deleted from the card. If the card runs nearly full before that, the oldest recordings go
first, uploaded ones before the rest.

The clock comes from the WiCAN Pro's battery-backed clock, corrected by network time, by the
server's reply, or by your browser the first time the page is opened. A drive recorded before
the device ever knew the time is dated once it does.

Nothing is sent anywhere except your own server, by CANary or by your phone. There is no account and
no telemetry that leaves the house: debug mode's record (below) stays on the device until you save it
or a phone of yours collects it.

## Debug mode

**Settings > Help and support > Debug mode** records in detail what the radio, the phone link, the
uploads, the car's bus and the board are doing, for finding out why something went wrong. It is off
unless switched on, costs nothing while it is off, and switches itself off after a week. The Glovebox
app's own debug mode switches it on with it, and one report from the app then holds the phone's side,
CANary's side and the server's side of the same moments.

The record is a line per event: milliseconds since the start, a category (`ble`, `link`, `outbox`,
`http`, `net`, `car`, `pwr`, `sys`) and what happened. The newest 192 KB are kept in memory and copied to
storage a few times a minute, up to 4 MB on a card, so what led up to a crash is still there after the
restart. Passwords, keys, the pairing code, network names, the Glovebox address and the VIN's serial
part never go into it.

## Staying up

CANary is meant to run for years without attention, so it watches itself. Each task notes when it
last went round its loop; if the vehicle task stops for three minutes, or the network task for ten
(not counting an upload that is still moving), the device writes the reason to its log, finishes the
drive being recorded and restarts. The loop doing that watching is itself under the chip's hardware
watchdog, which restarts the chip when it stops for a minute. It also restarts if internal memory
runs low: after ten seconds of next to none, otherwise once the car is parked, and not again within 20
minutes if that didn't help. An SD card that stops
answering (pulled out, or failing) is let go and mounted again when it is back. Five crashes within
a minute and a half of starting put it in recovery mode, which only offers Wi-Fi and the firmware
update page: no phone can connect over Bluetooth then. After 5 minutes it tries a normal start again (15
when someone has joined its network), so a weak battery that browns out while cranking cannot leave it
stuck there. Restarts that were asked for, and going to sleep, are not crashes and don't count. Before any
restart or sleep the tasks that use the card are brought to a stop, so it is never let go of under them.

Internal memory is the scarce part: the chip has some 300 KB, the radios, the tasks' stacks and the drivers
can use no other, and about 70 KB of it stay free in the car. What CANary's own code allocates comes from the
8 MB of external memory instead, whatever its size (`firmware/components/cn_mem`). Settings and state are written to flash
only when they change.

When it does crash, or restarts because a task stopped, it says so afterwards: what went wrong, in which
task and where in the code, with the newest lines of debug mode's record if that was on. The chip keeps
this in a corner of memory that a restart leaves alone; the next start puts it on storage and a line in
the activity list. The last two are part of the support bundle and of the Glovebox app's report, whether
debug mode was on or not.

## Sleep

Parked, CANary waits five minutes, finishes any upload, then turns off Wi-Fi, puts the board's
other chips to sleep and dozes, waking for a moment every two seconds to look at the battery
voltage. It restarts when the voltage rises the way it does when an alternator starts
charging (above 13.3 V after having been lower, or a jump of 0.6 V), or when the button is
pressed. If the battery falls below 11.6 V it goes to sleep straight away. The thresholds are
under **Settings > Power and sleep**.

On a board that cannot measure the battery, CANary cannot tell when to wake and so does not
sleep; power such a board from a switched supply.

## In Glovebox

Glovebox keeps the raw file of every drive and runs the profile's checks over it again with
its own implementation of the same rules. A week's verdict comes from the week's drives taken
together, so checks that rarely get enough from one commute still reach a verdict. The two
implementations are held together by shared test vectors and by a recorded drive that both
must judge the same way. See [server-protocol.md](server-protocol.md) and Glovebox's
[docs/canary.md](https://github.com/au12/glovebox/blob/CANary/docs/canary.md).
