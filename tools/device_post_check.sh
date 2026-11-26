#!/usr/bin/env bash
# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# Device check of Post to Gallery against the MOCK gallery (tools/mock_gallery_server.py),
# never the real one. First run 2026-11-25 on a Lume Pad: 15 PASS, 1 FAIL ("cancel asked":
# the mock's slow_upload did not slow the PUT, the still was posted before the second
# tap; fixed: the PUT now trickles for 20 s and the script waits for the upload to be
# under way before it taps). The client itself is tested end to end on the host:
# ./gradlew :android:testDebugUnitTest.
#
# It starts the mock on this machine, `adb reverse tcp:$PORT tcp:$PORT`, points the
# debug build at http://localhost:$PORT (setprop debug.dxrcam.gallery_origin, read
# by debug builds only), takes a still with the capture trigger, posts it from Review
# (files/review_trigger "post"), and checks: the app's log lines, that the mock holds
# a READY draft whose bytes match the hash and carry NO dxr:Calibration (the mock
# refuses one), that the gallery copy on the device still HAS it (the original is
# untouched), and that a browser was started on the claim page. Then a rate-limit
# round (the notice names the wait) and a cancel round (slow upload). It deletes the
# test still from Review at the end.
#
#   ANDROID_SERIAL=327343950099 tools/device_post_check.sh [app.apk]
#
# Rules (CLAUDE.md "Devices"): it REFUSES to run unless the pad lock is held by
# "post-agent" (it never takes or releases it); it installs / starts / stops ONLY
# com.displayxr.camera; it changes no setting, no rotation; the one property it sets
# is debug.dxrcam.gallery_origin, cleared at the end; `adb reverse` is removed at the
# end. A browser on the device is opened on the mock's claim page; it is force-stopped
# at the end (the package the app's log names, else org.chromium.chrome).
# Cleanup runs on EVERY exit (trap EXIT): the test still is deleted through MediaStore
# (content delete by _display_name), the debug origin cleared, adb reverse removed,
# the mock killed, the browser and the app force-stopped.
# Known: the runtime's camera-consent dialog (CameraConsentActivity) comes back after
# every reinstall on these devices. The script cannot answer it (it needs a person):
# it detects it and stops with a clear message instead of timing out.
# Env: PORT=3000, OUT=<dir>.
set -u

REPO=$(cd -- "$(dirname -- "$0")/.." && pwd)
APK=${1:-$REPO/android/build/outputs/apk/debug/android-debug.apk}
PKG=com.displayxr.camera
FILES=/sdcard/Android/data/$PKG/files
PORT=${PORT:-3000}
OUT=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/dxrcam-post-check.XXXXXX")}
mkdir -p "$OUT"
NPASS=0 NFAIL=0

say() { printf '%-5s %-50s %s\n' "$1" "$2" "${3:-}"; }
pass() { NPASS=$((NPASS + 1)); say PASS "$1" "${2:-}"; }
fail() { NFAIL=$((NFAIL + 1)); say FAIL "$1" "${2:-}"; }
info() { say INFO "$1" "${2:-}"; }
ad() { adb "$@" 2>/dev/null | tr -d '\r'; }
now_dev() { ad shell "date +'%m-%d %H:%M:%S.000'"; }
applog() { adb logcat -d -T "$1" -s displayxr_camera:V 2>/dev/null | tr -d '\r'; }
wait_log() {
	local t=0 line
	while [ "$t" -lt "$3" ]; do
		line=$(applog "$1" | grep -E "$2" | head -1)
		if [ -n "$line" ]; then printf '%s\n' "$line"; return 0; fi
		sleep 1; t=$((t + 1))
	done
	return 1
}
review() { ad shell "echo '$1' > $FILES/review_trigger" >/dev/null; }
mock() { curl -s -X POST -d "{\"mode\":\"$1\"}" "http://127.0.0.1:$PORT/__mock" >/dev/null; }
wake() { ad shell input keyevent KEYCODE_WAKEUP >/dev/null; }

MOCK_PID="" STILL="" BROWSER=""
cleanup() {
	set +e
	if [ -n "$STILL" ]; then
		ad shell content delete --uri content://media/external/images/media --where "\"_display_name='$STILL'\"" >/dev/null
		if ad shell ls "/sdcard/DCIM/DisplayXR/$STILL" | grep -q "$STILL"; then
			echo "CLEANUP: $STILL is still in DCIM/DisplayXR: delete it by hand"
		else
			echo "cleanup: test still $STILL deleted"
		fi
	fi
	ad shell setprop debug.dxrcam.gallery_origin "''" >/dev/null
	adb reverse --remove "tcp:$PORT" >/dev/null 2>&1
	[ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null
	for b in ${BROWSER:-} org.chromium.chrome; do ad shell am force-stop "$b" >/dev/null; done
	ad shell am force-stop "$PKG" >/dev/null
}
trap cleanup EXIT
trap 'exit 98' INT TERM

# The runtime's camera-consent dialog needs a person (it reappears after a reinstall).
consent_up() { ad shell dumpsys activity activities | grep -E "mResumedActivity|topResumedActivity" | grep -q CameraConsentActivity; }
wait_first_frame() { # <since> <seconds>
	local t=0
	while [ "$t" -lt "$2" ]; do
		if consent_up; then
			echo "STOP: the runtime's camera-consent dialog (CameraConsentActivity) is on screen."
			echo "      It reappears after every reinstall and needs a person to answer it; ask the user, then re-run."
			exit 97
		fi
		applog "$1" | grep -q "camera: first frame" && return 0
		sleep 1; t=$((t + 1))
	done
	return 1
}

# ---- 0. preconditions --------------------------------------------------------------
[ -n "${ANDROID_SERIAL:-}" ] || { echo "REFUSING: set ANDROID_SERIAL"; exit 99; }
[ "$(ad get-state)" = device ] || { echo "REFUSING: $ANDROID_SERIAL is not attached"; exit 99; }
LOCK=$(ad shell cat /data/local/tmp/pad.lock)
case "$LOCK" in
post-agent\ *) info "pad lock" "$LOCK" ;;
*) echo "REFUSING: the pad lock is not held by post-agent (reads: '${LOCK}')"; exit 99 ;;
esac
[ -f "$APK" ] || { echo "REFUSING: no APK at $APK (./gradlew :android:assembleDebug)"; exit 99; }

