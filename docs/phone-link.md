# The phone link (Bluetooth LE)

From 0.3.0 the WiCAN Pro advertises a Bluetooth LE service for the Glovebox phone app. Through it the
app shows the device's own pages (live readings, checks, codes) and, when CANary has no Wi-Fi,
carries its uploads to Glovebox: CANary's sync runs exactly as on Wi-Fi, with the phone making the
HTTP requests for it. Everything still only reads from the car. The one exception, clearing trouble
codes, is described at the end.

Nothing about this is tested on a real car or phone yet.

## Pairing

- The device's page shows a 6-digit code under **Settings > Phone app**.
- A phone signed in to Glovebox gets the code from Glovebox (the device sends it with every check-in
  over Wi-Fi), so after CANary has checked in once at home the phone pairs by itself.
- **First-time setup:** while no phone is paired, and for 15 minutes after CANary starts, the first
  phone can pair without the code (`setup`). Anyone else needs the code from then on. Forgetting every
  phone (**New code, and forget paired phones**) opens this again at the next start.
- On first contact the phone sends the code (or `setup`) and a random key of its own; afterwards it
  signs in with the key. The device keeps the last four phones. Five wrong codes in a row lock pairing for a minute.
- **New code, and forget paired phones** makes a new code and signs every phone out.
- Underneath, the Bluetooth link is encrypted and bonded (LE Secure Connections). Phones may show a
  one-time system prompt to pair.

## Service

| | UUID |
| --- | --- |
| Service | `6e1c0001-a0b2-4d4e-9c1f-ca0a1e000000` |
| RX (phone writes) | `6e1c0002-a0b2-4d4e-9c1f-ca0a1e000000` |
| TX (device notifies) | `6e1c0003-a0b2-4d4e-9c1f-ca0a1e000000` |

The device advertises as `CANary-xxxx` while it is awake (the car is on, or something is still being
uploaded). It prefers an MTU of 247.

## Messages

Each write or notification is one piece: a flags byte (bit 7 set on the first piece of a message)
followed by up to MTU − 4 bytes. Pieces add up to a message: a kind byte, a 4-byte big-endian length,
and the payload. Messages are at most 64 KB plus a little. An API reply that would be bigger is
refused with `413`; ask for it in parts instead (`?offset=N&length=M`, see
[device-api.md](device-api.md#big-answers-in-parts)), which the device's pages do by themselves.

| Kind | Direction | Payload |
| --- | --- | --- |
| `P` | phone → device | `code 123456\n<key>` to pair; `setup\n<key>` to pair the first phone during setup (no phone paired yet, within 15 minutes of start-up); `key <key>` afterwards. The key is 16 to 64 letters and digits. |
| `p` | device → phone | `ok <device id>\n<device name>`, or `no <reason>` |
| `A` | phone → device | An API request: `<method>\n<path>\n<query>\n\n<body>` (the paths of [device-api.md](device-api.md)) |
| `a` | device → phone | Its reply: `<status>\n<content type>\n\n<body>` |
| `H` | device → phone | An HTTP request for the phone to make: `<method>\n<url>\n<api key>\n<content type>\n\n<body>` |
| `h` | phone → device | Its result: `<status>\n<server time, unix seconds>\n<Location header>\n\n<body>` |
| `N` | device → phone | Findings that turned critical during the current drive, each sent once per drive: a JSON array of `{trip, id, title, headline, text}`. The app alerts once, with sound. |

Until the phone has signed in, everything but `P` is answered with `p no …`. The phone only makes `H`
requests to its own signed-in Glovebox server and refuses any other address.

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
| `fetch` | `fetchStart {url}`, `fetchStatus {id}`, `fetchChunk {id, offset, length}`, `fetchDone {id}` | Downloads a release from GitHub (`api.github.com/repos/<owner>/<repo>/releases/latest` and files under `github.com/<owner>/<repo>/releases/download/`, nothing else) so the page can send it to a device that has no internet |

On Android the call is `CanaryBridge.call(kind, json)`, answered with JSON; on iPhone it is
`webkit.messageHandlers.canary.postMessage({kind, …})`, answered with an object.
