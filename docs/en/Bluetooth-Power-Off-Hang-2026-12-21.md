# Bluetooth toggle hang / restart loop — missing LE Connection Complete in stackWillStop (2026-12-21)

Environment: HP 15s-dy0xxx / i7-8565U / RTL8821CE `0BDA:B00A` (firmware v61592 c30136) /
macOS Tahoe 26.7.3 (Darwin 25.6.0, build 25G342) / IntelBTPatcher 2.6.1 → 2.6.2.

## Symptom

Occasional Bluetooth connection failures; toggling Bluetooth in System Settings sometimes
hangs and it takes several toggles to recover. Captured on 2026-12-21 18:10:51–18:11:22:

- 04:37:43.366 `LE Link disconnected ... reason 719`; `LeConnectionManager` stays `Connecting(1)`
  for 48782 s until 18:10:51.
- 18:10:51.200 `SetPowerState: PoweredOff` → `stackWillStop` → `Trying to cancel all pending
  connections (1)` → `connectionCancelCb ... OI_OK` → `Pending connection(s) canceled
  successfully` → state `Cancelled(3)` at 18:10:51.535.
- **18:10:56.538 `Timed out while cancelling all pending connections`** →
  `Bluetooth error - restarting { build=release, reason=141, context="" }` → exit(1).
- `bluetoothd` PIDs 49518 → 49538 → 49550 (18:10:56 → 18:11:18), then 18:11:21.875
  `SetPowerState: PoweredOn` → connected → 18:11:23.407 `ready-state: LE_READY_IDLE`.

Every normal cancel earlier in the same boot (04:27:57, 04:31:05, 04:33:27, 04:34:20,
04:37:49) was followed by `Outgoing LE Connection complete ... status 702` and
`Setting new connection state Cancelled(3) ... --> Idle(0)`. That line is absent after
18:10:51.535 (the only `Timed out while cancelling all pending connections` in the log).

## Root cause

macOS 26.7.3 `bluetoothd` `LeConnectionManager::stackWillStop` waits for an
`LE Connection Complete` (status 0x02, handle 0) to go `Cancelled(3)` → `Idle(0)`.
For a long-idle pending auto connection the controller only returns the
`LE Create Connection Cancel` Command Complete and never sends that event → a 5 s
timeout → `Bluetooth error - restarting reason=141` → exit + restart loop.
Not an `-ibtpwrap` side effect: within the failure `IBTPInjected == IBTPReqLRF == 35`,
all `IBTPRouteErr` zero.

## 2.6.2 fix

On the `LE Create Connection Cancel` Command Complete (event 0x0E, opcode 0x200E,
return status 0), `rewriteHciEvent()` appends a synthetic `LE Connection Complete`:
`3E 13 01 02 00 ...` (status 0x02 Unknown Connection Identifier, handle 0), same shape
as the successful cancel path's `status 702 / handle 0x0`.
Gated by `-ibtpwrap`. New IORegistry counter: `IBTPCancelComplete`.

Also: `resetLeGate()` on new LE Create Connection / Cancel, HCI Disconnection Complete
and LE Connection Complete (a cancelled attempt no longer leaves `remoteReadSCount==1`
wrapping every later completion); `allocLen` now includes the optional 8-byte PHY event.

## Verification

`scripts/build-local.sh 2.6.2` passes (`_kmod_info`, `CFBundleSupportedPlatforms`,
`VersionInfo: REL-262-2026-12-21`); SHA-256 in the release asset. After replacing
`EFI/OC/Kexts/IntelBTPatcher.kext` and rebooting check ioreg `IBTPCancelComplete` and
that log no longer shows `Timed out while cancelling all pending connections`.