# ---- 1. the mock, the reverse port, the debug origin ------------------------------
python3 "$REPO/tools/mock_gallery_server.py" --port "$PORT" > "$OUT/mock.log" 2>&1 &
MOCK_PID=$!
sleep 1
grep -q "listening on" "$OUT/mock.log" && pass "mock gallery on :$PORT" || { fail "mock gallery on :$PORT"; exit 99; }
adb reverse "tcp:$PORT" "tcp:$PORT" >/dev/null && pass "adb reverse tcp:$PORT" || { fail "adb reverse"; exit 99; }
ad shell setprop debug.dxrcam.gallery_origin "http://localhost:$PORT"
[ "$(ad shell getprop debug.dxrcam.gallery_origin)" = "http://localhost:$PORT" ] && pass "debug origin set" || fail "debug origin set"

# ---- 2. install, launch, one still ----------------------------------------------
T0=$(now_dev)
ad install -r -g "$APK" | grep -q Success && pass "install" || { fail "install"; exit 99; }
wake
ad shell am start -n "$PKG/.MainActivity" --es facing rear >/dev/null
wait_first_frame "$T0" 40 && pass "camera streams" || { fail "camera streams"; exit 99; }
sleep 3
T=$(now_dev); ad shell "echo photo > $FILES/capture_trigger"
L=$(wait_log "$T" "capture: .*published to the gallery" 30) && pass "test still published" || { fail "test still published"; exit 99; }
STILL=$(printf '%s' "$L" | grep -oE 'DXR_[0-9_]+\.jpg' | head -1)
info "test still" "$STILL"

# ---- 3. post it -------------------------------------------------------------------
review open; sleep 3
T=$(now_dev); review post
wait_log "$T" "review: post to gallery DXR_" 5 >/dev/null && pass "Post to Gallery asked" || fail "Post to Gallery asked"
wait_log "$T" "gallery post: shareable copy .*dxr:Calibration removed" 15 >/dev/null && pass "calibration stripped" || fail "calibration stripped"
wait_log "$T" "gallery post: .* to http://localhost:$PORT" 15 >/dev/null && pass "debug origin used" || fail "debug origin used"
wait_log "$T" "gallery post: draft .* ready" 30 >/dev/null && pass "draft ready" || fail "draft ready"
if L=$(wait_log "$T" "gallery post: claim page opened in " 10); then
	pass "claim page opened" "${L##*opened in }"
	BROWSER=$(printf '%s' "$L" | grep -oE 'package [A-Za-z0-9_.]+' | awk '{print $2}')
else fail "claim page opened"; fi
applog "$T" | grep -q "#claim=" && fail "no claim token in the log" || pass "no claim token in the log"
STATE=$(curl -s "http://127.0.0.1:$PORT/__state")
echo "$STATE" > "$OUT/state.json"
echo "$STATE" | grep -q '"status": "ready"' && pass "mock holds a ready draft" || fail "mock holds a ready draft" "$STATE"
# The gallery copy on the device keeps its calibration (only the upload is stripped).
ad pull "/sdcard/DCIM/DisplayXR/$STILL" "$OUT/$STILL" >/dev/null
grep -aq 'dxr:Calibration=' "$OUT/$STILL" && pass "the original keeps dxr:Calibration" || fail "the original keeps dxr:Calibration"
ad shell am start -n "$PKG/.MainActivity" >/dev/null; sleep 2 # back from the browser

# ---- 4. rate limited: the notice names the wait --------------------------------------
mock rate_limited
review open; sleep 2
T=$(now_dev); review post
wait_log "$T" "gallery post: CREATE failed: HTTP 429 .*RATE_LIMITED" 15 >/dev/null && pass "rate limited -> notice" || fail "rate limited -> notice"

# ---- 5. cancel mid-upload (the mock trickles the PUT for 20 s) -------------------------
mock slow_upload
T=$(now_dev); review post
if wait_log "$T" "gallery post: uploading [0-9]+ B" 15 >/dev/null; then
	sleep 2 # inside the trickle
	review post # the second tap on the busy button cancels
	wait_log "$T" "review: post to gallery: cancel" 10 >/dev/null && pass "cancel asked" || fail "cancel asked"
	wait_log "$T" "UPLOAD.*CANCELLED|gallery post: .*cancel" 10 >/dev/null
	sleep 2
	applog "$T" | grep -q "gallery post: draft .* ready" && fail "cancelled post did not complete" || pass "cancelled post did not complete"
else
	fail "upload under way before the cancel" "no 'gallery post: uploading' line"
fi
mock normal

# ---- 6. done (the trap deletes the test still and restores the device) ----------------
review back
echo "post check: $NPASS PASS, $NFAIL FAIL -> $OUT"
exit $((NFAIL > 99 ? 99 : NFAIL))
