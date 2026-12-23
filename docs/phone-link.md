# The phone link (Bluetooth LE)

The WiCAN Pro advertises a Bluetooth LE service for the Glovebox phone apps. Through it a phone

- **collects the drives** and brings them to Glovebox, at once or whenever it is online again (from 0.8.0),
- shows the device's own pages: live readings, checks, codes, settings,
- alerts when a check turns critical during a drive.

Everything still only reads from the car. The one exception, clearing trouble codes, is described at
the end.

## A drive's way to Glovebox

From 0.8.0 the phone is a courier. It needs CANary only while the two are near each other, and the
internet only when it delivers; the two don't have to coincide, and CANary itself needs no address,
key or car set for it.

1. While you drive, CANary packs the drive as it records it, and the phone copies what there is as it
   grows. When the engine stops, nearly all of it is already on the phone.
2. The phone copies the rest and any older drives, newest first, in pieces of about a second. After a
   lost connection it goes on where it was. A copy counts once its checksum is right.
3. It tells CANary which drives it holds, so CANary can go to sleep, and delivers them with its own
   sign-in: the check-in first (odometer, findings, codes), then the drives.
4. Once Glovebox has a drive, the phone tells CANary, which then only keeps it for as long as its own
   setting says.

With a Wi-Fi network it knows in range, CANary also sends its drives itself, as it always could;
whichever comes first counts. A drive a phone holds but doesn't deliver goes another way: over
CANary's own Wi-Fi after half an hour, through another phone after a day.

