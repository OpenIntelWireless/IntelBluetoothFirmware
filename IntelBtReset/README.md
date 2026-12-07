# IntelBtReset

An OpenCore driver that sends the Intel AX200 Bluetooth (USB `8087:0029`,
NUC9 port HS14) back to its bootloader on every boot, before macOS starts.
IntelBluetoothFirmware then loads the controller from a clean state, as it
does after a cold boot.

## Why

After a restart the AX200 keeps the firmware from the last session. On this
NUC9 it did so even after a full Shut Down, with the last session's LE scan
still running (the board keeps USB standby power). It then sometimes stops
answering HCI commands. On this NUC9 on 2026-12-08, in the
broken state:

- The controller ACKed HCI Read Version (`0xFC05`) on USB but sent no event
  for 3 s. Linux reports this as `command 0xfc05 tx timeout` /
  `Reading Intel version command failed (-110)`, also fixed there only by a
  cold boot.
- bluetoothd timed out ("Third Party USB Bluetooth dongle failed
  initialization") and set NVRAM `bluetoothExternalDongleFailed=01`. Every
  bluetoothd restart for the rest of that boot then fell back to the UART
  placeholder (BCM_4350C2, v0 c0) and crash-looped every 16 s.
- Sending the Intel Reset (`0xFC01`, the parameters of Linux
  `btintel_reset_to_bootloader`) to that silent controller made it drop off
  USB and re-enumerate. IntelBluetoothFirmware reloaded it at once, and Read
  Version answered again: `hw 37/14, fw 0x23, build 111 wk53 2019`.

The same reset works from macOS (`tools/ibtprobe --force-reset`). But by then
bluetoothd has already failed and latched `bluetoothExternalDongleFailed`,
so a macOS-side fix races bluetoothd. The driver runs before both.

## What it does

For interface 0 of `8087:0029` (and nothing else):

| Read Version answer | Action |
|---|---|
| bootloader (`fw 0x06`): the cold-boot state | nothing |
| operational (`fw 0x23`): firmware kept from the last session | Intel Reset |
| no reply within 64 packets, but LE Meta events (`0x3E`) seen: only operational firmware scans | Intel Reset |
| no answer (the transfer timed out), or rejected | Intel Reset |
| any other USB error (the stack can't talk to it) | nothing |
| any other variant, platform or hardware | nothing |

- It sends at most one successful reset per boot, then waits 150 ms. It
  handles at most two probes per boot: before the reset and after it.
- It registers a UsbIo notify and signals it once. A new registration also
  returns existing handles, so it sees each device exactly once, whether
  firmware enumerated USB before the driver loaded or later, during
  OpenCore's `ConnectDrivers`.
- When the device comes back before macOS starts, it is read once more, so
  the status shows whether it reached the bootloader.
- Every USB call has a timeout: 100 ms per control transfer and 250 ms per
  event read, up to 64 reads per probe. The first read that times out ends
  the wait.
  - A controller left scanning floods LE advertising reports, and the Read
    Version reply arrives after them. On this NUC9 that took 8 to 41 reads.
  - A silent controller costs about 0.4 s.
  - The theoretical worst case, a device sending one packet just under every
    250 ms, is 2 × 64 × 0.25 s = 32 s. A scanning controller sends far faster.
- It always returns `EFI_SUCCESS`.

## Arguments

| Argument | Effect |
|---|---|
| (empty) | Normal operation |
| `probe` | Read and report only; never reset |

Any other argument skips everything and says so in the status.

## Status

The volatile variable `IntelBtResetStatus` holds the result. Read it in macOS:

```sh
nvram CA17EF25-B22C-4577-B035-795382244719:IntelBtResetStatus
```

Each probe starts with a trace of its first 4 reads (`[status length first-8-bytes]`) and the number of reads.

Examples (traces shortened):

- `8087:0029: [...] reads 1: hw 37/14 fw 0x06, ok`: the controller was already in its bootloader; nothing to do.
- `8087:0029: [Success 54 3E 34 0D 01 13 00 01 F0] [...] reads 8: hw 37/14 fw 0x23, reset sent - Success; after reset: [Success 15 0E 0D 20 05 FC 00 37 14] reads 1: hw 37/14 fw 0x06, ok`: the real first boot in reset mode on this NUC9. The `3E .. 0D` packets are LE Extended Advertising Reports.
- `8087:0029: no version reply (timeout, Time out), reset sent - Success`: a warm boot with the controller silent; reset sent. There's no "after reset" part when the device came back after macOS took over USB.
- `probe; 8087:0029: hw 37/14 fw 0x23, probe: would reset`: probe mode.
- `8087:0029 not seen yet`: firmware never exposed the device's UsbIo. The driver did nothing.

The DEBUG build also writes `IBR: ...` lines to the OpenCore log.

## Install

Copy `IntelBtReset.efi` (RELEASE build) to `EFI/OC/Drivers/`. Then add this entry to
`config.plist` under `UEFI` > `Drivers`, after `OpenRuntime.efi`:

```xml
<dict>
	<key>Arguments</key>
	<string></string>
	<key>Comment</key>
	<string>AX200 BT reset to bootloader</string>
	<key>Enabled</key>
	<true/>
	<key>HideVerbose</key>
	<false/>
	<key>LoadEarly</key>
	<false/>
	<key>Path</key>
	<string>IntelBtReset.efi</string>
</dict>
```

`UEFI` > `ConnectDrivers` must stay `true` (it already is).

### Suggested first test

1. Install with `Arguments` set to `probe`. Boot, then read the status:
   expect `fw 0x23, probe: would reset` or `no version reply`, or
   `fw 0x06, ok` on a board that cuts USB power at shutdown. If it says
   `not seen yet`, stop: the firmware never exposes the device, and the driver
   can't help. Also stop if the warm-boot status shows an error other than
   `Time out`: AMI's USB stack then reports timeouts differently, and reset
   mode would do nothing. Keep the fallback stick ready, because a hang inside
   a firmware USB transfer can't be caught by the driver.
2. Clear `Arguments`. Restart (warm) several times. Check the status and
   `system_profiler SPBluetoothDataType`: expect `THIRD_PARTY_DONGLE`, USB,
   `v256 c256`.

To remove it, set `Enabled` to `false` or delete the entry.

## Recover a broken boot without restarting

```sh
tools/ibtprobe --force-reset          # Intel Reset: IBF reloads the controller
sudo nvram -d bluetoothExternalDongleFailed
sudo nvram -d bluetoothInternalControllerInfo
sudo pkill bluetoothd                 # launchd restarts it
```

## Build

From `OpenCorePkg/UDK`, with `OpenCorePkg/Platform/IntelBtReset/IntelBtReset.inf`
(a copy of `src/`) listed in `OpenCorePkg.dsc` `[Components]`:

```sh
source edksetup.sh
build -a X64 -b RELEASE -t XCODE5 -p OpenCorePkg/OpenCorePkg.dsc \
  -m OpenCorePkg/Platform/IntelBtReset/IntelBtReset.inf
```

The HCI encoding and decision logic is in `src/IntelBtHci.c`, which has no
hardware access. The host test exercises it, including a reply captured from
this AX200:

```sh
src/Test/run.sh
```

`tools/ibtprobe` (built with `tools/build_probe.sh`) runs the same logic from
macOS through IOKit. It only works while no driver holds the device, which is
the broken state. `--reset` resets only if the controller says operational;
`--force-reset` resets even when it doesn't answer.

## Limits

- It only handles `8087:0029`. Other legacy Intel parts (hw_variant
  0x0b-0x14) would parse correctly, but their PIDs are not matched.
- It depends on the BIOS USB stack (AMI) exposing UsbIo for the device after
  `ConnectDrivers`. `probe` mode checks this.
- With BIOS Fast Boot on, USB may first enumerate during `ConnectDrivers`.
  The UsbIo notify covers that case.
- Boot safety depends on AMI's `UsbControlTransfer` and
  `UsbSyncInterruptTransfer` honouring their timeouts. That is checked only
  by booting it, so start in `probe` mode.
