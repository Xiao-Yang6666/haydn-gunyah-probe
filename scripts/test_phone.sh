#!/usr/bin/env bash
# Stage-0 phone test: fastboot boot the probe kernel (NO partition writes),
# wait for adb, capture /proc/haydn_gunyah_probe + dmesg, then adb reboot.
# Usage: test_phone.sh <boot_probe.img> <outdir>
set -u
export MSYS_NO_PATHCONV=1
BOOT="$1"
OUT="$2"
TOOLS=/c/Users/xiaoyang/tools/platform-tools
ADB="$TOOLS/adb.exe"
FB="$TOOLS/fastboot.exe"
SERIAL=73bb29ed
mkdir -p "$OUT"

echo "== waiting for fastboot device"
"$FB" -s "$SERIAL" getvar current-slot 2>&1 | head -3
echo "== fastboot boot $BOOT"
"$FB" -s "$SERIAL" boot "$BOOT" 2>&1 | tail -5

echo "== waiting for adb"
"$ADB" -s "$SERIAL" wait-for-device
for i in $(seq 1 60); do
  b=$("$ADB" -s "$SERIAL" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')
  [ "$b" = "1" ] && break
  sleep 2
done
echo "boot_completed=$b"

"$ADB" -s "$SERIAL" shell uname -a > "$OUT/uname.txt" 2>&1
"$ADB" -s "$SERIAL" shell cat /proc/version > "$OUT/proc_version.txt" 2>&1
"$ADB" -s "$SERIAL" shell cat /proc/cmdline > "$OUT/cmdline.txt" 2>&1
# give the boot battery time to finish (it runs in a workqueue after RM probe)
sleep 12
"$ADB" -s "$SERIAL" shell cat /proc/haydn_gunyah_probe > "$OUT/proc_probe.txt" 2>&1
"$ADB" -s "$SERIAL" shell dmesg > "$OUT/dmesg_full.txt" 2>&1
grep -a 'haydn-gunyah-probe' "$OUT/dmesg_full.txt" > "$OUT/dmesg_probe.txt"
echo "== captured $(wc -l < "$OUT/proc_probe.txt") lines of /proc log"
cat "$OUT/proc_probe.txt"
