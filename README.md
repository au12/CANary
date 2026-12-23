<p align="center">
  <img src="canary-icon.png" width="112" alt="CANary icon">
</p>

<h1 align="center">CANary</h1>

<p align="center">The canary in the coal mine for your engine.<br>Open firmware for the MeatPi WiCAN Pro, and an engine that also runs in a phone with an ordinary OBD dongle. It watches a car's health on every drive, keeps its odometer up to date in <a href="https://github.com/au12/glovebox">Glovebox</a> and turns what it records into a weekly report.</p>

![Health page on the device](docs/screenshots/device-health.png)

<table>
  <tr>
    <td width="25%"><img src="docs/screenshots/mobile-health.png" alt="Health on a phone"></td>
    <td width="25%"><img src="docs/screenshots/mobile-finding-dark.png" alt="A finding explained, dark mode"></td>
    <td width="25%"><img src="docs/screenshots/mobile-live-dark.png" alt="Live data on a phone"></td>
    <td width="25%"><img src="docs/screenshots/mobile-trip.png" alt="A recorded drive on a phone"></td>
  </tr>
</table>

![Live data](docs/screenshots/device-live-dark.png)

> **Where this stands.** CANary runs in a 2018 Volkswagen Tiguan 2.0 TSI, the development car, and the profile has been reworked from its recorded drives since 0.3. Every other car is untested on the road: the generic OBD-II checks follow the published standard, and the BMW N55 profile has only its odometer confirmed on a real car. That is what help is most wanted for: [test your car](#help-add-your-car) and send the report.

## What it does

Most engine problems show up in the data long before a warning light does: boost that no longer reaches its target, fuel trims creeping up, one cylinder pulling timing, cam timing drifting. A scan tool shows those numbers if you know to look. CANary looks on every drive and tells you in plain language.

- **Health checks while you drive.** Each check watches one thing under the conditions where it means something (boost only under hard acceleration, fuel trim only on a warm engine) and needs enough of those conditions before it gives a verdict. Findings are ordered by severity, and each one shows where the reading sits against its limits, what it means and the usual causes.
- **Trouble codes from every control unit** the car's profile covers, not only the engine: stored, pending and permanent, with a plain description.
- **Live data.** Every reading the car reports, grouped, with a short history beside each.
- **"What does this mean?"** Tap **?** beside any reading for what it measures, what is normal, how
  your car compares, the likely causes and what to check first. It works offline. See
  [knowledge/README.md](knowledge/README.md).
- **What the car says about itself.** The engine computer's own self-test results against their limits (a pass that sits close to a limit is often the first sign of wear), the conditions saved with a fault, battery health around each start, and on BMWs the car's own service countdown.
- **Every drive recorded** to the SD card: all readings, as fast as the car answers. Open a drive on the device to chart any of them.
- **Glovebox keeps the long view.** Your phone collects the drives and the odometer over Bluetooth while you're in the car and brings them to Glovebox, now or as soon as it's online; with your Wi-Fi in range the device sends them itself. Glovebox analyses them again and builds a weekly report with trends. A week after a drive is safely there, the device frees the space.
- **Its own web page, no cloud.** Open `http://canary.local` from a phone or a computer, or use the [Glovebox](https://github.com/au12/glovebox) phone app over Bluetooth in the car. Your data goes to your own server and nowhere else; the only outside address is GitHub, when you ask for a newer version.
- **Says what's wrong with itself, too.** Help and support has one file with what is needed to find a problem, and a debug mode (off unless you switch it on) that records in detail what the radio, the uploads and the car's bus are doing.
- **Looks after the car.** It only ever reads, goes quiet when the car does, and sleeps when parked.

## What it checks

Thirteen checks need nothing but standard OBD-II and run on any car that reports the readings they use. Eight more come with the Volkswagen EA888 profile. A check a car cannot support is listed as not available rather than guessed at.

| | Checks |
| --- | --- |
| **Boost** | Boost below target (leaks, diverter valve, wastegate), boost above target, intake air much hotter than outside (intercooler) |
| **Fuel mixture** | Lean or rich at idle (vacuum leaks, injectors), lean or rich under load (fuel delivery), banks that disagree |
| **Ignition** | Knock retard under load, one cylinder knocking more than the rest, misfire counts per cylinder |
| **Valve timing** | Learned cam offsets on the intake and exhaust side (how a stretching timing chain shows up on earlier EA888 engines; see the note in [the reference](docs/checks.md#intake-cam-adaptation)), cam timing not following its target |
| **Fuel delivery** | High-pressure rail below target, low-side pressure low |
| **Cooling and oil** | Running hot, slow to warm up (thermostat), oil temperature |
| **Electrical** | Charging voltage low, charging voltage too high, battery sagging while starting, battery low after standing |
| **Exhaust and self-tests** | Catalyst temperature, trouble codes cleared recently |

Every limit, the driving conditions each check waits for and where the numbers come from are in [docs/checks.md](docs/checks.md).

![A recorded drive](docs/screenshots/device-trip.png)

## The weekly report in Glovebox

The device judges one drive at a time. [Glovebox](https://github.com/au12/glovebox) (a self-hosted vehicle maintenance tracker, a drop-in replacement for LubeLogger) keeps every drive and looks at the week: a verdict in plain words, what is new or getting worse, each finding against its limits with a trend over the past weeks, and every drive by day with the raw recording behind it. It prints as a report you can hand to a mechanic.

![Weekly report in Glovebox](docs/screenshots/glovebox-report.png)

<table>
  <tr>
    <td width="24%"><img src="docs/screenshots/glovebox-mobile-report.png" alt="Weekly report on a phone"></td>
    <td width="24%"><img src="docs/screenshots/glovebox-mobile-findings-dark.png" alt="Findings on a phone, dark mode"></td>
    <td width="52%"><img src="docs/screenshots/glovebox-print.png" alt="The report as it prints"></td>
  </tr>
</table>

Without Glovebox the device still does everything on its own page. Pointed at a plain [LubeLogger](https://github.com/hargata/lubelog) server it keeps the odometer records up to date and leaves it at that.

## Supported cars

| Profile | Covers | Status |
| --- | --- | --- |
| Generic OBD-II | Any car with OBD-II over CAN: every car sold in the US since model year 2008, and most European cars from the mid-2000s on. The car is asked which standard readings it supports. | Follows SAE J1979. Tested against the simulator. |
| Volkswagen Tiguan (2018+, 2.0 TSI) | Everything above, plus about 500 readings imported from OBDb (automatic transmission, brakes, all-wheel drive, battery management, climate), EA888 Gen 3 engine readings (per-cylinder knock and misfires, cam adaptation, rail and low-side fuel pressure, boost target), the instrument cluster's odometer and trouble codes from nine control units. Chosen automatically from the VIN. | The development car. Identifiers from the OBDb community database; on-car confirmation in progress. |
| Other Volkswagen, Audi, Škoda and SEAT on the MQB platform | Control-unit addresses, odometer and trouble codes from the shared MQB profile, with generic engine checks. | Untested. |
| BMW 335i and 435i (F30, F32, F36) with the N55 | Everything in the generic profile, plus about 300 engine-computer readings (per-cylinder ignition timing and misfires, oil pressure and temperature, cam positions, rail and low-side fuel pressure, the battery sensor), the instrument cluster's odometer and trouble codes from nine control units. Six checks of its own. | Since 0.2.0. Runs against a simulated car. The odometer identifier is confirmed on a 2016 435i; nothing else is. |
| Other BMW F-series | Control-unit addresses, odometer and trouble codes from the shared base, with generic engine checks. | Untested. |

A car is described by a profile: a JSON file that lists what to ask for, how to decode the answer and what to check. Profiles build on each other, so a new model usually needs a few lines. See [docs/profiles.md](docs/profiles.md).

## What you need

The short way: an OBD dongle with Bluetooth and the [Glovebox](https://github.com/au12/glovebox) phone app. The app runs the same engine and reads the car through the dongle while you drive. It is slower and needs the phone in the car. Which dongles, what they can't do, and how to send in one nobody has tried: [docs/dongles.md](docs/dongles.md).

For everything on this page, a device of its own:

- A MeatPi WiCAN Pro (the OBD-II adapter behind the open [wican-fw](https://github.com/meatpiHQ/wican-fw) project). The older WiCAN with the ESP32-C3 is not supported: it has neither the memory nor the SD card slot.
- A microSD card, recommended. Any size from 4 GB; a 32 GB card holds years of driving. Without one, CANary keeps drives in its own 6 MB of flash (a few hours of driving) until Glovebox has them.
- For the Glovebox side: the Glovebox app on a phone that rides along, or Wi-Fi that reaches where the car is parked. Either is enough.

There is also an experimental build for a bare ESP32-S3 board with a CAN transceiver. See [docs/hardware.md](docs/hardware.md).

## Install

1. Download `canary-wican-pro-<version>.bin` from the [latest release](https://github.com/au12/CANary/releases).
2. Plug the WiCAN Pro into the car, join its Wi-Fi network and open its configuration page.
3. On the **System** tab, under **Firmware Update**, choose the file and click **Update**.
4. After about a minute the device restarts as CANary. Join the network `CANary-XXXX` (password `canary-setup`) and open `http://192.168.4.1`.
5. With the Glovebox app, that's it: set CANary up from the phone (below). Without it, add your home Wi-Fi under **Settings > Wi-Fi**; the page is then at `http://canary.local` whenever the car is home.

Updates after that take one tap: **Settings > Update CANary** asks GitHub for the newest release and installs it, over CANary's own Wi-Fi or, without internet in the car, through the Glovebox phone app.

CANary uses the same flash layout as the stock firmware, so you can go back the same way: install MeatPi's firmware file under **Settings > Update CANary > Install a file**. Flashing over USB, recovery mode and what the button and the light do are covered in [docs/install.md](docs/install.md).

## Connecting Glovebox

The easy way is the Glovebox phone app: in the car with the ignition on, **Settings > Car device > Add a device**, then tap it. The app works out which car it is in from the VIN and checks that Glovebox hears from it. After that the phone connects by itself in the car, collects every drive and brings it to Glovebox, with or without internet on the way. CANary needs no Wi-Fi, address or key for that. How it works is in [docs/phone-link.md](docs/phone-link.md).

A CANary belongs to its car, not to a phone. Whoever drives, their phone is only the way out: one phone has CANary at a time, the first that connects, and every drive goes to the car whose VIN it was recorded with. Move CANary to another car and it notices by itself; if that car isn't in Glovebox yet, Glovebox (0.14) offers to add it.

Without the app:

1. Run Glovebox (`ghcr.io/au12/glovebox`) and turn on **Admin > CANary**.
2. Open the vehicle in Glovebox and choose **CANary**, then **Settings**. The page shows three values: the server's address, the vehicle number (only for a car that gives no VIN) and, if your Glovebox has a login, a key it makes for you.
3. Enter them on the device under **Settings > Glovebox**.

The device checks in within a minute, and again every time it joins Wi-Fi.

![Settings on the device](docs/screenshots/device-settings.png)

<table>
  <tr>
    <td width="33%"><img src="docs/screenshots/mobile-settings.png" alt="Settings on a phone"></td>
    <td width="33%"><img src="docs/screenshots/mobile-update.png" alt="Updating from GitHub"></td>
    <td width="33%"><img src="docs/screenshots/mobile-test-car.png" alt="Testing a car for a profile"></td>
  </tr>
</table>

## It only reads

The diagnostic port can do more than read: it can clear codes, run actuators and reprogram control units. CANary's lowest layer refuses every request that is not on a short list of read-only services, so no profile, no setting and no bug above it can send anything else. It also keeps to itself:

- When the car stops answering, CANary stops asking. It does not probe a sleeping car.
- With the ignition on and the engine off it polls for three minutes, drops to a heartbeat, and is silent after fifteen, so it never keeps control units awake.
- Parked, it finishes uploading, then sleeps until the battery voltage shows the engine has started.

The details are in [docs/how-it-works.md](docs/how-it-works.md).

## What is tested and what is not

Tested, for every release:

- The whole engine (bus protocol, polling, checks, trip recording, upload, power decisions) runs unmodified on a desktop against a simulated car, with about 2,000 automated checks over whole simulated drives and 120 simulated days of use, and through being moved from car to car.
- The pages in a real browser at phone and desktop sizes: every Settings page, downloads in a browser and in the phone app's way, updating, testing a car for a profile and the profile tools (`tools/ui-check.js`).
- The full path from device to Glovebox: a simulated fortnight of driving uploaded over the real protocol, analysed by the server and compared with the device's own verdicts.
- An OBD dongle: a simulated one, slow, with the habits of cheap clones, on every kind of bus from CAN to KWP2000. A healthy car gets no finding through any of them, and both apps' own code records a drive through it and brings it to a real server.
- The way through a phone: the engine, both apps' own link code and a real server, over a simulated radio that is slow, stalls and drops every few seconds, with CANary restarting halfway, two phones in one car, and CANary moved to another car.
- The firmware builds for the WiCAN Pro without warnings.

On a real car: the Tiguan above, its drives uploaded to Glovebox. Not yet:

- **CANary's checks through an OBD dongle.** The Veepeak has read a 435i's odometer daily since November; whole drives through a dongle are new in 0.9 and tested with simulated ones only.
- **Any other car,** on the road. The BMW profile's readings, scaling and checks are unconfirmed beyond the odometer.
- **A tuned engine's limits.** The wider limits behind "The engine has a tune" are first values.
- **Current draw while asleep.** Not measured. If the car will stand for weeks, unplug the device until this is known.

## Help add your car

1. With the ignition on and the engine off, open **Settings > Test this car for a profile** and run the **Standard** test (about 20 minutes; a battery charger helps). It only reads.
2. Download the report and attach it to [a car report](https://github.com/au12/CANary/issues/new?template=car-report.md), with the year, model and engine.
3. **Have an OBD dongle?** The Glovebox app's **Help and support > Test an OBD dongle** says what it can do and makes the file to [send in](https://github.com/au12/CANary/issues/new?template=dongle.yml). It needs no account.
4. If something did not work, **Settings > Help and support** has the support bundle: one file with what is needed to find the cause.

The files leave out the VIN's serial part, unit serial numbers, network names, addresses and keys. What the report holds is in [docs/vehicle-report.md](docs/vehicle-report.md).

## Documentation

| | |
| --- | --- |
| [Install and first setup](docs/install.md) | Flashing, the button and the light, updating, going back to stock, recovery |
| [How it works](docs/how-it-works.md) | Talking to the car, checks, drives, syncing, sleep |
| [Checks](docs/checks.md) | Every check, its conditions and limits |
| [Vehicle profiles](docs/profiles.md) | Adding a car or a check |
| [Log format](docs/log-format.md) | The raw recording of a drive |
| [Device API](docs/device-api.md) | What the web page uses, for your own tools |
| [OBD dongles](docs/dongles.md) | Which work, what they can't do, sending one in |
| [Phone link](docs/phone-link.md) | How a phone connects, collects the drives and shows the pages |
| [Vehicle report](docs/vehicle-report.md) | What "Test this car for a profile" asks and saves |
| [Server protocol](docs/server-protocol.md) | What the device sends to Glovebox |
| [Hardware](docs/hardware.md) | WiCAN Pro pin map, other boards |
| [Development](docs/development.md) | Building, the simulator, tests, releases |
| [Roadmap](ROADMAP.md) | What comes next |

## Try it without a car

The simulator runs the real engine and the real web page against a modelled turbo petrol engine with faults you choose:

```
cmake -S host -B build-host -G Ninja && cmake --build build-host
build-host/canary-sim --scenario worn --days 14 --wear 2.5
```

Then open `http://localhost:8088`. `--scenario healthy` shows a car with nothing wrong.

![All clear](docs/screenshots/device-health-ok.png)

## License and credits

CANary is free software under the [GNU General Public License v3.0](LICENSE) or later.

- Board support for the WiCAN Pro follows the pin map and schematic of MeatPi's [wican-fw](https://github.com/meatpiHQ/wican-fw) (GPL-3.0). CANary is an independent firmware and is not affiliated with or supported by MeatPi.
- Volkswagen identifiers and scalings come from the [OBDb](https://github.com/OBDb) community database (CC BY-SA 4.0).
- The interface is set in [Barlow](https://github.com/jpt/barlow) (SIL Open Font License).
- Built on [ESP-IDF](https://github.com/espressif/esp-idf) (Apache-2.0) and [cJSON](https://github.com/DaveGamble/cJSON) (MIT).

Full notices are in [THIRD-PARTY.md](THIRD-PARTY.md).

CANary is a hobby project. It reads what the car reports and compares it with limits that are right for most cars most of the time. It is not a substitute for a mechanic, and a clean report is not a guarantee.
