# Changelog

## v0.10.0 — 2026-12-23

A CANary belongs to its car, not to a phone. It knows which car it is in from the VIN, notices when it has been moved, and
talks to one phone at a time, whoever's it is. With Glovebox 0.14 drives always end up in the car they were made with. Update
CANary and Glovebox in any order.

### Added
- **One phone per drive.** The first phone that connects has CANary for as long as it stays. A second one, your passenger's
  say, is told who has it and hangs up, so no drive is copied or sent twice and CANary is never tied up by two phones. A phone
  that is gone for less than a minute keeps its place; after that the next one can step in. "Use this phone instead" in the app
  takes over at once.
- **The drive says whose phone was along,** which Glovebox 0.14 turns into the driver in the mileage log.
- **Eight paired phones** instead of four, the ones used last, for a car with many drivers.

### Changed
- **The VIN is read every time the ignition comes on,** where it used to be read once and kept. After being unplugged, CANary
  doesn't claim to know the car, its odometer, its codes or its fuel level until it has read the VIN again.
- **In another car it starts clean.** It picks the profile for that car, forgets the old car's odometer, codes, freeze frames
  and self-tests, and doesn't take a different fuel level for a fill-up. The profile, the tuned-engine setting, the odometer
  correction and the vehicle number are kept for each car, and are back when CANary is.
- **Every drive carries the VIN it was recorded with** when it is sent, whichever car CANary is in by then.
- **The vehicle number is optional** with Glovebox 0.14, for sending drives over Wi-Fi.
- **A drive someone else is sending holds up nothing.** When a phone has the same drive on its way, CANary leaves it to the
  phone, goes on with the others and looks again later. The same goes for a drive its key may not send.

### Fixed
- Moved to another car, CANary sent the new car's drives with the old car's VIN and odometer until it had been restarted, and
  could report a fill-up that was only another car's tank.

### Not tried on a real car yet
Two phones in one car, and moving CANary. Both were tested with the simulated cars, with both apps' own code and a real
Glovebox.

## v0.9.0 — 2026-12-22

CANary no longer needs a CANary device. The same engine runs in the Glovebox apps for Android and iPhone (0.13) and reads the
car through an ordinary OBD dongle. If you have a WiCAN Pro, little changes; update when it suits you.

### Added
- **A driver for OBD dongles** with an ELM327 command set. It learns what a dongle can do by trying, copes with clones that claim
  more than they know, uses BMW's addressing where the dongle has it, and starts over after a dropped connection without
  losing the drive.
- **A pace for slow connections.** Through a dongle the reading that is most overdue goes first, several go into one request
  where the car allows it, and readings that are compared are asked for together and thrown away if they took over half a
  second. A healthy simulated car gets no false finding at any speed. [docs/dongles.md](docs/dongles.md) has the details.
- **Cars from before CAN** through a dongle: J1850, ISO 9141 and KWP2000, with the standard readings and codes.
- **"Test an OBD dongle"** in the apps' Help and support. It says in plain words what a dongle can do and makes one file to send
  in, with a form for it here. `tools/dongle_report.py` reads the file and writes the entry for `dongles/known.json`.
- `canary-elm`, a simulated dongle on a TCP port, and `canary-sim --dongle`.

### Changed
- Drives read through a dongle say how long each kind of reading is good for (`#hold` in the recording). Glovebox 0.13 reads it;
  older versions judge such drives too strictly.
- CANary's pages inside the app show the dongle and its speed on the About page.

### Not tried on a real car yet
Whole drives through a real dongle. Everything above was tested with simulated ones; the real Veepeak has only read the odometer.

## v0.8.1 — 2026-12-22

Fixes 0.8.0 restarting again and again while a phone was connected, which kept drives from being copied.
If your CANary is in that loop now, see "Getting from 0.8.0 to 0.8.1" below.

### Fixed
- **CANary ran out of memory whenever its settings were asked for,** and restarted: 6 to 30 seconds after
  the phone connected, every time. It read all its vehicle profiles just to list their names, and that
  filled the small internal memory Bluetooth and Wi-Fi depend on. The list is made when the firmware is built
  now, a settings request takes a few milliseconds instead of a second, and everything CANary allocates
  comes from the chip's 8 MB of external memory. At its lowest, 40 KB of internal memory stay free where
  it used to be 1 KB, and about 25 KB more are free all the time.
- **A restart or going to sleep while a drive was being packed could crash,** because the SD card was let go
  of under the task that was using it. Every task is brought to a stop first now. The same goes for formatting
  the card and for a card that is pulled out.
- **One short dip in memory was enough for a restart.** It has to last ten seconds now, and a restart that
  didn't help isn't repeated for 20 minutes. The activity list says how much was free.
