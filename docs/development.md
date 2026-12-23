# Development

Almost everything can be built, run and tested on a desktop without the hardware. The engine
is plain C11 with no dependency on ESP-IDF, and the simulator puts the real web page in front
of it.

## Desktop: simulator and tests

Needs a C compiler, CMake and Ninja (or Make). Developed on Linux; macOS is built in CI as well.

```
cmake -S host -B build-host -G Ninja
cmake --build build-host
build-host/canary-tests
```

The tests drive the whole engine through simulated drives: bus detection, learning what a car
answers, every check with and without the fault it looks for, recording, interrupted uploads,
clock corrections, sleep decisions. They finish in a few seconds.

Run the simulator from the repository root, since it serves `firmware/web` and loads
`profiles/` from there:

```
build-host/canary-sim --scenario worn
```

Then open `http://localhost:8088`.

| Option | Meaning |
| --- | --- |
| `--scenario healthy\|worn\|generic` | A car with nothing wrong; one with a boost leak, a lean idle, one knocking cylinder and learned cam offsets; or a non-Volkswagen that answers only standard OBD-II on 29-bit identifiers |
| `--days N` | Replay N days of ordinary use flat out before serving, ending now: weekday commutes, errands, a motorway trip at the weekend |
| `--parked 1` | With `--days`, the car stays parked when the history is done, whatever the time of day. Without it the car keeps to the clock and may be on its way to work |
| `--wear PERCENT` | With `--days`, the faults grow by this much a day, so trends have something to show |
| `--fast-forward SECONDS` | Replay that much of a looping commute instead |
| `--minutes N` | Length of the looping commute (default 12) |
| `--speed X` | Run the clock X times faster |
| `--tz MINUTES` | The device's time zone, as an offset from UTC |
| `--wifi home\|always\|never` | When the simulated Wi-Fi is connected: only while parked (default), always, never |
| `--glovebox URL --vehicle N [--key K]` | Sync with a real Glovebox |
| `--state DIR` | Where settings and the "SD card" live (default `/tmp/canary-sim`) |
| `--device ID` | Another CANary than the usual one, with drives of its own |
| `--vin VIN\|none`, `--odometer KM` | The car's VIN (`none`: it gives none) and its odometer |
| `--unplugged 1` | The device was unplugged since the last run with this `--state`. With another `--vin` it was moved to that car |
| `--link PORT` | The Bluetooth link on a TCP port, for the Glovebox apps' own code to talk to: each piece is preceded by its length in two bytes |
| `--link-kbps N`, `--link-latency MS` | How fast that link is, and how late |
| `--link-drop N`, `--link-stall MS` | It drops about every N seconds; it goes silent for that long now and then |
| `--dongle MS` | Read the car through a simulated OBD dongle that takes this long for a command, as the phone apps do |
| `--bus N` | With `--dongle`, a car from before CAN: 1 and 2 J1850, 3 ISO 9141, 4 and 5 KWP2000 |
| `--port`, `--profiles`, `--web` | Listening port and source folders |

To fill a Glovebox with two weeks of history for a car that is getting worse:

```
build-host/canary-sim --scenario worn --days 14 --wear 2.5 --tz -300 \
    --glovebox http://localhost:8080 --vehicle 1
```

## A simulated dongle

`canary-elm` is the simulated car behind a simulated OBD dongle on a TCP port, the way Wi-Fi dongles are reached. For the phone
apps' code, or by hand with `nc localhost 35000`:

```
build-host/canary-elm --port 35000 --scenario bmw --latency 60 --minutes 12
```

`--scenario bmw|worn|generic`, `--bus 1..5` for a car from before CAN, `--clone 1` for a dongle that lacks what cheap ones lack,
`--parked 1` for the ignition on without a drive, `--speed X`, `--vin VIN` for another car. Glovebox's `apps/android/tools/dongle-rig.sh` and
`tools/link-rig/dongle.sh` run both apps' own code against it.

`sim/simelm.c` is the dongle. When a real one does something odd, a dongle report says what: make the simulated one do it too,
add it to `test_dongle_manners`, then change the driver.

