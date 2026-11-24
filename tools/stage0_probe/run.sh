#!/usr/bin/env bash
# Run ONE stage-0 measurement on the tablet and check the camera service afterwards.
#
#   ANDROID_SERIAL=... S0_OUT=dir tools/stage0_probe/run.sh <name> [am-start extras...]
#   e.g. run.sh pair_yuv_1920x1440 --es test pair --es fmt yuv --ei w 1920 --ei h 1440
#        run.sh health            (health check only)
#
# The caller holds the pad lock (see CLAUDE.md "Devices"). This script never clears logcat
# (other agents read it); it reads the log from the run's start time instead.
# Exit 0 = result pulled and camera service healthy; 3 = camera service NOT healthy (stop!).
set -u
PKG=com.displayxr.camera.stage0
OUT=${S0_OUT:-./stage0_out}
TIMEOUT=${S0_TIMEOUT:-120}
mkdir -p "$OUT"
name=$1; shift

health() { # prints a health summary; the provider/cameraserver pids are what must not change
    echo "cameraserver_pid=$(adb shell pidof cameraserver | tr -d '\r')"
    echo "provider_pid=$(adb shell 'ps -A -o PID,NAME' | grep -i 'camera.provider' | awk '{print $1}' | tr -d '\r' | xargs)"
    echo "devices=$(adb shell dumpsys media.camera | grep -m1 'Number of camera devices' | tr -d '\r')"
    echo "--- last service events"
    adb shell dumpsys media.camera | sed -n '/Camera service events log/,/^$/p' | head -8 | tr -d '\r'
    echo "--- active clients"
    adb shell dumpsys media.camera | sed -n '/Active Camera Clients/,/Allowed user/p' | head -12 | tr -d '\r'
    echo "--- error traces"
    adb shell dumpsys media.camera | grep -A3 'Camera error traces' | tr -d '\r'
}

if [ "$name" = health ]; then health; exit 0; fi

health > "$OUT/$name.health_before.txt"
t0=$(adb shell date '+%s.000' | tr -d '\r')  # epoch: logcat -T takes it, and it has no space
adb shell rm -f "/sdcard/Android/data/$PKG/files/result_$name.json"
adb shell am start -W -n "$PKG/.ProbeActivity" --es name "$name" "$@" > "$OUT/$name.am.txt" 2>&1
end=$(( $(date +%s) + TIMEOUT )); status=timeout
while [ "$(date +%s)" -lt "$end" ]; do
    if adb logcat -d -T "$t0" -s S0:W | grep -q "S0DONE $name"; then status=done; break; fi
    sleep 2
done
adb logcat -d -T "$t0" > "$OUT/$name.logcat.txt"
adb pull "/sdcard/Android/data/$PKG/files/result_$name.json" "$OUT/" > /dev/null 2>&1 || echo "no result file"
adb pull "/sdcard/Android/data/$PKG/files/scene_L.jpg" "$OUT/" > /dev/null 2>&1 || true
adb shell am force-stop "$PKG"
sleep 2
health > "$OUT/$name.health_after.txt"
echo "run $name: $status"
grep -E 'pid=' "$OUT/$name.health_before.txt" | tr '\n' ' '; echo
grep -E 'pid=' "$OUT/$name.health_after.txt" | tr '\n' ' '; echo
grep -iE 'F DEBUG|Fatal signal|abort|CameraService.*died|cameraserver.*died|HAL died|Camera.*crash' "$OUT/$name.logcat.txt" | head -20
b=$(grep -E 'pid=' "$OUT/$name.health_before.txt"); a=$(grep -E 'pid=' "$OUT/$name.health_after.txt")
if [ "$b" != "$a" ]; then echo "CAMERA SERVICE PIDS CHANGED (HAL or service restarted)"; fi
if ! grep -q 'cameraserver_pid=[0-9]' "$OUT/$name.health_after.txt" || ! grep -q 'Number of camera devices: 6' "$OUT/$name.health_after.txt"; then
    echo "CAMERA SERVICE NOT HEALTHY"; exit 3
fi
exit 0
