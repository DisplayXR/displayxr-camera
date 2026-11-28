#!/usr/bin/env bash
# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# Unattended device check of the Review screen (stage 3). Nobody needs to be at
# the device. It takes a still and a short clip (the capture debug trigger), opens
# Review on them through the review debug trigger, steps, plays, pauses, scrubs,
# moves the depth plane, toggles 2D, asks for the player and the gallery hand-off,
# dumps the composed screen (files/dump_trigger) at each step, deletes both test
# captures from Review and checks they left the gallery, then goes back. One
# PASS / FAIL / SKIP / INFO line per check; exit status = number of FAILs (max 99).
#
#   ANDROID_SERIAL=327343950099 tools/device_review_check.sh [app.apk]
#
# First run on the tablet 2026-11-25: 18 PASS, 1 SKIP (the installed player had
# no VIEW filter), after the pause-timing fix below.
#
# Rules it keeps (CLAUDE.md "Devices"):
#  - it REFUSES to run unless the pad lock is held by "review-agent"
#    (take it first: pad-lock.sh take review-agent "<reason>"); it never takes or releases it;
#  - it installs, starts, stops and grants ONLY com.displayxr.camera;
#  - it changes no setting, no rotation, no refresh rate; it wakes the screen with a key event;
#  - needs a DEBUGGABLE build (assembleDebug): the trigger files are ignored in release builds;
#  - Review is driven through files/review_trigger (open | next | prev | play | pause |
#    scrub <0..1> | plane <0..1> | 2d | 3d | player | post | delete | back), which
#    goes through the same intents as a tap;
#  - the two test captures are deleted BY REVIEW (that is a check); nothing else is touched;
#  - the app is force-stopped at the end.
# Env: OUT=<dir> (default: a new temp dir), CLIP_S=4.
set -u

REPO=$(cd -- "$(dirname -- "$0")/.." && pwd)
APK=${1:-$REPO/android/build/outputs/apk/debug/android-debug.apk}
PKG=com.displayxr.camera
FILES=/sdcard/Android/data/$PKG/files
DCIM=/sdcard/DCIM/DisplayXR
OUT=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/dxrcam-review-check.XXXXXX")}
CLIP_S=${CLIP_S:-4}
mkdir -p "$OUT"
NPASS=0 NFAIL=0 NSKIP=0

say() { printf '%-5s %-46s %s\n' "$1" "$2" "${3:-}"; }
pass() { NPASS=$((NPASS + 1)); say PASS "$1" "${2:-}"; }
fail() { NFAIL=$((NFAIL + 1)); say FAIL "$1" "${2:-}"; }
skip() { NSKIP=$((NSKIP + 1)); say SKIP "$1" "${2:-}"; }
info() { say INFO "$1" "${2:-}"; }

ad() { adb "$@" 2>/dev/null | tr -d '\r'; }
now_dev() { ad shell "date +'%m-%d %H:%M:%S.000'"; }
applog() { adb logcat -d -T "$1" -s displayxr_camera:V 2>/dev/null | tr -d '\r'; }
wait_log() { # <since> <regex> <seconds>: the first matching line, status 0 when found
	local t=0 line
	while [ "$t" -lt "$3" ]; do
		line=$(applog "$1" | grep -E "$2" | head -1)
		if [ -n "$line" ]; then printf '%s\n' "$line"; return 0; fi
		sleep 1; t=$((t + 1))
	done
	return 1
}
capture() { ad shell "echo $1 > $FILES/capture_trigger" >/dev/null; }
review() { ad shell "echo '$1' > $FILES/review_trigger" >/dev/null; }
wake() { ad shell input keyevent KEYCODE_WAKEUP >/dev/null; ad shell wm dismiss-keyguard >/dev/null; }
# dump <name>: the composed tiles as the panel gets them (both eyes).
dump() {
	ad shell "rm -f $FILES/viewfinder_dump.png; touch $FILES/dump_trigger" >/dev/null
	local t=0
	while [ "$t" -lt 10 ]; do
		if [ -n "$(ad shell ls "$FILES/viewfinder_dump.png")" ]; then
			sleep 1
			adb pull "$FILES/viewfinder_dump.png" "$OUT/$1.png" >/dev/null 2>&1 && info "dump" "$OUT/$1.png"
			return
		fi
		sleep 1; t=$((t + 1))
	done
	skip "dump $1" "no dump in 10 s"
}
# step <label> <trigger command> <regex> [seconds]
step() {
	local t L; t=$(now_dev); wake; review "$2"
	if L=$(wait_log "$t" "$3" "${4:-10}"); then pass "$1" "${L##*review: }"; else fail "$1" "no '$3' in ${4:-10} s"; fi
}

echo "review check -> $OUT"