## Replaying a real drive

`canary-replay` runs a profile's checks over a recording with the engine's own check and expression
code: what would these checks have said about that drive? Useful when correcting a profile against
real recordings.

```
build-host/canary-replay /path/to/<id>.cnl --profiles profiles
build-host/canary-replay /path/to/<id>.cnl --profile vw-tiguan-mk2 \
    --alias oil_temp=eot_ecm --alias fuel_rate=fuel_cons --alias boost_target=int_manifold_p_cmd*0.1
```

The profile defaults to the one named in the recording. `--alias NEW=OLD[*FACTOR]` takes a reading
the profile now has under a new id from the recording's old one. `--tuned` uses the tuned limits;
`--json` prints a machine-readable result. A check held back by a reading that never moved shows as
`stuck`.

## Soak test

`canary-soak [days]` runs months of ordinary use in virtual time in a couple of minutes: daily
drives, a restart every five days, Wi-Fi blips, days away from home, a server outage every
eleven days, three days with the card nearly full, and the web page polled every hour. It fails
if memory or open files keep growing, if saved settings are written more than a handful of
times on a quiet day (flash wear), if the device log outgrows its rotation, or if any drive is
left un-uploaded at the end. Run it after changes to trips, sync or the vehicle task:

```
build-host/canary-soak 120
```

## Fuzzing

`host/fuzz/` has libFuzzer harnesses for everything that reads outside input: expressions,
profiles, settings, trouble-code and bit decoding, ISO-TP against a hostile bus, the web API,
server replies during a sync, an OBD dongle that says anything at any time, trip logs and summaries found on the card, and whatever a phone may
send over Bluetooth. They run with
AddressSanitizer and UndefinedBehaviorSanitizer and also check a few promises: no frame on the
bus starts a service outside the read-only list, every JSON reply parses and is valid UTF-8,
and settings read back exactly as written.

```
sudo apt install clang libclang-rt-18-dev
cmake -S host -B build-fuzz -G Ninja -DCMAKE_C_COMPILER=clang -DCANARY_FUZZ=ON
ninja -C build-fuzz fuzz_expr fuzz_bytes fuzz_isotp fuzz_elm fuzz_profile fuzz_config fuzz_api fuzz_sync fuzz_trips fuzz_link
mkdir -p corpus/api && build-fuzz/fuzz_api -max_total_time=300 corpus/api
```

The engine harnesses send the core's log to /dev/null; set `ASAN_OPTIONS=log_path=...` (and the
same for `UBSAN_OPTIONS`) to keep a sanitizer report. Glovebox has a matching mutation fuzzer in
`tools/CanaryFuzz` for its log reader, profile parser and expressions.

## The phone link, for real

`tools/link-rig` in au12/glovebox runs the whole way of a drive without a car or a phone: this
engine (`canary-sim --link`), the Android and the iPhone app's own link, courier and deliverer, and a
real Glovebox server, over a radio that is slow, stalls, drops, or goes away while CANary restarts, with two phones, in a
new car and moved from one car to another. Run it after any change to `link.c`, `outbox.c`, `api.c`, to how the VIN is read, or
to the apps' side of them, and once against the last release of the apps and the server: people update in any order. It is what found the
profile that was too big for the link and stopped every drive behind it.

The link's messages are described in [phone-link.md](phone-link.md). A change to them has three sides:
`link.c` here, `LinkCodec`/`LinkSession`/`Courier` in Kotlin and the same in Swift in au12/glovebox. New
apps meet old firmware and the other way round, so keep both directions working.

## Debug mode's record

`cn_trace(e, "category", "format", …)` writes a line when debug mode is on and costs one test when it is
off. Add one wherever a failure would otherwise leave you guessing: what was asked, what came back, how
long it took. Keep keys, codes, network names and addresses out of it; the readers clean the text again
(`cn_redact_text`), but don't rely on it.

## A crash report

