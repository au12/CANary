# Changelog

## v0.4.0 — 2026-12-19

Setting CANary up from the Glovebox phone app gets much easier: the first phone pairs without a code,
and the app gives CANary the server address, car and key itself. Also new: mark a moment during a
drive, a used-car check, and fill-up detection. None of it has been tried in a car yet.

### Added
- **Set up from the phone without a code.** For 15 minutes after CANary starts, and only while no
  phone has been paired, the first phone pairs without the 6-digit code, so setting CANary up no
  longer starts with finding its own web page. Every later phone still needs the code (Glovebox hands
  it out once CANary has checked in), and **New code, and forget paired phones** opens the window
  again at the next start. `GET /api/link` says whether it is open (`open_setup`).
- **Mark this moment.** A button on the Live page (and in the phone apps) puts a marker in the drive
  being recorded, with an optional note, so the moment the car did something odd is easy to find on
  the drive's charts in Glovebox. `POST /api/mark`.
- **Check a car.** A page for looking over a car before buying it (linked from Health): VIN, odometer,
  check engine light, stored, pending and permanent codes, codes cleared recently (distance and
  warm-ups since), failed self-tests and the battery, with what is worth asking the seller about.
- **Fill-up detection.** When a drive starts with the tank 15 points or more fuller than the last one
  ended, the drive records a `fillup` event; Glovebox offers to add the fuel record.

## v0.3.0 — 2026-12-17

CANary talks to the Glovebox phone apps over Bluetooth: its pages on the phone in the car, its drives
carried to Glovebox through the phone when there is no Wi-Fi, and an alert with sound the moment a
check turns critical. The SD card becomes optional, and trouble codes can be cleared from the phone
app only, with the engine off, after a confirmation. Nothing here has been tried in a car yet.

### Added
- **Bluetooth for the Glovebox phone app.** The WiCAN Pro advertises a Bluetooth LE service. The
  app shows CANary's pages over it in the car, and when CANary has no Wi-Fi its drives and check-ins
  go to Glovebox through the phone. Pairing uses a 6-digit code from **Device > Phone app**, which
  Glovebox hands to the owner's phone by itself once CANary has checked in over Wi-Fi. See
  [docs/phone-link.md](docs/phone-link.md).
- **Critical findings reach the phone at once.** While a drive is on, a check that turns critical is
  pushed to the connected phone over Bluetooth, once per drive, and the Glovebox app alerts with
  sound, also with the app in the background.
- **The SD card is optional.** Without one, drives are kept in the WiCAN Pro's own 6 MB of flash
  (a few hours of driving) and removed as soon as Glovebox has them. A card is still recommended for
  long trips away from Wi-Fi and the phone.
- **Clearing trouble codes, from the phone app only.** The one thing CANary will ever send that
  changes the car: OBD service 04, only from the Glovebox app, only with the ignition on and the
  engine off, and only after a confirmation on the Codes page. It is refused from the device's own
  web page and never happens on its own. The app adds a note to the car's history in Glovebox.

## v0.2.1 — 2026-12-17

Groundwork for the Glovebox phone app, which can now run CANary's engine with a Bluetooth OBD
dongle. Nothing changes on a WiCAN Pro apart from one small fix.

### Added
- **The engine can run on a phone.** A platform can hand requests to an adapter that does ISO-TP
  itself (an ELM327); the read-only check still runs first, and a test proves writes never reach the
  adapter.
- **`send_odometer` setting.** Leaves the odometer out of check-ins where something else already
  records it (the phone app). On by default.

### Fixed
- **Self-test results in degrees** no longer have a space before the °.

## v0.2.0 — 2026-12-17

CANary learns BMW, reads hundreds more values from both family cars, and explains what every
reading and finding means. It also reads what the car says about itself: its own self-test
results, the conditions saved with a fault, battery health and, on BMWs, how far it is to the next
service. Everything new is tested against a simulated car only; only the 435i's odometer is
confirmed on a real one.

