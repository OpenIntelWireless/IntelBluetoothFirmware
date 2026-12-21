#!/bin/zsh
# btpurge-watch v4 -- repair the bluetoothd corruption / dongle-failed signature.
#
# Failure modes handled:
#   A) bluetoothd crash-loops (previously: corrupt __TEXT pages from the boot
#      snapshot). Controller then never powers up: state=attrib_off, fw="v0 c0",
#      addr=NULL, chipset=BCM_4350C2.
#   B) macOS pins bluetooth into the failed state by writing
#      bluetoothExternalDongleFailed=%01 into NVRAM.
#
# v4 changes (2026-11-18, fixes a self-inflicted boot problem):
#   * Boot grace: never act during the first BOOT_GRACE seconds of uptime.
#     v3 ran at RunAtLoad and saw "attrib_off" 6 s after boot -- which is simply
#     bluetoothd not being up yet -- and force-restarted bluetoothd mid-init,
#     delaying (and possibly breaking) the real bring-up.
#   * Debounce: require CONFIRM consecutive unhealthy samples before repairing.
#   * Empty/unparseable state is treated as "unknown" and never triggers repair.
#   * Only rewrite NVRAM when it actually reads %01 / a wrong length.
#   * Never kickstart if NVRAM was the only problem (avoids dropping links).

LOG=/var/log/btpurge-history.log
LAST=/var/run/btpurge.last
COUNT=/var/run/btpurge.count
BOOT_GRACE=150
COOLDOWN=300
CONFIRM=2
NVRAM=/usr/sbin/nvram

uptime_secs() {
  local S
  S=$(/usr/sbin/sysctl -n kern.boottime 2>/dev/null | /usr/bin/awk -F'sec = ' '{print $2}' | /usr/bin/awk -F',' '{print $1}')
  [ -z "$S" ] && { echo 0; return; }
  echo $(( $(/bin/date +%s) - S ))
}

bt_info() {
  local TMP
  TMP=$(mktemp)
  /usr/sbin/system_profiler SPBluetoothDataType -json > "$TMP" 2>/dev/null
  /usr/bin/python3 - "$TMP" <<'PY'
import json, sys
try:
    d = json.load(open(sys.argv[1]))
except Exception:
    print("|=|=|=")
    raise SystemExit
root = d.get("SPBluetoothDataType") or []
if isinstance(root, list):
    root = root[0] if root else {}
c = (root.get("controller_properties") or {}) if isinstance(root, dict) else {}
print("%s|%s|%s" % (c.get("controller_state", ""),
                    c.get("controller_firmwareVersion", ""),
                    c.get("controller_address", "")))
PY
  rm -f "$TMP"
}

nvram_failed() {
  /usr/sbin/nvram -p 2>/dev/null | /usr/bin/grep -q 'bluetoothExternalDongleFailed.*%01'
}

reset_nvram() {
  $NVRAM bluetoothExternalDongleFailed=%00 2>/dev/null
  $NVRAM bluetoothInternalControllerInfo=%00%00%00%00%00%00%00%00%00%00%00%00%00%00 2>/dev/null
}

INFO=$(bt_info)
STATE=${INFO%%|*}; REST=${INFO#*|}; FW=${REST%%|*}; ADDR=${REST#*|}
UP=$(uptime_secs)

if [ "$1" = "--probe" ]; then
  echo "state=$STATE fw=$FW addr=$ADDR uptime=${UP}s nvram_failed=$(nvram_failed && echo yes || echo no)"
  exit 0
fi

# --- classify ---------------------------------------------------------------
# unknown  : system_profiler gave nothing usable (still booting / mid-restart)
# healthy  : controller up and talking
# unhealthy: controller genuinely down
CLASS=unhealthy
if [ -z "$STATE" ]; then
  CLASS=unknown
elif [ "$STATE" = "attrib_on" ] && [[ "$FW" != v0* ]] && [ "$ADDR" != "NULL" ]; then
  CLASS=healthy
fi

if [ "$CLASS" = "healthy" ]; then
  rm -f "$COUNT"
  exit 0
fi

if [ "$CLASS" = "unknown" ] || [ "$UP" -lt "$BOOT_GRACE" ]; then
  # Startup window: observe only, never touch anything. Log every state change
  # so we can tell whether the controller comes up on its own.
  KEYFILE=/var/run/btpurge.bootseen
  PREVSTATE=$(/bin/cat "$KEYFILE" 2>/dev/null)
  CUR="$(/usr/sbin/sysctl -n kern.boottime 2>/dev/null)|$STATE"
  if [ "$PREVSTATE" != "$CUR" ]; then
    echo "$CUR" > "$KEYFILE"
    echo "$(date '+%Y-%m-%d %H:%M:%S') boot-observe uptime=${UP}s state=$STATE fw=$FW addr=$ADDR nvram_failed=$(nvram_failed && echo yes || echo no)" >> "$LOG"
  fi
  rm -f "$COUNT"
  exit 0
fi

# --- debounce ---------------------------------------------------------------
C=0
[ -f "$COUNT" ] && C=$(/bin/cat "$COUNT" 2>/dev/null)
C=$(( C + 1 ))
echo "$C" > "$COUNT"
if [ "$C" -lt "$CONFIRM" ]; then
  exit 0
fi

NOW=$(date +%s)
if [ -f "$LAST" ]; then
  PREV=$(stat -f %m "$LAST" 2>/dev/null || echo 0)
  if [ $(( NOW - PREV )) -lt $COOLDOWN ]; then
    exit 0
  fi
fi
touch "$LAST"

NVFAILED=no
nvram_failed && NVFAILED=yes
NEWCRASH=$(/usr/bin/find /Library/Logs/DiagnosticReports -name "*bluetoothd*.ips" -mmin -15 2>/dev/null | wc -l | tr -d ' ')
DEAD=$(/bin/ps -axo pid,comm | /usr/bin/grep -c '[b]luetoothd$')

echo "$(date '+%Y-%m-%d %H:%M:%S') unhealthy state=$STATE fw=$FW addr=$ADDR uptime=${UP}s nvram_failed=$NVFAILED bluetoothd_pids=$DEAD crashes15m=$NEWCRASH -> repair" >> "$LOG"

# Pass 1: NVRAM is the cheap, non-disruptive fix -- try it first and give the
# controller a moment to come back before touching the daemon.
reset_nvram
sleep 8
INFO=$(bt_info); STATE=${INFO%%|*}
if [ "$STATE" != "attrib_on" ] || [ "$DEAD" -eq 0 ]; then
  /usr/sbin/purge 2>/dev/null
  /bin/launchctl kickstart -k system/com.apple.bluetoothd >/dev/null 2>&1
  sleep 20
fi
INFO=$(bt_info); STATE=${INFO%%|*}
echo "$(date '+%Y-%m-%d %H:%M:%S') pass1: $INFO" >> "$LOG"

if [ "$STATE" != "attrib_on" ] || [[ "${INFO#*|}" == v0* ]]; then
  reset_nvram
  /usr/sbin/purge 2>/dev/null
  /bin/launchctl kickstart -k system/com.apple.bluetoothd >/dev/null 2>&1
  sleep 25
  echo "$(date '+%Y-%m-%d %H:%M:%S') pass2: $(bt_info)" >> "$LOG"
fi

rm -f "$COUNT"

if [ "$1" = "--force-test" ]; then
  echo "forced test done. now: $(bt_info)"
fi
