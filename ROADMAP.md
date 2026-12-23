# Roadmap

Where CANary and its Glovebox side are headed, most important first. Nothing here has a date.
Items move up when someone needs them; [say so in an issue](https://github.com/au12/CANary/issues).

## Shipped

- **0.10.0** A CANary belongs to its car: the VIN read at every start, being moved noticed, drives and settings kept by VIN; one
  phone at a time with a clean way to take over; the drive notes whose phone was along; the vehicle number no longer needed.
- **0.9.0** Any OBD dongle: the engine runs in both phone apps and reads the car through an ELM327 dongle; a read schedule for
  slow connections; cars from before CAN; "Test an OBD dongle" for the ones nobody has tried, and a list of known ones.
- **0.8.1** Out of the restart loop: CANary's own memory comes from the external chip, the profile list is made
  at build time, no restart or sleep under a task that is using the card, recovery mode only after real crashes.
- **0.8.0** Drives by themselves: the phone collects them over Bluetooth while they are recorded and delivers
  them itself, up to three phones at once, nothing to set up on CANary; every request numbered and every
  transfer resumed after a drop; debug mode, crash reports and a hardware watchdog that restarts a hung device.
- **0.7.0** Ready for other cars: Settings laid out like the Glovebox app; updates from GitHub in one
  tap, or through the phone; "Test this car for a profile" and its report; Help and support
  downloads with personal details left out; the tools fixed in the Glovebox app.
- **0.6.0** From what else the Tiguan answers: oil level against the engine's own minimum, battery
  charge from the battery monitor, fuel pump effort; watched figures (misfires counted per cylinder,
  fuel in the oil, battery resistance, oil wear since the service); the oil service counter that
  Glovebox 0.10 turns into an offer to log the oil change; packed uploads, about a sixth of the bytes;
  readings frozen drive after drive learned as not reported; misfires on cylinders 3 and 4 corrected.
- **0.5.0** From the Tiguan's first thirteen drives: standard readings from the engine, not whichever
  unit answers first; readings that never change give no verdict (`"moves"`); a clock that lost its
  power is not believed and undated drives are dated later; filler codes skipped; self-test limits
  judged by their scaling; "no value" markers dropped; pre-ignition check; fuel used per drive; boost,
  rail pressure, oil temperature and transmission identifiers corrected; duplicates not recorded
  twice; wake and watchdog notes; `canary-replay`.
- **0.2.0** BMW F-series addressing and the N55 profiles; the Tiguan's full readings from OBDb;
  "What does this mean?" for every reading, check and code; the car's own self-tests, freeze
  frames, battery health and service counters; a tuned-engine setting; the discovery tool;
  readings marked when confirmed on a car.

## 1. Any car, any dongle

The top priority from here on: someone with any car and any dongle should get something useful, and be able to help when they
don't.

- **Whole drives through a dongle on real cars.** 0.9 was tested with simulated dongles; the 435i with the Veepeak is first.
- **Grow the list of dongles** ([docs/dongles.md](docs/dongles.md)) from the reports people send, OBDLink and Vgate first:
  they are the quick ones.
- **OBDLink's own commands** (`ST…`): it can filter and time by itself, which should make it several times faster.
- **Pick checks by what the car has,** so an unknown car with standard readings only shows fewer "not available" lines.
- **Profiles from the reports** of "Test this car for a profile", which works with a dongle too.
- **Wi-Fi dongles for whole drives,** if Android can keep one network for the dongle without losing the others.

## 2. The first real drive

- **Two CANarys, two phones.** Each car has its own now, and either phone may come along: watch that the second phone stays off,
  and that "Use this phone instead" works while driving.

The Tiguan has now recorded thirteen drives (0.3.0 and 0.4.0), and they reshaped the profile. Still to do:

- Confirm on the Tiguan with 0.8: every standard reading arrives from the engine, the clock is dated
  from the phone or Glovebox, drives reach Glovebox through the phone, the boost and rail pressure
  checks give verdicts.
- The Tiguan has no low-side fuel pressure sensor: the engine commands a pressure (11CE, 400 to
  666 kPa) and drives the pump open-loop, and 11C8 answers 0. Its fuel pump effort (11A4) stands in.
  Still open: the knock retard of cylinders 1, 2 and 4 (only 13F4 answers, and it never reads below
  1.9°, so its scaling is in doubt), and which of the oil pressure candidates (177D, 381D, 1503), if
  any, this engine answers. The support file from the next drives settles both.
- Go through **What this car answers** and fix the Volkswagen identifiers that are wrong or
  missing. Compare every reading with a scan tool, at idle and on a drive, and correct the
  scalings.
- Settle what the learned cam offsets do on this engine generation. They are recorded and
  trended; whether they say anything about the timing chain on a Gen 3 engine is an open
  question that only data from real cars answers.
- Check the hardware drivers on the device itself: SD card, clock, light, button, recovery.
- Measure the current drawn while asleep, and move to a deeper sleep if it is not negligible.

## 3. Making it dependable

- **Install from the browser.** A web installer, so a first flash needs a USB cable and
  nothing else.
- **Recording without an SD card.** Keep the current drive in memory and upload it at the next
  Wi-Fi contact.
- **Faster polling on the device.** Ask for several readings in one request where the control unit allows, as 0.9 does through
  a dongle.
- **Profile updates without reflashing.** Fetch new and corrected vehicle profiles from the
  repository.

## 4. Seeing more

- **Trends for the car's own tests and the battery** week to week in Glovebox, not only the latest figures.
- **Fill-ups:** recognise a refuel from the fuel level and offer it to Glovebox as a fuel
  record to complete.
- **Diesels:** soot load, regeneration frequency and duration, EGR.
- **Hybrids and electric cars:** drives that begin without an engine starting, and battery
  state-of-health readings.

## 5. More cars

Help wanted most: **Settings > Test this car for a profile** makes the report a profile is written
from, and anyone can send one.

- More of the Volkswagen group on the existing base: Golf GTI and R, Jetta, Atlas, Audi A3, A4
  and Q5, and the earlier EA888 generations, where the cam adaptation is an established
  indicator of chain stretch.
- **Cars without CAN on the diagnostic port,** through the WiCAN Pro's interpreter chip.
- A place to share profiles and the cars they were confirmed on.

## 6. Glovebox

- **Merge the CANary section into the main line,** with a setting to hide it for vehicles that
  have no device.
- **Backups.** Include CANary's data in Glovebox's built-in backup and restore.
- **Notes on the timeline.** Mark a repair ("diverter valve replaced") so that the trend lines
  show what it changed.
- **From finding to task.** Turn a finding into a reminder or a planned repair in one click.
- **Export.** A drive or a signal as CSV.
- **Home Assistant.** Publish each car's odometer, verdict and findings, so they can be used in
  dashboards and automations without the device being awake.

## 7. Glovebox for people who do not run servers

Today Glovebox is a Docker container, which suits people who already run a home server and
nobody else. CANary is only as approachable as the thing it reports to, so the aim is a
Glovebox that installs like any other program.

**What it has to do**

- Install on Windows, macOS and Linux from an ordinary installer, with nothing else to set up.
  Glovebox needs no separate database by default, so there is nothing to install beside it.
- Run quietly in the background from the tray or menu bar, start with the computer, and open
  in the browser when clicked.
- Keep its data in the user's own folder, say where that is, and back it up on a schedule to a
  place the user picks.
- Update itself.

**What it needs from CANary, and the other way round**

- **No addresses to type.** Glovebox announces itself on the home network, and the device
  lists the servers it can see.
- **No keys to copy.** The device asks to join; Glovebox shows "A CANary on the Tiguan wants
  to connect" and one click approves it.
- **A server that is not always on.** A laptop is asleep when the car comes home. The device
  already keeps every drive until it has been delivered, and waits a week after that before
  freeing the space. What remains is to make "caught up after three days away" look normal on
  both sides rather than like a fault.

**In steps**

1. Self-contained builds for Windows, macOS (Apple silicon and Intel) and Linux, published
   with each release. Unzip, run, browser opens. Data in the user's application-data folder.
2. The tray and menu-bar shell: start at login, open, quit, show the data folder.
3. Installers: a signed installer for Windows, a signed and notarised disk image for macOS, an
   AppImage and a `.deb` for Linux. Then the package managers (winget, Homebrew).
4. Finding and pairing without typing, as above.
5. Scheduled backups and automatic updates.

**An alternative for the same people:** a Home Assistant add-on. Many WiCAN owners already
run Home Assistant, it is always on, and installing an add-on is a few clicks.

## Not planned

- **Anything that writes to the car.** Actuator tests, coding and adaptations are deliberately out
  of reach of this firmware and will stay there. The one exception is clearing trouble codes, from
  the Glovebox phone app only, with the engine off, after a confirmation (since 0.3.0).
- **A cloud service.** Your car's data stays on your network.