### Added
- **BMW F-series, starting with the N55.** The engine now speaks BMW's way of addressing control
  units, and there are profiles for the 335i and 435i: about 300 engine-computer readings, the
  cluster's odometer, trouble codes from nine control units and six checks (ignition timing
  cylinder to cylinder, misfires, valve timing, low-side fuel pressure, oil pressure,
  transmission temperature).
- **The Tiguan has about 500 more readings:** the eight-speed automatic (torque converter slip,
  gear, fluid temperature, lock-up state), brakes, all-wheel drive, battery management, climate
  and the instrument cluster. Two new checks watch the transmission: fluid temperature, and
  torque converter slip at a steady cruise. Their limits are first values.
- **"What does this mean?"** A **?** beside every reading on the Live page explains it: what it
  measures, what is normal, how this engine run compares, the likely causes with the most common
  first, and what to check first. Findings and trouble codes gain the same "what to check first"
  and how soon. The guide covers 107 readings, every check and the common trouble codes; it works
  offline and lives in `knowledge/`.
- **The car's own tests.** Once a drive, after three minutes, CANary reads the results of the
  tests the engine computer runs on its catalytic converter, oxygen sensors and more (OBD
  service 06). Health lists them against their limits and marks a result that passes but sits
  close to a limit, which is often the first sign of wear, long before a warning light.
- **The conditions when a fault was stored.** For a stored engine code, the freeze frame (engine
  speed, road speed, temperatures, fuel trims at the moment it was set) appears under the code.
- **Battery health.** CANary watches the voltage around each start: the dip while the starter
  turns (the clearest early sign of a weak battery) and, after the car has stood four hours, the
  resting voltage. Two new checks warn before a battery leaves you stranded.
- **The car's service countdown.** On the N55, the car's own oil and spark plug service counters
  are read and sent with each check-in, so Glovebox can keep a reminder in step.
- **"The engine has a tune"** (Device > Vehicle profile). Checks on what a tune raises on purpose
  (boost, ignition timing, knock) then use wider limits, and the drive tells Glovebox it was
  judged that way.
- **Find what a control unit answers** (Device > Advanced). With the ignition on and the engine
  off, CANary asks one control unit for every identifier in a range, reads only, and lists the
  ones that answer: the first step in adding readings for a new car.
- **Readings confirmed on a real car are marked** on the Live page. The first is the 435i's
  odometer.
- **Readings by the hundred.** `tools/obdb_import.py` imports a whole model's readings from the
  OBDb community database as a profile layer. A profile can now hold 1,200 readings.
- **The simulator can be a BMW:** `canary-sim --scenario bmw`. The worn scenario now also has a
  tired catalytic converter and a weak battery.

### Changed
- **The hundreds of imported readings are folded away** on the Live page in one group, and found
  by searching.
- **Releases follow the same model as Glovebox:** CI runs only when the version changes (or by
  hand), and a release is a commit that bumps `firmware/version.txt`.

## v0.1.3 — 2026-11-28

Long-running stability: things that would only show up after weeks or months unattended.
Install it in place of 0.1.2.

- A timeout used on the way to sleep counted in a 32-bit tick that wraps after 49.7 days of
  uptime; going to sleep in the second and a half before that point would have hung for good.
  It now uses the 64-bit timer.
- The device now watches itself: a stuck task, internal memory running low or an SD card that
  stops answering leads to a logged, orderly restart or a fresh mount instead of a silent hang.
  The watching loop is itself under the hardware watchdog.
- Recovery mode reached after repeated crashes (a weak battery browning out while cranking can do
  this) no longer lasts forever: after 15 minutes without a firmware update it starts normally.
