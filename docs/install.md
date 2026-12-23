# Install and first setup

CANary replaces the firmware on a MeatPi WiCAN Pro. It uses the same flash layout as the stock
firmware, so it installs through the stock firmware's own update page, and the stock firmware
goes back on the same way. Settings of the two do not touch each other.

## Before you start

- **A WiCAN Pro** plugged into the car's OBD-II port. It is powered by the car and cannot be
  powered over USB-C alone.
- **A microSD card** (optional, recommended) in the device's slot, formatted FAT32. A card
  formatted exFAT (most cards larger than 32 GB come that way) is not readable until it has been
  formatted once from **Settings > Storage**. Without a card CANary keeps drives in its own 6 MB of
  flash, a few hours of driving, and removes each one as soon as Glovebox has it.
- **The firmware file** `canary-wican-pro-<version>.bin` from the
  [releases page](https://github.com/au12/CANary/releases).

## Install from the stock firmware

1. Join the WiCAN's Wi-Fi network. Out of the box it is named `WiCAN_` followed by the device's
   ID, and the password is `@meatpi#`. If the device is already on your home network, use its
   address there instead.
2. Open its configuration page: `http://192.168.0.10` on a WiCAN Pro's own network.
3. Go to the **System** tab. Under **Firmware Update**, click **Choose File**, pick
   `canary-wican-pro-<version>.bin`, then **Update**.
4. Wait about a minute. The device restarts by itself.

The stock firmware writes the file to the spare firmware slot and starts from it. Its own
settings stay where they are, so going back later restores it as you left it.

## First setup

### With the Glovebox phone app (easiest)

1. In the car, switch the ignition on.
2. In the app: **Settings > Car device > Add a device**, and tap the one it finds.

That's all. The app works out which car it is in from the VIN, and asks only when it can't tell. From
then on the phone connects by itself whenever you're in the car, collects the drives and brings them to
Glovebox, at once or as soon as it is online. CANary needs no Wi-Fi, address or key for that.

Another driver's phone is quick if it is signed in to the same Glovebox: the app lists the car's CANary with **Connect**
beside it (**Settings > Car device**). Tap it once, in the car; there is no code to type. Otherwise a second phone needs CANary's
code, which is on CANary's own page, **Settings > Phone app**. One phone has CANary at a time, the first that connects; the others
wait, or take over with **Use this phone instead**.

Optional: add your home Wi-Fi (in the app or on CANary's own page, below), and drives also reach
Glovebox when no phone is around.

### On CANary's own page

1. Join the Wi-Fi network `CANary-XXXX` (the last four characters differ per device). The
   password is `canary-setup`.
2. A phone usually opens the page by itself. Otherwise go to `http://192.168.4.1`.
3. Open **Settings**:
   - **Wi-Fi.** Add your home network, or pick it from **Show networks in range**. You can add
     several; CANary joins whichever is in range, strongest first.
   - **Glovebox.** Optional. Enter the values from the vehicle's CANary page in Glovebox. The vehicle number is
     only needed for a car that gives no VIN, or a Glovebox from before 0.14.
   - **Vehicle.** Leave the profile on automatic. With the ignition on, CANary reads the VIN and
     picks the best match; this page shows which one it chose.
   - **Name and password.** Optional. Anyone on the same network can open the
     page unless you set one.
4. Start the engine. The **Health** page fills in as the checks gather what they need. Some
   need a warm engine or a stretch of hard acceleration, so the first verdicts take a drive or
   two.

Once it is on your home network, the page is at `http://canary.local`, or at the address your
router gave it (shown under **Settings > Wi-Fi**).

## Moving CANary to another car

Unplug it, plug it into the other car and switch the ignition on. There is nothing to set up. CANary reads the VIN,
picks the profile for that car and tells Glovebox, which files the drives and the odometer under the vehicle with that
VIN, and offers to add the car when it has none. Drives still waiting from the last car go to the last car. The
settings that belong to a car (its profile, the tuned-engine setting) are kept for each VIN and are back when CANary
is.

A car from before about 2005 may give no VIN. CANary then says it isn't sure which car it is in; tell Glovebox once
under **CANary > Settings > Which car it is in**.

## The button and the light

| Light | Meaning |
| --- | --- |
| Green | Car awake, nothing to report |
| Amber | A warning finding |
| Red | A critical finding |
| Dim blue | Car off; CANary is finishing its work and will sleep |
| Purple | Recovery mode |
| Off | Asleep |

| Button | Does |
| --- | --- |
| Short press | Turns CANary's own Wi-Fi network on for 15 minutes. Also wakes it from sleep. |
| Hold 10 seconds | Erases all settings and restarts. Recorded drives stay on the card. |
| Hold while plugging in | Starts recovery mode |

## Updating

Open **Settings > Update CANary**. The page asks GitHub for the newest release when you open it, and
**Install** does the rest: CANary downloads the release, checks it against the release's checksums,
installs it to the spare slot and restarts into it. The car has to be parked. Settings and recorded
drives are kept.

- **No internet where the car is?** Open the same page in the Glovebox app: the phone downloads the
  release and sends it to CANary over Bluetooth.
- **Look for updates by itself** (off unless you switch it on) checks once a day while CANary is on
  Wi-Fi. It only asks GitHub for the newest version.
- **A file of your own.** Under **Install a file**, choose `canary-wican-pro-<version>.bin` (not the
  `-usb.bin` one) and install it.

## Going back to the stock firmware

Download MeatPi's firmware for the WiCAN Pro from the
[wican-fw releases](https://github.com/meatpiHQ/wican-fw/releases) and unzip it. Upload the
file named `wican-fw_obd_pro_v…p.bin` under **Settings > Update CANary > Install a file**. The
device restarts into the stock firmware with the settings it had before.

## Recovery mode

Recovery mode runs nothing but Wi-Fi and a one-button page that installs a firmware file. It
starts when:

- the button is held while the device is plugged in, or
- the firmware failed to start properly five times in a row.

The light is purple, and the Glovebox app can't connect: there is no Bluetooth in recovery mode. After
crashes it ends by itself, 5 minutes later. Join `CANary-XXXX` (password `canary-setup`), open `http://192.168.4.1`, choose a file (CANary or
stock) and click **Install**.

## Flashing over USB

Only needed if neither firmware starts. This follows MeatPi's procedure for the WiCAN Pro:

1. Install the CH342 serial driver for your system if it does not have one.
2. Plug the device into the car for power, then connect USB. Two serial ports appear; use the
   first.
3. Open [ESPTool Web](https://espressif.github.io/esptool-js/) in Chrome or Edge, click
   **Connect** and choose that port.
4. Flash `canary-wican-pro-<version>-usb.bin` at address `0x0`.

That file contains the bootloader, the partition table and the firmware in one image. With
`esptool` installed, the same thing from a terminal:

```
esptool.py --chip esp32s3 write_flash 0x0 canary-wican-pro-<version>-usb.bin
```

Flashing this file resets CANary's settings. The image is one continuous block from `0x0` to the
end of the firmware, so it also covers the settings area at `0x9000` and erases it: Wi-Fi
networks, Glovebox connection and page password are gone, as after holding the button for ten
seconds, and you go through **First setup** again. Recorded drives on the SD card are kept.

It also puts CANary in the first firmware slot, which is usually where the stock firmware was.
To go back to stock afterwards, install MeatPi's file under **Settings > Update CANary > Install a file** as described above.
Erasing the whole flash first removes everything, including the stock firmware's own storage.

## If something is not right

| What you see | What to try |
| --- | --- |
| No `CANary-XXXX` network | It is only on while no known network is in range. Press the button once to turn it on for 15 minutes. |
| "Looking for the car" that never ends | Turn the ignition on. CANary only talks when the car answers, and tries 500 and 250 kbit/s with both identifier lengths. A car without CAN on its OBD-II port cannot be read. |
| "No SD card found" | Reseat the card. A card formatted exFAT has to be formatted once under **Settings > Storage**. |
| Glovebox: "the server asked for a login" | The server has a login and the API key is missing or wrong. Create a new one on the vehicle's CANary page in Glovebox. |
| Glovebox: "server not reachable" | The address must be reachable from the car's parking spot over Wi-Fi. Use the server's address on your network, not `localhost`. |
| Glovebox: "the server moved to https" | A reverse proxy redirects to https. Enter the address with `https://`. The certificate must be one a browser would accept without a warning. |
| A reading or a check says "not available" | The car does not report it. **Settings > Tools for profile makers > What this car answers** lists every request and how the car answered. |
| Drive times are wrong | The clock and the time zone are set from Glovebox, from the network, or from your browser the first time you open the page. **Settings > About this CANary** shows what the device thinks the time is. |
| The device seems stuck | **Settings > About this CANary > Restart**, or unplug it for a few seconds. |

**Settings > Activity** says what CANary has been doing in plain words. **Settings > Help and
support** has the files to attach to a bug report: the **support bundle** first (debug info, a
snapshot of every reading and the device log in one file), and each part on its own, plus recent
drive recordings. They name the model (the first eleven characters of the VIN), never the car's
serial number, Wi-Fi names, addresses or keys.
