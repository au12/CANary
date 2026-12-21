# Contributing

Thank you for looking. The most useful contributions, in order:

1. **Testing your car and sending the report.** On the device, **Settings > Test this car for a
   profile** (ignition on, engine off, about 20 minutes for the Standard test) finds what the car
   answers. Attach the report to [a car report](https://github.com/au12/CANary/issues/new?template=car-report.md).
   It names the model, not the car. If something went wrong, attach the **support bundle** from
   **Settings > Help and support** too.
2. **Vehicle profiles**: a new car, or corrections to an existing one. See
   [docs/profiles.md](docs/profiles.md).
3. **Checks**: a new one, or better limits for an existing one, with where the numbers come
   from.
4. **Code.** See [docs/development.md](docs/development.md).

## Before opening a pull request

```
cmake -S host -B build-host -G Ninja && cmake --build build-host
build-host/canary-tests
python3 tools/gen_checks_doc.py
```

For changes to the pages, run the browser check too (it needs Chrome and `npm i playwright-core`):

```
build-host/canary-sim --scenario worn --days 1 --port 8097 --state /tmp/simA &
build-host/canary-sim --scenario worn --koeo 1 --speed 4 --port 8098 --state /tmp/simK &
curl -X POST http://127.0.0.1:8098/api/wake
node tools/ui-check.js
```

- The tests pass, and a new behaviour has a test.
- `docs/checks.md` is regenerated if a profile's checks changed.
- Changes to how checks are evaluated, to the log format or to the expression language come
  with the matching change in [Glovebox](https://github.com/au12/glovebox). The reason is in
  [docs/development.md](docs/development.md#keeping-glovebox-in-step).
- Text that people will read is plain: short sentences, no jargon, no abbreviations a driver
  would not know.

## Two rules that do not bend

- **CANary only reads.** Nothing that runs actuator tests, codes, adapts or programs a control
  unit will be merged, in any form, including behind a setting. The one exception is clearing
  trouble codes (OBD service 04), and only from the Glovebox phone app, with the engine off, after
  a confirmation.
- **No data leaves the owner's network** except to the server they entered, and a request to
  GitHub for the newest release when they ask for it (or switch on the daily check). Nothing about
  the car or the owner is sent with it.

## Licensing

Contributions are accepted under the project's license, GPL-3.0-or-later. Vehicle data taken
from another source must say where it came from and be under a license that allows it; see
[THIRD-PARTY.md](THIRD-PARTY.md).