- **Planned restarts no longer count towards recovery mode,** nor does going to sleep soon after waking.
  Recovery mode has no Bluetooth, so five restarts in a row left the phone looking for CANary for 15 minutes.
  It lasts 5 minutes now unless someone joins its Wi-Fi network, and the activity list mentions it afterwards.

### Added
- Debug mode's record says how often memory was asked for and not there.
- `tools/memory-rig` runs the engine on an emulated ESP32-S3 with as little internal memory as in the car, and
  fails when anything takes it below 24 KB.

### Getting from 0.8.0 to 0.8.1
Switch the Glovebox app's debug mode off first (it asks for the settings on every connection), then use
**Settings > Update CANary** as usual. If CANary doesn't stay connected long enough, plug it in with its button
held until the light turns purple, join its Wi-Fi network `CANary-XXXX` (password `canary-setup`), open
`http://192.168.4.1` and choose the `.bin` file. That is recovery mode, which 0.8.0's bug doesn't touch.

## v0.8.0 — 2026-12-21

Drives reach Glovebox by themselves, through the phone in your pocket. It collects them over Bluetooth
while you're in the car and delivers them whenever it's online. CANary needs no Wi-Fi, address or key
for that. With the Glovebox 0.12 apps; the update itself installs from the app.

### Added
- **The phone collects the drives.** CANary packs a drive while it records it and the phone copies it as
  it grows, so nearly all of it is on the phone when the engine stops. The phone goes on where it was
  after any drop, checks each copy, and delivers it with its own sign-in, with or without the car near.
- **Up to three phones at once.** Two in one car take different drives. A phone that is connected no
  longer keeps the others out.
- **Debug mode** (Settings > Help and support), off unless you switch it on and off again by itself after
  a week: a detailed record of the radio, the phone link, the uploads, the car's bus and the board,
  with passwords, keys, network names, addresses and the VIN's last six characters left out. The app
  collects it over Bluetooth and puts it beside its own. The support bundle has the newest of it.
- **How the phone link has been doing** (Settings > Phone app): the last connections, how long each
  lasted and why it ended.
- **A crash says what it was.** When CANary crashes, or restarts because a part of it stopped, the activity
  list says why, and the support bundle has where in the code it was, whether debug mode was on or not.
- **Mark this moment** also works while debug mode is on and no drive is being recorded.

### Changed
- **The first phone pairs without a code at any time,** not only in the first 15 minutes after CANary
  starts. Every later phone needs the code, as before.
- **CANary's own Wi-Fi network makes room for the phone.** Wi-Fi and Bluetooth share one radio. While a
  phone is connected, the network CANary opens when it knows none is off, and looking for known
  networks waits until nothing is being copied. (**Always on** still means always on.)
- **CANary says goodbye** before it sleeps or restarts, so the phone knows the car is off instead of
  waiting for a timeout.

### Fixed
- **On some cars no drive ever reached Glovebox through the phone.** The vehicle profile was sent before
  the drives, and one that failed stopped everything behind it. The Tiguan's is 146 KB and the apps threw
  away anything over 64 KB, so it failed every time. A profile that can't be sent holds nothing back now.
- **The phone hung up while a drive was being packed,** which takes the device minutes, and it started
  over the next time.
- **A CANary that hung stayed that way until it was unplugged.** The chip's hardware watchdog was only set to
  print a message. It restarts CANary after a minute now.
- **An answer that came late was taken for the answer to the next question,** and every one after that was
  one behind. Requests are numbered now.
- **A phone that disconnected at the wrong moment could crash CANary:** the request being worked on was
  freed under it.
- **Long answers used up the radio's memory,** so the phone's own messages failed in the middle of them.
- **An update sent by the phone started from the beginning after every drop.** It goes on where it was, and so
  do downloads such as the support bundle. This works for updating from 0.7.0 too.

## v0.7.0 — 2026-12-21

Ready for other cars: settings you can find your way around, updates in one tap, and a test that
finds out what your car can report so it can get a profile.

### Added
- **Update CANary from GitHub.** Settings > Update CANary asks GitHub for the newest release when it
  opens; **Install** downloads it, checks it against the release's SHA256SUMS and that it is CANary
  firmware, installs it to the spare slot and restarts. The car has to be parked. A daily check can
  be switched on; it only asks GitHub for the newest version.
- **Updates through the phone.** With no internet in the car, the same page in the Glovebox app has
  the phone download the release and send it to CANary over Bluetooth, checked the same way.
- **Test this car for a profile.** With the ignition on and the engine off, CANary asks the car
  everything it answers: the standard OBD-II data, which control units are on its diagnostic network
  (every address from 600 to 7F7, 29-bit and BMW-style addressing), what each says about itself, and
  which identifiers each answers. Quick (about 2 minutes), Standard (20), Thorough (an hour) or
  Everything. It only reads, stops if the engine starts or the battery falls below 11.8 V, and saves
  a JSON report to send in a car report. The format is in docs/vehicle-report.md.