- Saved state is written to flash only when it changes: about a tenth as many writes.
- A server that is down is retried after 1, 2, 4, 8, then every 15 minutes, not every minute.
- Deeply nested JSON or expressions are refused instead of exhausting a task's stack.
- More files can be open on the card at once (downloads and charts while recording).
- New: `canary-soak`, months of simulated use in a few minutes (see docs/development.md).

## v0.1.2 — 2026-11-28

Fixes found by fuzzing (feeding the device and Glovebox millions of random and damaged inputs).
Install it in place of 0.1.1.

- Text the device sends is always valid UTF-8. A device name cut off in the middle of an emoji,
  or a VIN with junk bytes in it, used to make every check-in fail.
- Out-of-range numbers in settings, profiles, server replies and trip logs are clamped instead
  of being converted with undefined results.
- Checks ignore impossible values (such as a division by zero) instead of storing them.
- The plain LubeLogger path rounds the odometer down like the dashboard, and never files a
  reading dated 1970 when the clock is not set yet.
- New: fuzzing harnesses in `host/fuzz` (see docs/development.md).

## v0.1.1 — 2026-11-28

Fixes from a full review before the first drive. Install it in place of 0.1.0
(`canary-wican-pro-0.1.1.bin` on the stock **System** tab, or **Device > System** on CANary).

- A drive cut short by a power loss or crash is finished on the next start and uploaded,
  instead of staying on the SD card for good.
- Recording, uploading and clean-up no longer step on each other when they happen at once.
- More than 240 drives on the card: the oldest are removed instead of piling up unseen.
- Wi-Fi: hidden networks, WPA3-only routers, and a captive portal that works with phones
  that add extras to their DNS questions. The rescue network only opens while your Wi-Fi
  settings have never worked, not on every drive.
- Local dates follow daylight saving time (Glovebox tells the device the current offset).
- A request that collides with another module on a busy bus is retried.
- Power page: the unused "sleep below" setting is gone; "wake above" is kept within 12.8–14.4 V.

## v0.1.0 — 2026-11-23

The first public build. It runs and is tested against a simulated car and builds for the
WiCAN Pro, but has not yet completed a drive in a real one. Treat it as a preview: the
standard OBD-II readings follow the published standard, while the Volkswagen-specific ones
come from a community database and are unconfirmed.

**Install:** upload `canary-wican-pro-0.1.0.bin` on the stock firmware's **System** tab under
**Firmware Update**. The stock firmware goes back the same way from CANary's
**Device > System** page. `canary-wican-pro-0.1.0-usb.bin` is for flashing over USB at address
`0x0`. See [docs/install.md](docs/install.md).

### What is in it

- **Health checks while driving:** 13 from standard OBD-II readings (boost, fuel mixture,
  cooling, charging, oil and catalyst temperature) and 8 more for the Volkswagen EA888 Gen 3
  (knock, misfires, cam timing, fuel pressure). Findings by severity, each with its limits, an
  explanation and the usual causes.
- **Trouble codes** from the engine and, on Volkswagen MQB cars, eight more control units,
  with plain descriptions.
- **Live data** with a short history beside every reading.
- **Every drive recorded** to the SD card and charted on the device.
- **Glovebox:** the odometer and every drive are sent whenever the car is on Wi-Fi, and
  Glovebox builds a weekly report. Recordings are deleted from the card a week after they were
  uploaded. A plain LubeLogger server gets odometer records.
- **Vehicle profiles** in JSON that build on each other, chosen from the VIN. Each car is asked
  what it supports.
- **Read-only by construction,** quiet when the car is, asleep when it is parked.
- **A web page on the device** for phone and desktop, light and dark, metric and imperial. No
  app, no cloud.
- **Updates from the page,** a recovery mode, and a flash layout shared with the stock
  firmware so either can replace the other.
- **A simulator** that runs the same engine against a modelled car, and the tests built on it.

### Known gaps

- Not yet run on a car or on the device itself.
- Sleep current not measured.
- Cars without CAN on the diagnostic port are not supported.