`firmware/main/crash.c` notes a crash inside ESP-IDF's panic handler, and the next start puts it into
words: the first line says what, `build` which firmware, `stack` the way there. A support bundle has it
under `crash`, a phone's report in `canary/bundle.json`. To turn the addresses into functions and lines:

```
git checkout v0.8.0                    # the version the report names
cd firmware && idf.py build
../tools/crash_lines.py build/canary.elf < bundle.json
```

This works for a release long after it was made: with the same ESP-IDF version the same source puts every
function at the same address, wherever it is built. The files aren't always the same byte for byte, because
the web pages in them are compressed by whatever zlib the machine has, so the `build` number of your ELF can
differ from the crash's. `crash_lines.py` mentions it; what matters is that the version is the same.

`tools/crash-rig/run.sh` runs `crash.c` in Espressif's emulator, crashing on purpose in every way there is
a line for (a null pointer, an abort, a stack that overflows, a call into nowhere, the hardware watchdog,
a task that waits or spins), and checks that each says what it was and where. Run it after changing
`crash.c` or moving to another ESP-IDF version.

## Memory on the device

A desktop has memory without end, so neither the tests nor the simulator notice what the firmware takes from
the chip's small internal memory. `tools/memory-rig/run.sh` does: it runs the engine with the real profiles on
an emulated ESP32-S3 that has as much internal memory left as in the car, asks for what a phone asks for, packs
a drive, takes the storage away while a drive is being packed, and prints the lowest point of each:

```
. $IDF_PATH/export.sh
QEMU=/path/to/qemu-system-xtensa tools/memory-rig/run.sh
```