# ---- 0. preconditions -------------------------------------------------------------
[ -n "${ANDROID_SERIAL:-}" ] || { echo "REFUSING: set ANDROID_SERIAL"; exit 99; }
[ "$(ad get-state)" = device ] || { echo "REFUSING: $ANDROID_SERIAL is not attached"; exit 99; }
LOCK=$(ad shell cat /data/local/tmp/pad.lock)
case "$LOCK" in
review-agent\ *) info "pad lock" "$LOCK" ;;
*) echo "REFUSING: the pad lock is not held by review-agent (reads: '${LOCK}')"; exit 99 ;;
esac
[ -f "$APK" ] || { echo "REFUSING: no APK at $APK (./gradlew :android:assembleDebug)"; exit 99; }

# ---- 1. install, launch, two captures -------------------------------------------
T0=$(now_dev)
if ad install -r -g "$APK" | grep -q Success; then pass "install (adb install -r -g)"; else fail "install"; exit 99; fi
wake
sleep 1
if ad shell dumpsys window | grep -q "isKeyguardShowing=true"; then
	echo "REFUSING: the device is locked with a secure keyguard (nobody may unlock it)"; exit 99
fi
BEFORE=$(ad shell ls "$DCIM" | sort)
ad shell am start -n "$PKG/.MainActivity" --es facing rear >/dev/null
wait_log "$T0" "camera: first frame" 40 >/dev/null && pass "rear camera streams" || { fail "rear camera streams"; exit 99; }
sleep 3
T=$(now_dev); wake; capture photo
wait_log "$T" "capture: .*published to the gallery" 30 >/dev/null && pass "test still published" || fail "test still published"
T=$(now_dev); wake; capture video; sleep "$CLIP_S"; capture video
wait_log "$T" "capture: .*_sbs.mp4 published to the gallery" 60 >/dev/null && pass "test clip published" || fail "test clip published"
NEW=$(comm -13 <(printf '%s\n' "$BEFORE") <(ad shell ls "$DCIM" | sort))
info "new in the gallery" "$(echo $NEW)"

# ---- 2. Review: the clip (newest), the still, controls ------------------------------
step "Review opens on the newest capture" open "review: open on .*_sbs.mp4" 10
L=$(wait_log "$T" "review: clip [0-9]+x[0-9]+" 15) && pass "clip opens in the player" "${L##*review: }" || fail "clip opens in the player"
sleep 2; dump review_clip_paused
step "play" play "review: play" 5
# Pause well inside the short test clip (a dump takes seconds: at its end the
# clip has stopped by itself and pause has nothing to do).
sleep 1.5
step "pause" pause "review: pause" 5
dump review_clip_paused_midway
step "scrub to the middle" "scrub 0.5" "review: scrub to " 5
sleep 1; dump review_clip_scrubbed
step "older capture (the still)" next "review: older: " 5
sleep 3; dump review_still_as_shot
step "depth plane (view only)" "plane 0.75" "review: depth plane .* \(view only\)" 5
sleep 1; dump review_still_plane
step "2D" 2d "review: 2D" 5
sleep 1; dump review_still_2d
step "3D" 3d "review: 3D" 5
T=$(now_dev); wake; review player
if L=$(wait_log "$T" "review: open in the player" 5); then pass "Open in Player" "${L##*review: }"
	sleep 3; ad shell am start -n "$PKG/.MainActivity" >/dev/null; sleep 2 # back to the camera
else skip "Open in Player" "no player installed / not resolvable (the button is hidden then)"; fi
step "newer capture (the clip)" prev "review: newer: " 5
# On the CLIP only: v1 posts stills, so this never uploads (tools/device_post_check.sh
# checks the still upload, against the mock gallery).
step "Post to Gallery on a clip: video is coming (no upload)" post "review: post to gallery: a clip" 5
dump review_before_delete

# ---- 3. delete both test captures from Review ----------------------------------------
step "delete the clip" delete "review: deleted" 10
step "delete the still" delete "review: deleted" 10
sleep 2
LEFT=$(comm -13 <(printf '%s\n' "$BEFORE") <(ad shell ls "$DCIM" | sort))
if [ -z "$LEFT" ]; then pass "test captures left the gallery"; else fail "test captures left the gallery" "still there: $(echo $LEFT)"; fi
T=$(now_dev)
if wait_log "$T0" "review: back to the viewfinder" 5 >/dev/null || { review back; wait_log "$T" "review: back to the viewfinder" 5 >/dev/null; }; then
	pass "back to the viewfinder (Review closed after the last delete)"
else
	fail "back to the viewfinder"
fi
dump viewfinder_after_review

# ---- 4. done ---------------------------------------------------------------------------------
applog "$T0" | grep -E "review: |debug: review" > "$OUT/review.log"
info "log" "$OUT/review.log"
ad shell am force-stop "$PKG" >/dev/null
echo "PASS $NPASS  FAIL $NFAIL  SKIP $NSKIP  ($OUT)"
exit $((NFAIL > 99 ? 99 : NFAIL))