- **Help and support.** One support bundle to attach to a problem report (debug info, a snapshot of
  every reading and the device log), each part on its own, and recent drive recordings, as downloads
  in a browser and in the Glovebox app. They leave out passwords, keys, Wi-Fi names, addresses, unit
  serial numbers and the VIN's last six characters.
- **(i) beside every tool** opens the technical detail: what is sent, what comes back, what it means.
- **A browser check** (`tools/ui-check.js`) drives every page in Chrome at phone and desktop sizes,
  in a browser and as inside the app, against two simulators; CI runs it for every release.
  `canary-sim --koeo 1` leaves the simulated car with the ignition on and the engine off.

### Changed
- **Device is now Settings,** laid out like the Glovebox app's: one short grouped list (Wi-Fi,
  Glovebox, phone app, vehicle, units, power, storage, name and password, update, help), each row
  showing its state with a page behind it, and anything that needs doing at the top. Settings save
  the moment they change; there are no Save buttons.
- **Ask a control unit** takes a unit from a list or any address (`7E0`, `714/77E`, `18DA10F1`) and
  finds out where the unit answers from. A unit's refusal is explained in plain words.
- **Live data in the Glovebox app** fetches the list of readings once and then only their values,
  so it keeps up over Bluetooth.

### Fixed
- **The tools did nothing useful in the Glovebox app.** Answers over 64 KB (what this car answers,
  live data, the profile) were dropped by the Bluetooth link and ended in a vague timeout, and some
  requests never reached the device. Any answer now comes in 48 KB parts when it has to, and
  timeouts say what happened.
- **A downloaded drive recording held the full VIN** in its last line. It is masked everywhere in
  the file now, not only in the header.
- **Ask a control unit could answer "Choose a control unit"** when one was chosen: the unit's name
  was read after the request holding it had been freed. The engine tests now also run under
  AddressSanitizer for every release.

## v0.6.0 — 2026-12-21

What else the Tiguan answers, put to work, and drives that upload in a sixth of the time.

### Added
- **Oil level (EA888).** The sump sensor's level (11BA) against the engine's own minimum (11BB),
  the middle of many readings on a steady drive: advisory within 5 mm, warning below it. Before the
  Tiguan's oil change on Dec 19 its oil sat about 15 mm below the minimum; after it, 21 mm above.
- **Battery charge (MQB).** The battery monitor's state of charge at the start of each drive
  (gateway 2A0C): advisory below 60 %, warning below 50 %.
- **Fuel pump effort (EA888).** How hard the engine drives the tank pump (11A4) under load:
  advisory above 90 %. The Tiguan has no low-side pressure sensor, so this is its early warning.
  A pump driven flat out reads 100 % rather than "no value" (new source key `full`).
- **Watched figures.** A check marked `"watch": true` is worked out drive by drive like any other,
  never judged, and listed on its own under **Watched**: misfires counted per cylinder from the
  engine's lifetime counters (the Tiguan's road trip added 8, 9 and 6 on cylinders 2, 3 and 4), the
  engine's estimate of fuel in the oil, battery internal resistance, the cluster's oil wear since
  the oil service, and oil pressure above 3000 rpm on engines that report it.
- **The oil service counter.** The instrument cluster's oil wear (224B) is marked as a counter since
  the service (`"measures": "since"`): not sent as a countdown, and Glovebox 0.10 takes its reset as
  the oil service done and offers to log it.
- **Packed uploads.** For a server that asks (Glovebox 0.10), drives over 32 KB go packed: each
  reading's time as the step from the one before, deflated (sdefl, vendored) as gzip members, about
  a sixth of the bytes. The 22 MB road trip becomes about 3.7 MB, minutes instead of most of an hour
  over the phone's Bluetooth link. The packed copy is made once and kept until the server has it.
