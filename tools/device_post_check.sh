#!/usr/bin/env bash
# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# Device check of Post to Gallery against the MOCK gallery (tools/mock_gallery_server.py),
# never the real one. NOT RUN YET (written 2026-11-25 with the feature; the client
# itself is tested end to end on the host: ./gradlew :android:testDebugUnitTest).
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
# end. A browser on the device is opened on the mock's claim page (the user's browser:
# it is left open; close it by hand if wanted).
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

MOCK_PID=""
cleanup() {
	ad shell setprop debug.dxrcam.gallery_origin "''" >/dev/null
	adb reverse --remove "tcp:$PORT" >/dev/null 2>&1
	ad shell am force-stop "$PKG" >/dev/null
	[ -n "$MOCK_PID" ] && kill "$MOCK_PID" 2>/dev/null
}
trap cleanup EXIT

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
wait_log "$T0" "camera: first frame" 40 >/dev/null && pass "camera streams" || { fail "camera streams"; exit 99; }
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
wait_log "$T" "gallery post: claim page opened in " 10 >/dev/null && pass "claim page opened" "$(applog "$T" | grep -oE 'opened in .*' | head -1)" || fail "claim page opened"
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

# ---- 5. cancel mid-upload -------------------------------------------------------------
mock slow_upload
T=$(now_dev); review post; sleep 3; review post # the second tap on the busy button cancels
wait_log "$T" "review: post to gallery: cancel" 10 >/dev/null && pass "cancel asked" || fail "cancel asked"
mock normal

# ---- 6. clean up the test still --------------------------------------------------------
review delete; sleep 3; review back
echo "post check: $NPASS PASS, $NFAIL FAIL -> $OUT"
exit $((NFAIL > 99 ? 99 : NFAIL))
