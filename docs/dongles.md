# OBD dongles

CANary was made for a device of its own in the car, the WiCAN Pro. Since 0.9 the same engine also runs in the
[Glovebox](https://github.com/au12/glovebox) phone apps and reads the car through an OBD dongle: the small adapters with an
ELM327 command set that most diagnostic apps use. A dongle costs less and is in many cars already. It is also a lot slower.

- [What works, and what doesn't](#what-works-and-what-doesnt)
- [Which dongles](#which-dongles)
- [Send yours in](#send-yours-in)
- [From a report to support](#from-a-report-to-support)
- [How a slow connection is used](#how-a-slow-connection-is-used)
- [The driver](#the-driver)

## What works, and what doesn't

| | A CANary device | A dongle and a phone |
| --- | --- | --- |
| Records a drive | by itself, any phone or none | while a phone with the app is in the car |
| Readings a second | as many as the car answers | about 5 to 50, by dongle and car |
| Odometer, trouble codes, freeze frames, self-tests | yes | yes |
| Checks | all | all but a few that need two readings at the same moment, when the dongle can't give them within half a second of each other |
| Cars before CAN (up to about 2007) | no | yes: J1850, ISO 9141 and KWP2000, standard readings |
| Battery after a night's rest | yes | no: nobody is there to measure it |
| Extra readings nothing checks (doors, climate) | yes, in the gaps | no: there are no gaps |
| BMW's and Mini's own readings | yes | with a dongle that knows extended addressing (`ATCEA`); many cheap ones don't |

## Which dongles

| Connection | Android | iPhone |
| --- | --- | --- |
| Bluetooth LE | yes | yes |
| Classic Bluetooth (asks for a code, 1234 or 0000) | yes | no: iOS only lets apps use those made for it |
| Wi-Fi | tested only: the phone would have to leave every other network for each drive | no |
| USB | no | no |

The apps recognise a dongle by its name and by the services it offers, with the list in
[`dongles/known.json`](../dongles/known.json). One that isn't in it is tried all the same: the characteristics that can send
and be written to are used in order of likelihood until one answers. "Verified" in the list says who used a dongle in which
car. Today that is one, the Veepeak OBDCheck BLE; the others are there from how their hardware is generally built.

Speed is what sets dongles apart, and the price says little about it. The apps show it: **Settings > Car device > One
request takes**. Under 90 ms is quick, above 220 ms short changes are missed.

## Send yours in

In the Glovebox app: **Settings > Help and support > Test an OBD dongle**. It is on the sign-in page too, so it needs no
Glovebox server and no account.

1. Plug the dongle in and switch the ignition on, engine off. Close other apps that use it.
2. Tap it in the list. **Not in the list?** shows everything on Bluetooth around you.
3. The test takes about a minute. It only reads.
4. **Send it on GitHub** opens [a form](https://github.com/au12/CANary/issues/new?template=dongle.yml); attach the file there.

A dongle that can't be connected to, or that has nothing the app knows how to talk through, gives a file too. How it
presents itself is exactly what is needed then.

The file holds no Bluetooth address, no name of the phone's owner and only the first eleven characters of the VIN (which say
the model, not the car). For the car itself there is **Test this car for a profile** in CANary's pages, also with a dongle:
see [vehicle-report.md](vehicle-report.md).

## From a report to support

```
tools/dongle_report.py glovebox-dongle-….json
```

says in words what the dongle does, what each missing command costs, how fast it is, and prints the entry for
`dongles/known.json`. For a dongle that works, that entry is all there is to do. For one that doesn't:

- **`no_channel`**: it has services the list of serial services (`"services"` in `known.json`) doesn't. `connection.services`
  has every characteristic and what it can do.
- **`no_answer`**: `connection.tried` lists the characteristics that stayed silent.
- **`not_elm`**: it speaks something else. `talk` has what it said.
- anything odd in an answer: `talk` is every command with its answer and time. Make the simulated dongle do the same
  (`host/sim/simelm.c`), then teach the driver.

The report (`"format": "canary-dongle"`, version 1) is made by
[`dongle.c`](../firmware/components/canary_core/src/dongle.c):

| Field | |
| --- | --- |
| `verdict` | `full`: every command, BMW addressing included. `good`: enough for most cars. `basic`: standard readings only. `not_elm`, `no_answer`, `lost`: as they say. `no_connection`, `no_channel`: made by the app |
| `summary` | the same in words, for people |
| `connection` | from the app: kind, name, advertised services, every characteristic with its properties, the ones used and tried, signal |
| `dongle` | what it calls itself, the commands it `knows`, time for a command that doesn't touch the car, whether it measures the supply |
| `car` | the bus it found and how long that took, time for a reading with and without telling it how many replies to expect, whether it takes two and six readings in one request, long answers, the maker's own requests, BMW addressing. `null` when no car answered |
| `limits` | what is missing, in short |
| `talk` | `[time, command, answer, ms]` for everything said |

## How a slow connection is used

The checks were written for readings that arrive together and many times a second. Through a dongle they don't, so
(`vehicle.c`, "slow"):

- **What matters most is asked most.** Each reading has the rate its profile gives it; the one that is most overdue for its
  rate goes first, readings a check needs before those only recorded.
- **Several in one request** where the car and the dongle allow it: six standard readings, three of Volkswagen's, two of BMW's.
- **Readings that are compared belong together.** Boost and its target, or the timing of four cylinders, are asked for right
  after one another and only used when the whole set took less than half a second. Compared across a longer gap, a healthy
  engine looks ill: that is how the limit was found, with a healthy simulated car and ever slower dongles.
- **A quick reading counts for a check only if it was taken after the check's conditions came true.** What the boost was
  before the pedal went down says nothing about full throttle.
- **Nothing is written as unchanged.** Every reading is recorded when it is taken, and the recording says how long each kind
  is good for (`#hold`, see [log-format.md](log-format.md)), so Glovebox judges it the same way.

## The driver

[`elm.c`](../firmware/components/canary_core/src/elm.c) gives the engine the same two calls the CAN controller does
(`cn_isotp_request`), after the same read-only check. It takes a pipe of bytes (`cn_serial`), so it doesn't know or care about
Bluetooth.

- It learns what a dongle can do by being refused (`?`), never from the version it claims: clones all say "v2.1".
- It asks for one CAN identifier and for as many replies as are due, where that is known, so the dongle needn't wait.
- The bus is found with the dongle's own search once, and remembered.
- Older buses answer in their own form; the driver turns them into what the rest of the engine expects.
- After an interruption (Bluetooth hiccup, another app) it starts over without losing the drive.

Try it without a dongle: [`canary-elm`](development.md#a-simulated-dongle).
