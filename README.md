# RealtekBTPatcher

A Lilu plugin for **Realtek RTL8821CE** Bluetooth controllers on **macOS Tahoe (26.x)**.
It fixes the `LE_READY_WAIT_FOR_LENGTH` BLE HID pairing stall and (since 2.6.2) the
Bluetooth power-off / toggle hang caused by a missing `LE Connection Complete` after
`LE Create Connection Cancel`.

Current release: **v2.6.2** (2026-12-21). Release asset `RealtekBTPatcher-v2.6.2.zip`; binary SHA-256 `100a7cd5604c4b44b9224305ff4107ec300c5de807443c720af544ffc55c77c1` (52272 bytes, `VersionInfo: REL-262-2026-12-21`).
Verified hardware: HP 15s-dy0xxx / Intel i7-8565U / RTL8821CE (USB `0BDA:B00A`).
Current test system: macOS Tahoe **26.7.3** (Darwin 25.6.0, build `25G342`), Lilu 1.7.3.

> A Realtek-capable fork of [OpenIntelWireless/IntelBluetoothFirmware](https://github.com/OpenIntelWireless/IntelBluetoothFirmware)'s
> `IntelBTPatcher`, extended with the Tahoe `IOUSBHostIOSource::io` hook paths and a
> single-event injection strategy that does not rely on duplicate HCI events.

Upstream baseline: [OpenIntelWireless/IntelBluetoothFirmware](https://github.com/OpenIntelWireless/IntelBluetoothFirmware) master `a414375` (2026-01-15, "bump support version to Tahoe"), including its Sequoia/Tahoe compatibility changes and firmware set.

---

## The original problem: `LE_READY_WAIT_FOR_LENGTH`

`bluetoothd` waits for an `LE Data Length Change` (`LE Meta subevent 0x07`) that the
RTL8821CE never emits. `ready-state` stays at `LE_READY_WAIT_FOR_LENGTH`; SMP pairing never
starts and the link drops with `reason 722`.

The fix appends one synthetic `LE Data Length Change` (13 bytes) after the first real
`LE Read Remote Features Complete` (`LE Meta subevent 0x04`) in the same transfer.
The connection handle is copied from that event; the values are the spec minimum
(27 octets / 328 us, TX and RX).

**Do not inject `LE PHY Update Complete` (0x0C) on macOS 26.7.3.** It makes the RTL8821CE
re-run PHY negotiation and soft-reset the whole Bluetooth stack. `IBTP_EMIT_PHY` is 0 in
all release builds. (Before 26.7.3 the two-event variant was used; that is history.)

### Ruled out by measurement (2026-11-10)

- `STATUS 4803` / `isPairing=0` — also present in successful pairing logs on other controllers
- RPA / LL Privacy — the keyboard advertises a **static random** address (`0xD3…`, top bits `11`)
- Stale bond — no `com.apple.bluetoothd.plist` `SMPDistributionKeys`
- Missing `rtl8821c_config.bin` — already shipped by the firmware loader; not a feature bitmap

---

## 2.6.2: the Bluetooth power-off / toggle hang

Symptom (reproduced 2026-12-21 18:10:51–18:11:22, macOS 26.7.3 build 25G342):
after a paired LE keyboard disconnects (reason 719) `bluetoothd`'s `LeConnectionManager`
stays in `Connecting(1)` for hours. Turning Bluetooth off then blocks in
`LeConnectionManager::stackWillStop`:

```
Trying to cancel all pending connections (1)   -> connectionCancelCb ... OI_OK
Pending connection(s) canceled successfully    -> state Cancelled(3)
5 s later: "Timed out while cancelling all pending connections"
           "Bluetooth error - restarting { build=release, reason=141, context=\"\" }" -> exit(1)
```

The daemon then restarts repeatedly until the user toggles the radio again
(observed PID 49518 → 49538 → 49550 over 18:10:56–18:11:18, recovered at 18:11:21.875
`SetPowerState: PoweredOn`, `LE_READY_IDLE` at 18:11:23.407).
The normal cancel path earlier the same boot always had a following
`Outgoing LE Connection complete ... status 702` line which moved `Cancelled(3)` → `Idle(0)`.
That event is missing only in the 18:10:51 path.

**2.6.2 fix:** on the `LE Create Connection Cancel` Command Complete (`0x0E` / opcode
`0x200E` / status 0), append a synthetic `LE Connection Complete`
(`3E 13 01 02 00 00 00 00 …`, status `0x02` = Unknown Connection Identifier, handle 0)
to the same transfer. `bluetoothd` can then leave `Cancelled(3)` and `stackWillStop`
returns normally instead of timing out. Only active with `-ibtpwrap`.
New IORegistry counter: `IBTPCancelComplete`.

Also in 2.6.2:
- the per-connection `remoteReadSCount` gate is disarmed on a new LE Create Connection /
  Cancel, on HCI Disconnection Complete and on LE Connection Complete (stale gate no
  longer wraps every later completion);
- `rewriteHciEvent`'s buffer bound includes the optional 8-byte PHY event.
- Full evidence and reproduction: [docs/Bluetooth-Power-Off-Hang-2026-12-21.md](docs/Bluetooth-Power-Off-Hang-2026-12-21.md).

---

## How it works

1. Hooks **`IOUSBHostDevice::deviceRequest`** (HCI command path).
2. Hooks **all three `IOUSBHostIOSource::io` overloads** — mandatory on Tahoe:
   ```
   __ZN17IOUSBHostIOSource2ioEP18IOMemoryDescriptorjP19IOUSBHostCompletionj
   __ZN17IOUSBHostIOSource2ioEP18IOMemoryDescriptorjRjj
   __ZN17IOUSBHostIOSource2ioEP18IOMemoryDescriptorjP26IOUSBHostBundledCompletionj
   ```
3. Hooks `IOUSBHostPipe::initWithDescriptorsAndOwners` (both descriptor variants) to
   capture the interrupt-IN pipe (vendor filter Realtek `0x0BDA`, Intel `0x8087`).
4. On the first real `LE Read Remote Features Complete` (0x04), appends one 13-byte
   `LE Data Length Change` to that transfer (handle from the real event's data[2..3]).
5. On the LE Create Connection Cancel Command Complete (2.6.2), appends the missing
   `LE Connection Complete` status 0x02 for `stackWillStop`.
6. Always: clears the LE Data Packet Length Extension bit (bit 5) in the
   `LE Read Local Supported Features` Command Complete — this is not gated by `-ibtpwrap`.

---

## Boot arguments

| Argument | Meaning |
|---|---|
| `-ibtpwrap` | enables event rewriting (LE Data Length Change injection + 2.6.2 cancel-complete repair) |
| `-ibtpguard` | optional: keep rewrites disarmed for the first 60 s (diagnostic only; measured not to help) |
| `-ibtcompatdbg` | debug logging |
| `-ibtcompatbeta` | allow beta macOS |
| `-ibtcompatoff` | disable the plugin entirely |

Without `-ibtpwrap` the kext only installs hooks, publishes counters and does the
unconditional EDL-bit clear above; it appends no HCI events.

---

## Observability (IORegistry properties on the Bluetooth USB device)

| Property | Meaning |
|---|---|
| `IBTPRouteErr` | `routeMultiple` error per symbol (0 = OK): `dev=0 async=0 iosC=0 iosR=0 iosB=0 initCfg=0 initPipe=0` |
| `IBTPPipeCaptured` / `IBTPPipeAddr` | interrupt pipe captured / its kernel address |
| `IBTPIOSourceHits` | hits on the three `IOSource::io` hooks |
| `IBTPWrapEnabled` / `IBTPArmed` / `IBTPUptimeMs` | `-ibtpwrap` state, guard state and uptime |
| `IBTPReqLRF` | `LE Read Remote Features` commands seen |
| `IBTPInjected` | synthetic LE Data Length Change batches appended |
| `IBTPHandle` | handle used for the last injection |
| `IBTPEDLClear` | EDL bit clears |
| `IBTPCancelComplete` | synthetic LE Connection Complete for stackWillStop (2.6.2) |

```bash
ioreg -lw0 | grep -oE '"IBTP[A-Za-z]+" = <[^>]*>'
```

---

## Install

1. `Kernel → Add`: `IntelBTPatcher.kext` after Lilu (Enabled).
2. `boot-args`: add `-ibtpwrap`.
3. Reboot.
4. Upgrade from 2.6.1: replace the bundle with the `v2.6.2` asset (the bundle name
   and bundle id are unchanged: `IntelBTPatcher.kext`, `com.zxystd.IntelBTPatcher`).

Works alongside `RealtekBluetoothFirmware.kext` (firmware upload) and `BlueToolFixup.kext`.

**Requirements:** macOS Tahoe (26.x), Lilu 1.7.x.

---

## Building without Xcode

`scripts/build-local.sh` builds with plain clang++ + MacKernelSDK + Lilu headers:

```sh
btbuild/
  MacKernelSDK/        # git clone https://github.com/acidanthera/MacKernelSDK
  Lilu/                # git clone https://github.com/acidanthera/Lilu
  RealtekBTPatcher/    # this repo

cd RealtekBTPatcher && ./scripts/build-local.sh 2.6.2
# -> out/IntelBTPatcher.kext
```

`VersionInfo` in ioreg reads `REL-262-2026-12-21` for this release (a `DBG-` prefix means DEBUG).

---

## Documentation

- [docs/Bluetooth-Power-Off-Hang-2026-12-21.md](docs/Bluetooth-Power-Off-Hang-2026-12-21.md) — 2.6.2 evidence (log lines) and fix.
- [docs/Bluetooth-Boot-Race-2026-11-13.md](docs/Bluetooth-Boot-Race-2026-11-13.md) — boot/wake reconnect investigation (historic; see its 2026-12-21 correction).
- [docs/bluetoothd-Code-Page-Corruption.md](docs/bluetoothd-Code-Page-Corruption.md) — `-btlfxa2dpcheck` page-patch explanation.
- [CHANGES.md](CHANGES.md) — full change log.

## Credits

- [OpenIntelWireless/IntelBluetoothFirmware](https://github.com/OpenIntelWireless/IntelBluetoothFirmware) — original `IntelBTPatcher` by zxystd.
- [if-lensman/Hackintosh-MacPro7-1-EFI](https://github.com/if-lensman/Hackintosh-MacPro7-1-EFI) — Tahoe `IOUSBHostIOSource::io` routing.
- [OpenIntelWireless/IntelBluetoothFirmware #514](https://github.com/OpenIntelWireless/IntelBluetoothFirmware/issues/514), [PR #515](https://github.com/OpenIntelWireless/IntelBluetoothFirmware/pull/515), [issue #497](https://github.com/OpenIntelWireless/IntelBluetoothFirmware/issues/497) — LE readiness analysis and reference paths.
- [soyeoning94/hackintosh-logitech-k251-bluetooth-pairing-fix](https://github.com/soyeoning94/hackintosh-logitech-k251-bluetooth-pairing-fix) — successful-pairing log comparison.
- [flxxxxddd/SimpleMtkBtFw](https://github.com/flxxxxddd/SimpleMtkBtFw) — MT7922 equivalent notes.
- [thegwchr/RealtekBluetoothFirmware](https://github.com/thegwchr/RealtekBluetoothFirmware) — RTL8821C firmware loader.
- [acidanthera/Lilu](https://github.com/acidanthera/Lilu), [acidanthera/BrcmPatchRAM](https://github.com/acidanthera/BrcmPatchRAM) — kernel extension infrastructure / BlueToolFixup.
- [watchthelight-labs/WTLLegionBtFix](https://github.com/watchthelight-labs/WTLLegionBtFix) — macOS 26 bluetoothd patching notes.

## Disclaimer

Provided as-is, no warranty. Keep a working EFI backup; disable with `-ibtcompatoff`.