- **Readings frozen drive after drive are learned.** A `"moves"` reading whose identifier answers
  one exact figure on three drives in a row, with ten minutes of it each time, is remembered as not
  reported by this car: the next source is tried, or its checks say "not available on this car"
  instead of "not judged" after every drive (the Tiguan's low-side fuel pressure).
- `known(x, fallback)` in expressions, for sums whose parts not every car reports.

### Fixed
- **Misfires per cylinder (EA888).** Cylinders 3 and 4 read from 1148 and 1149 (firing order 1-3-4-2),
  which the OBDb import had labelled as fuel metering and boost readings.
- The OBDb Tiguan readings are refreshed (2f5d4fa), leaving out what the curated profile now reads.

## v0.5.0 — 2026-12-21

What the first real drives taught: thirteen drives of a 2018 Tiguan, including a 480 km and a 360 km
road trip, recorded by 0.3.0 and 0.4.0. Every drive was marked critical because of a sensor that read
a constant 0; the transmission answered the standard requests before the engine, so a dozen standard
readings were never asked for; the clock believed a date in 2110; and a filler in the instrument
cluster's list showed as a trouble code. All fixed, and the profile corrected against the recordings.

### Fixed
- **Standard readings come from the engine.** When several control units answer a standard request,
  CANary now takes the support list of the engine (the profile's `obd` unit, normally 7E8), and asks
  only it. Before, whichever unit answered first decided: on the Tiguan the transmission, so ignition
  timing, intake temperature, fuel trims, intake pressure, fuel level, outside temperature and more
  were never asked for. The device log names the units that answered.
- **A reading that never changes gives no verdict.** A reading marked `"moves": true` in its profile
  (a live measurement: temperatures, pressures, boost) must change at least once during a drive before
  a check measuring it counts. The Tiguan's low-side fuel pressure read 0 kPa for every second of every
  drive (a dead identifier), which made every drive critical and would have sounded the phone's
  critical alert on every drive. Such a check now says "Not judged: Low-side fuel pressure has not
  changed at all this drive" (`stuck` in `GET /api/findings`). Glovebox applies the same rule.
- **A clock that lost its power is no longer believed.** The board's clock came back with a date in
  2110 and CANary used it, so every drive was dated a century ahead and would have stayed that way.
  The clock is now believed only with real digits and a date between 2024 and 2040. Until the phone,
  a browser or the server gives the time, drives are recorded undated against the clock chip's own
  count, and dated correctly the moment the time arrives, also after restarts and sleep. Drives left
  by older firmware with the 2110 date are dated the same way.
- **Filler is not a trouble code.** `FFFF` in a code list (it read U3FFF in the instrument cluster,
  on every drive, with the check engine light off) is skipped.
- **Self-tests "close to a limit" mean it.** 25 of the Tiguan's 39 results were "close", mostly counts
  of 0 "allowed 0 to 65535". A limit at the end of what a result's scaling can hold limits nothing, so
  only real limits count now, and one figure checked against an upper and a lower limit in two results
  is judged against the window they make: 3 of the 39 are close, the rear oxygen sensor on both sides
  of its window and the front oxygen sensor's heater. `GET /api/selftests` gives each result's `uas`, `limits` and `close`, and the page
  says "at most 500 ms" instead of "allowed 0 to 500".
- **Values that mean "no value"** (all bits set, or a temperature colder than -70 °C from a raw 0
  through a kelvin offset) are dropped instead of recorded as 3276.7 °C, 655.35 % or -273 °C.
- The phone link is logged as such ("Phone app connected over Bluetooth"), not as Wi-Fi to "phone".
- "Loaded what this car supports" is logged once per start, not twice.

### Added
- **Pre-ignition check (EA888 Gen 3).** The engine computer counts low-speed pre-ignition events per
  cylinder; the new check reports each drive's rise (advisory from 1, warning above 4). The Tiguan
  logged 5 on the first road trip and 3 on the second, against about one per 1,800 km over its life,
  all during hard acceleration from low speed. Guide entries say what to check first.
- **Fuel used per drive** on the EA888 from the engine computer's own fuel rate (113F), so drives
  carry fuel used and economy. The Tiguan's matched its own per-drive total within 0.2 %.
- **More of the Tiguan works:** manifold pressure actual and commanded (11DA, 11DD) for the boost
  checks, rail pressure actual and commanded (159F, 11D7), barometric pressure (1509), oil
  temperature from 11BD (11BE answered 0 or FFFF), fuel level, fuel trims, distance and warm-ups since
  codes were cleared asked of the engine directly (F4xx). Transmission temperature tries 704E first:
  704F read a constant 106 °C from a cold start, a stored maximum.
- **Imported readings that repeat another one are not recorded twice.** On the Tiguan the same boost
  figure was written twice at full rate (17 % of a 22 MB road-trip recording); a reading decoded the
  same way from the same reply is now shown live but recorded once.
- **Wake and watchdog notes.** After sleeping, the log says why the device woke (button, or the
  battery voltage that woke it), and a watchdog restart says whether it caught the device asleep or
  restarting after waking. Four such restarts in the Tiguan's log could not be told apart before.
- The button blinks cyan three times when pressed, and pressing again while the access point is on
  no longer logs it again.
- `canary-replay`: runs a profile's checks over a recorded drive with the engine's own code, with
  `--alias` for readings recorded under another id. See docs/development.md.

### Changed
- **Misfire check (EA888).** The engine's misfire total counts over its last few thousand turns, so a
  handful now and then is normal; advisory above 8 (was 2), warning above 20 (was 12).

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
