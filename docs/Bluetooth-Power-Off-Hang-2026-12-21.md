# 蓝牙开关卡住 / 反复重启 — `stackWillStop` 缺失 LE Connection Complete（2026-12-21）

环境：HP 15s-dy0xxx / i7-8565U / RTL8821CE `0BDA:B00A`（固件 v61592 c30136）/
macOS Tahoe 26.7.3（Darwin 25.6.0，build 25G342）/ IntelBTPatcher 2.6.1 → 2.6.2。

## 1. 现象

- 蓝牙偶发连不上；在系统设置里开关蓝牙时偶尔会卡住，要反复开关几次才恢复正常。
- 2026-12-21 18:10:51–18:11:22 本机现场日志（`log show --style compact`）完整记录了一次：

| 时间 | 事件 |
|---|---|
| 04:37:43.366 | `LE Link disconnected ... reason 719` — 键盘闲置断开；之后 `LeConnectionManager` 进入 `Connecting(1)`，一直停到 18:10:51（48782.159 s） |
| 18:10:51.200 | `SetPowerState: PoweredOff`（系统设置里关蓝牙）→ `BluetoothDaemon::stackWillStop` 依次进来 |
| 18:10:51.532 | `LeConnectionManager::stackWillStop enter` → `Trying to cancel all pending connections (1)` → `Cancelling 1 pending connection` → state `Connecting(1) → Cancelling(2)` |
| 18:10:51.534 | `connectionCancelCb lConnectionInProgress 1 ... - OI_OK` |
| 18:10:51.535 | `LE Connection Cancelled with status 0` → `Pending connection(s) canceled successfully` → state `Cancelling(2) → Cancelled(3)` |
| **18:10:56.538** | **`Timed out while cancelling all pending connections`** → `Bluetooth error - restarting { build=release, reason=141, context="" }`；`launchd ... exited due to exit(1), ran for 49060691ms` |
| 18:10:56.58 | 新 `bluetoothd[49518]` 启动（18:10:57.152 又 `SetPowerState: PoweredOff`） |
| 18:11:07.315 | `Bluetooth error - restarting { reason=0 }`，`bluetoothd[49538]` |
| 18:11:18.004 | `Bluetooth error - restarting { reason=0 }`，`bluetoothd[49550]` |
| 18:11:21.875 | `SetPowerState: PoweredOn` → 18:11:22 连接成功 → 18:11:23.407 `ready-state: LE_READY_IDLE`，恢复 |

同一 boot 早先的正常 cancel 路径（04:27:57 / 04:31:05 / 04:33:27 / 04:34:20 / 04:37:49）
在 `Pending connection(s) canceled successfully` 之后都紧跟一行：

```
Outgoing LE Connection complete for handle 0x0 address Public 00:00:00:00:00:00 with status 702 wakeEvent:0
...
Received connection complete event after successful cancellation. Parsing pending operations and processing pending connections
Setting new connection state Cancelled(3), ... --> Idle(0), ...
```

**18:10:51.535 之后没有这一行**（全文仅此一处 `Timed out while cancelling all pending connections`）。
`LeConnectionManager` 没有收到可把它从 `Cancelled(3)` 带回 `Idle(0)` 的
`LE Connection Complete`，5 秒后 `stackWillStop` 超时、走 fatal error 退出（reason=141）。
之后 `bluetoothd` 连续重启 3 次（49518 / 49538 / 49550），直到用户再次 `SetPowerState: PoweredOn`
才恢复——这就是“要重开几次”。

## 2. 根因

macOS 26.7.3 的 `bluetoothd` 状态机要求：

```
LE Create Connection Cancel → Command Complete (opcode 0x200E, status 0)
  → connectionCancelCb → Pending connection(s) canceled successfully → Cancelled(3)
  → LE Connection Complete (status 0x02 Unknown Connection Identifier, handle 0) → Idle(0)
```

对一个已经 `Connecting(1)` 很久（示例 13.5 小时）的自动回连请求，控制器只回了
Command Complete（所以 `connectionCancelCb ... OI_OK`），**不补发 `LE Connection Complete`**。
`stackWillStop` 一直在等 `Idle(0)` → 5 s 超时 → `Bluetooth error - restarting reason=141`
→ `exit(1)` → 重启循环。

这不是 `-ibtpwrap` 的副作用（失败窗口内 `IBTPInjected = 35 = IBTPReqLRF`、`IBTPRouteErr` 全 0）；
根因在 `bluetoothd` 的 `LeConnectionManager::stackWillStop` 路径。

## 3. 2.6.2 的修复

`rewriteHciEvent()` 在 `LE Create Connection Cancel` 的 Command Complete
（Event 0x0E，opcode 0x200E，Return status 0）尾部追加一条合成的
`LE Connection Complete`：

```
3E 13 01 02 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00 00
```

- `3E` HCI Event；`13` 参数长度 19；`01` LE Connection Complete；`02` status Unknown Connection Identifier
- handle 0、role 0、peer address type 0、全 0 地址、interval/latency/timeout 0——与正常 cancel 路径
  控制器报的 `status 702 / handle 0x0` 同一形态
- 与注入事件同样受 `-ibtpwrap` 门控；新增计数 `IBTPCancelComplete`
- 只在 cancel Command Complete 的 status=0 时触发

配套加固：

- 新增 `resetLeGate()`：在 `LE Create Connection` / `LE Create Connection Cancel` command、
  `HCI Disconnection Complete`、`LE Connection Complete` 时清 `remoteReadSCount` / `g_leMetaStage`，
  防止上次被取消的尝试留下 `remoteReadSCount==1` 把之后所有 `IOUSBHostIOSource::io` completion
  都包住；
- `rewriteHciEvent` 的 `allocLen` 把可选 8 字节 PHY 事件也算进去（`IBTP_EMIT_PHY` 编译为 1 时
  原先是 13 字节缓冲写 21 字节）。

## 4. 验证

静态：`scripts/build-local.sh 2.6.2` 通过；`_kmod_info` / `CFBundleSupportedPlatforms` 检查通过；
`VersionInfo: REL-262-2026-12-21`；SHA-256 见 Release 附件。
运行时：替换 `EFI/OC/Kexts/IntelBTPatcher.kext` 后重启，先看 ioreg 的 `IBTPCancelComplete`；
再复现“关蓝牙 → 再开”观察 log 不再出现 `Timed out while cancelling all pending connections`。
（2026-12-21 发布时构建完成，实机重启验证为下一步。）