A vehicle profile that Glovebox won't take, or that doesn't arrive, never holds back the drives.
(Up to 0.7.0 it did: a profile too big for the app's link stopped every drive behind it.)

## One phone at a time

From 0.10.0 one phone has CANary at a time, for as long as it stays: the first that connects. When two
people with paired phones get into a car, the second phone is told who has CANary and hangs up. It
doesn't stay connected and it copies nothing, so no drive is sent twice and the radio serves one phone.

- **Gone for less than a minute keeps the place.** A dead spot or a phone that restarts its Bluetooth
  carries on where it was. After a minute without it, whoever asks next has CANary.
- **"Use this phone instead"** in the app takes CANary over at once. The other phone is told so, and what
  it had copied so far stays good: a drive is copied by position, and the new phone starts with what it
  lacks.
- **The drive notes the phone** (`!… phone` in the [recording](log-format.md#events)), and its summary
  names the one that was there longest. Glovebox knows whose phone it is, and so who was along.
- A phone that switches Bluetooth or its connection to CANary off on purpose says so
  (`POST /api/link/leave`), and the next one needn't wait the minute.

CANary keeps eight phones paired; when a ninth comes, the one that hasn't been here for longest has to
pair again.

An app from before Glovebox 0.14 doesn't know any of this. It gets the same goodbye as when CANary goes
to sleep, stays away for a while and then tries again; one that stays anyway is hung up on after three
seconds. Until 0.9 up to three phones stayed connected and shared the drives out among themselves.

## Pairing

- **The first phone needs no code.** CANary is only awake while its owner is in the car, so the first
  phone that asks is let in.
- **Any later phone needs the 6-digit code** from the device's page, **Settings > Phone app**. A phone
  signed in to Glovebox gets it from there by itself once CANary has checked in.
- On first contact the phone sends the code (or `setup`) and a random key of its own; afterwards it
  signs in with the key. The device keeps the eight phones used last. Five wrong codes in a row lock
  pairing for a minute.
- **New code, and forget paired phones** makes a new code and signs every phone out. After that even
  the first phone needs the code, until CANary restarts.
- Underneath, the Bluetooth link is encrypted and bonded (LE Secure Connections). Phones may show a
  one-time system prompt to pair.

## Service

| | UUID |
| --- | --- |
| Service | `6e1c0001-a0b2-4d4e-9c1f-ca0a1e000000` |
| RX (phone writes) | `6e1c0002-a0b2-4d4e-9c1f-ca0a1e000000` |
| TX (device notifies) | `6e1c0003-a0b2-4d4e-9c1f-ca0a1e000000` |

The device advertises as `CANary-xxxx` while it is awake: the car is on, or something is still to be
handed over. It prefers an MTU of 247.

## Messages

Each write or notification is one piece: a flags byte (bit 7 set on the first piece of a message)
followed by up to MTU − 4 bytes. Pieces add up to a message: a kind byte, a 4-byte big-endian length,
and the payload. A write that CANary has no room for is answered with the ATT error "insufficient
resources" and has to be sent again.

| Kind | Direction | Payload |
| --- | --- | --- |
| `P` | phone → device | `key <key>` to sign in; `code 123456\n<key>` to pair; `setup\n<key>` to pair the first phone. The key is 16 to 64 letters and digits. |
| `p` | device → phone | `ok <device id>\n<device name>`, or `no <reason>` |
| `Q` | phone → device | An API request: `<number>\n<method>\n<path>\n<query>\n\n<body>` (the paths of [device-api.md](device-api.md)) |
| `q` | device → phone | Its reply: `<number>\n<status>\n<content type>\n\n<body>` |
| `E` | device → phone | Something changed, a JSON object. `{"ev":"changed","rev":N,"car":"off","driving":false,"waiting":N}`: look at `/api/outbox` again. `{"ev":"bye","why":"sleep"}` or `"restart"`: the connection is about to end. `{"ev":"bye","why":"taken","by":"iPhone 7c1"}`: another phone has CANary; hang up. |
| `N` | device → phone | Findings that turned critical during the current drive, each sent once per drive: a JSON array of `{trip, id, title, headline, text}`. The app alerts once, with sound. |

Until a phone has signed in, everything but `P` is answered with `p no …`. Pairing works while another
phone has CANary; only what comes after it has to wait.

Right after signing in, the phone says hello: `POST /api/link/hello` with
`{"phone":"Pixel 9 3f2","app":"0.12.0","os":"android","courier":true}`. The reply says what the device
can do: `{"ok":true,"v":2,"features":["ids","courier","events","trace","one-phone"],"seat":{"yours":true},"device":"canary-51m0a7","name":"CANary","fw":"0.10.0","boot":12,"uptime_s":340,"mtu":247,"debug":false}`.
When another phone has CANary, `seat` is `{"yours":false,"phone":"iPhone 7c1","here":true,"wait_s":120}`:
who has it, whether it is connected right now, and when to ask again. Hang up then. `"take":true` in the
hello takes CANary over; only send it when the phone's owner asked for it. Without the seat every other
request is answered with `423` and `{"ok":false,"code":"taken","seat":{…}}`.
A device from before 0.10.0 has no `one-phone` among its features and sends no `seat`; one from before 0.8.0 answers `404`, and the phone then works the old way, below. `phone` is what
CANary calls the phone in its lists (23 characters at most); it should be different for every phone.

The number is what makes the link dependable. Several requests can be under way, and an answer that
comes after the phone stopped waiting is recognised as late instead of being taken for the next one.

A message to CANary is at most 64 KB plus a little. An API reply that would be bigger than 60 KB is
refused with `413`; ask for it in parts instead (`?offset=N&length=M`, see
[device-api.md](device-api.md#big-answers-in-parts)), which the device's pages do by themselves.

### What a phone does to collect drives

| Request | For |
| --- | --- |
| `GET /api/outbox` | What there is: each drive with its size, state and checksum |
| `GET /api/outbox/file?id=…&from=N&max=M&by=<phone>` | A piece of one |
| `POST /api/outbox/ack` | "I hold these", "Glovebox has these" |
| `GET /api/checkin` | The check-in to deliver |
| `GET /api/profile` | The vehicle profile, when Glovebox asks for it |
| `POST /api/time` | CANary's clock, from the phone |
| `POST /api/link/leave` | "I'm going, on purpose": the next phone needn't wait a minute |

They are described in [device-api.md](device-api.md#collecting-drives).

### Before 0.8.0

An app and a device where either is older than protocol 2 use these. New devices and new apps still
understand them, so the two can be updated in any order.

| Kind | Direction | Payload |
| --- | --- | --- |
| `A` | phone → device | An API request without a number, one at a time: `<method>\n<path>\n<query>\n\n<body>` |
| `a` | device → phone | Its reply: `<status>\n<content type>\n\n<body>` |
| `H` | device → phone | An HTTP request for the phone to make: `<method>\n<url>\n<api key>\n<content type>\n\n<body>` |
| `h` | phone → device | Its result: `<status>\n<server time, unix seconds>\n<Location header>\n\n<body>` |

With `H` and `h` CANary runs its own sync, with the phone making the requests for it. The phone only
makes them to its own signed-in Glovebox server and refuses any other address.

## Clearing trouble codes

The one write CANary can make, approved for the phone app only: `POST /api/codes/clear` with
`{"confirm":"clear"}`, over the link (or to the engine inside the Android app), with the ignition on
and the engine off. It sends OBD service 04 to the functional address and nothing else, so codes in
other control units stay. It is refused from the device's web page (403), without the confirmation
(400) and with the engine running (409). The device log and the drive record it; the app adds a note
to the vehicle's history in Glovebox with the codes it removed.

## What the pages ask of the app

Inside the Glovebox app, CANary's pages run in a web view. The app sets `window.CANARY_APP` and lists
what else it does for them in `window.CANARY_APP_FEATURES`:

| Feature | Call | Does |
| --- | --- | --- |
| `save` | `{kind: "save", name, mime, data}` (base64) | Saves a file: into Downloads on Android, through the share sheet on iPhone |
| `open` | `{kind: "open", url}` | Opens an https link in the phone's browser |
| `link` | none | Says itself when the connection to CANary is gone, and holds a request for a moment while it comes back, so the pages don't have to |
| `fetch` | `fetchStart {url}`, `fetchStatus {id}`, `fetchChunk {id, offset, length}`, `fetchDone {id}` | Downloads a release from GitHub (`api.github.com/repos/<owner>/<repo>/releases/latest` and files under `github.com/<owner>/<repo>/releases/download/`, nothing else) so the page can send it to a device that has no internet |

On Android the call is `CanaryBridge.call(kind, json)`, answered with JSON; on iPhone it is
`webkit.messageHandlers.canary.postMessage({kind, …})`, answered with an object.

## When it doesn't connect

- The device's page lists its last connections under **Settings > Phone app**: when, for how long, how
  much went through and why each ended.
- **Debug mode** (**Settings > Help and support**) records every message, the radio's own events and
  what keeps CANary awake. In the app, one switch covers the phone, CANary and the server, and one file
  holds all three.

## What has been tested

The whole way, with CANary's own code, both apps' own link code and a real server, over a simulated
radio that is slow, stalls, drops every few seconds, and with CANary restarting in the middle
(`tools/link-rig` in au12/glovebox). A simulator is not a car: phones differ in how they handle
Bluetooth in the background, and reports from real ones are welcome.