It needs an emulator with PSRAM for this chip: `esp-develop-9.2.2-20260417` or newer from
[Espressif's releases](https://github.com/espressif/qemu/releases) (the one ESP-IDF 5.5.1 installs is older).
Run it after changing `cn_mem`, `profiles.c`, `rest.c`, `pack.c` or anything that parses JSON. Plain `malloc`
in `canary_core` and `main` means the external memory (`cn_mem.h` is put in front of every file there); what has
to be internal asks for it with `heap_caps_malloc`.

## The web page

`firmware/web` is plain HTML, CSS and JavaScript with no build step and no dependencies. The
simulator serves the files straight from disk, so edit and reload. For the firmware,
`tools/gen_assets.py` compresses them into the image at build time.

Unit conversion and the limit gauge exist twice, in `firmware/web/app.js` and in Glovebox's
`CanaryFormat.cs`. Change them together.

The same pages run inside the Glovebox phone app, over Bluetooth (`window.CANARY_APP`). There a
message carries at most 64 KB, so anything bigger is fetched in 48 KB parts (`fetchAll` in
`app.js`); files are saved, links opened and releases fetched through the app
([phone-link.md](phone-link.md#what-the-pages-ask-of-the-app)). Glovebox copies the pages with
`apps/android/tools/sync-canary.sh`.

`tools/ui-check.js` drives the pages in Chrome against two simulators, one parked and one with the
ignition on (`--koeo 1`): every Settings page at phone and desktop sizes, settings that save on
their own, downloads in a browser and the app's way (through a stand-in bridge), updating (over a
connection that keeps dropping, too), testing a car for a profile and the profile tools. CI runs it for every release. `--readme docs/screenshots`
retakes the README's Settings pictures.

```
build-host/canary-sim --scenario worn --days 1 --parked 1 --port 8097 --state /tmp/simA &
build-host/canary-sim --scenario worn --koeo 1 --speed 4 --port 8098 --state /tmp/simK &
curl -X POST http://127.0.0.1:8098/api/wake
node tools/ui-check.js            # needs playwright-core and Chrome
```

## Firmware

Needs [ESP-IDF](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/get-started/).
CANary is developed and released with version 5.5.1.

```
cd firmware
idf.py build
idf.py -p /dev/ttyACM0 flash monitor
```

The first build creates `sdkconfig` from `sdkconfig.defaults` for the WiCAN Pro. The app image
is `build/canary.bin`, which is the file the update page takes.

```
firmware/main/app_main.c   start-up, recovery mode, the button, going to sleep
firmware/main/plat.c       the engine's platform interface on ESP-IDF: CAN, HTTP client, settings
firmware/main/ble.c        Bluetooth: phones, one of which has CANary, their pieces in and out
firmware/main/update.c     firmware updates, from GitHub or a phone
firmware/main/net.c        Wi-Fi: known networks, own access point, captive portal, mDNS, network time
firmware/main/web.c        the HTTP server, firmware update
firmware/main/rest.c       brings the other tasks to a stop before the card is let go of
firmware/main/crash.c      what a crash looked like, kept across the restart
firmware/main/hal.c        voltage, light, clock, the board's other chips
firmware/main/sdcard.c     the SD card
firmware/main/board.h      pin maps
firmware/components/cn_mem where CANary's own memory comes from: the external chip
```

## Keeping Glovebox in step

Glovebox analyses recordings with its own C# implementation of the expression language and the
check engine. Three things keep the two from drifting:

- `profiles/tests/expr_vectors.json`: expression cases that both must pass.
- A recorded drive in Glovebox's `tools/CanarySelfTest/fixtures`, with the verdicts the device
  reached on it. Glovebox's build fails if the server would decide differently.
- This rule: a change to how checks are evaluated (`monitors.c`), to the log format
  (`trips.c`, `vehicle.c`) or to the expression language (`expr.c`) is not finished until the
  matching change is in Glovebox and the fixtures are refreshed.

To refresh the fixtures:

```
build-host/canary-sim --scenario worn --state /tmp/fx --fast-forward 1200 --wifi never
# stop it once it is serving, then from the newest pair in /tmp/fx/sd/logs:
#   <id>.json                     -> fixtures/device-summary.json
#   gzip -9 -n -c <id>.cnl        -> fixtures/trip.cnl.gz
#   curl localhost:8088/api/profile -> fixtures/profile.json   (with the simulator running)
#   profiles/tests/expr_vectors.json -> fixtures/expr_vectors.json

# and the drive read through a dongle, which has rules of its own (#hold, docs/log-format.md):
build-host/canary-sim --scenario worn --state /tmp/fx2 --fast-forward 1900 --minutes 25 --wifi never --dongle 60
#   <id>.json                     -> fixtures/dongle-summary.json
#   gzip -9 -n -c <id>.cnl        -> fixtures/dongle-trip.cnl.gz
```

## Generated documentation

`docs/checks.md` is written from the profiles:

```
python3 tools/gen_checks_doc.py
```

CI fails if it is out of date.

## Releases

CI runs only for releases: no workflow runs on pull requests or ordinary pushes. A release is one
commit on `main` titled `vX.Y.Z: summary` that changes `firmware/version.txt` and adds a
`## vX.Y.Z — YYYY-MM-DD` section at the top of `CHANGELOG.md`. The Build and release workflow
then runs the engine tests, the soak and the firmware build, makes the tag and publishes `vX.Y.Z`
with the changelog section as its notes and these files:

- `canary-wican-pro-<version>.bin`, the image for the update page
- `canary-wican-pro-<version>-usb.bin`, bootloader, partition table and image in one file for
  flashing at address `0x0`
- `SHA256SUMS`

Write the changelog section in the same commit; the workflow fails without it. Every release is
published as the latest, whatever its number; only a version with a suffix (`0.6.0-rc1`) is a
pre-release. To test and build between
releases, start the workflow by hand (Actions, Build and release, Run workflow). A chat or script
never pushes a tag: CI makes it.

## Conventions

- The engine (`canary_core`) must stay free of ESP-IDF, of globals and of anything that keeps
  it from running in the simulator. New hardware needs go through `cn_platform`.
- Everything sent to the car goes through `cn_isotp_request`, which enforces the read-only
  service list. Do not add a second way to transmit.
- Text shown to people is written for someone who is not a mechanic and not a programmer.
- A new behaviour comes with a test that runs it through the simulated car.
- Match the surrounding style: four spaces, a function's opening brace on its own line, lines up to about 140 characters. Comments say why, not what.
- Source files carry an SPDX line: `GPL-3.0-or-later`.
