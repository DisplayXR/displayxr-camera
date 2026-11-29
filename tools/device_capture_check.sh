#!/usr/bin/env bash
# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# Unattended device check of the capture stage (PR #10). Nobody needs to be at the
# device. It takes a rear still, a front still, a 5 s clip with sound and a 5 s clip
# without (RECORD_AUDIO revoked + user-fixed, so Android refuses without a dialog),
# pulls what the app published to DCIM/DisplayXR, and checks every file with
# dxrmedia-info, exiftool and ffprobe plus the app's own log lines. One
# PASS / FAIL / SKIP / INFO line per check; exit status = number of FAILs (max 99).
#
#   ANDROID_SERIAL=327343950099 tools/device_capture_check.sh [app.apk]
#
# Rules it keeps (CLAUDE.md "Devices"):
#  - it REFUSES to run unless the pad lock is held by "capture-agent"
#    (take it first: pad-lock.sh take capture-agent "<reason>"); it never takes or releases it;
#  - it installs, starts, stops, grants and revokes ONLY com.displayxr.camera;
#  - it changes no setting, no rotation, no refresh rate; it wakes the screen with a key event;
#  - needs a DEBUGGABLE build (assembleDebug): the trigger file is ignored in release builds;
#  - the shutter is pressed through the app's debug file trigger
#    (files/capture_trigger: photo | video | pause | front | rear), the same path as a tap;
#  - the test captures it published are removed from the gallery afterwards (KEEP=1 keeps them);
#  - the app is force-stopped at the end.
# Env: OUT=<dir> (default: a new temp dir), KEEP=1, CLIP_S=5.
set -u

REPO=$(cd -- "$(dirname -- "$0")/.." && pwd)
APK=${1:-$REPO/android/build/outputs/apk/debug/android-debug.apk}
PKG=com.displayxr.camera
FILES=/sdcard/Android/data/$PKG/files
DCIM=/sdcard/DCIM/DisplayXR
OUT=${OUT:-$(mktemp -d "${TMPDIR:-/tmp}/dxrcam-capture-check.XXXXXX")}
CLIP_S=${CLIP_S:-5}
NPASS=0 NFAIL=0 NSKIP=0

say() { printf '%-5s %-46s %s\n' "$1" "$2" "${3:-}"; }
pass() { NPASS=$((NPASS + 1)); say PASS "$1" "${2:-}"; }
fail() { NFAIL=$((NFAIL + 1)); say FAIL "$1" "${2:-}"; }
skip() { NSKIP=$((NSKIP + 1)); say SKIP "$1" "${2:-}"; }
info() { say INFO "$1" "${2:-}"; }
check() { if [ "$2" = 1 ]; then pass "$1" "${3:-}"; else fail "$1" "${3:-}"; fi; }

ad() { adb "$@" 2>/dev/null | tr -d '\r'; }
# Quoted for the REMOTE shell: adb joins its arguments, and an unquoted format
# with a space reaches `date` as two words (logcat -T then rejects '11-25').
now_dev() { ad shell "date +'%m-%d %H:%M:%S.000'"; }
applog() { adb logcat -d -T "$1" -s displayxr_camera:V 2>/dev/null | tr -d '\r'; }
# wait_log <since> <regex> <seconds>: prints the first matching line, status 0 when found.
wait_log() {
	local t=0 line
	while [ "$t" -lt "$3" ]; do
		line=$(applog "$1" | grep -E "$2" | head -1)
		if [ -n "$line" ]; then printf '%s\n' "$line"; return 0; fi
		sleep 1; t=$((t + 1))
	done
	return 1
}
trigger() { ad shell "echo $1 > $FILES/capture_trigger" >/dev/null; }
# Wake the screen and dismiss a NON-secure keyguard (transient, no setting written):
# a locked device withholds the camera (the runtime sees the session not visible).
# The app keeps the screen on while it is in front.
wake() { ad shell input keyevent KEYCODE_WAKEUP >/dev/null; ad shell wm dismiss-keyguard >/dev/null; }
launch() { ad shell am start -n "$PKG/.MainActivity" --es facing "$1" >/dev/null; }

echo "capture check -> $OUT"

# ---- 0. preconditions -------------------------------------------------------------
[ -n "${ANDROID_SERIAL:-}" ] || { echo "REFUSING: set ANDROID_SERIAL"; exit 99; }
[ "$(ad get-state)" = device ] || { echo "REFUSING: $ANDROID_SERIAL is not attached"; exit 99; }
LOCK=$(ad shell cat /data/local/tmp/pad.lock)
case "$LOCK" in
capture-agent\ *) info "pad lock" "$LOCK" ;;
*) echo "REFUSING: the pad lock is not held by capture-agent (reads: '${LOCK}')"; exit 99 ;;
esac
[ -f "$APK" ] || { echo "REFUSING: no APK at $APK (./gradlew :android:assembleDebug)"; exit 99; }
for tool in exiftool ffprobe cmake; do command -v "$tool" >/dev/null || echo "note: $tool not found: its checks are skipped"; done
INFO_BIN=$OUT/dxm/dxrmedia-info
# The format library is the public DisplayXR/displayxr-media at the tag cmake/dxrmedia.cmake pins
# (or DXRMEDIA_SOURCE_DIR, a local checkout).
DXM_TAG=$(grep -oE 'DXRMEDIA_GIT_TAG "v[0-9.]+"' "$REPO/cmake/dxrmedia.cmake" | grep -oE 'v[0-9.]+')
DXM_SRC=${DXRMEDIA_SOURCE_DIR:-$OUT/dxm-src}
if [ -z "${DXRMEDIA_SOURCE_DIR:-}" ] && [ ! -d "$DXM_SRC" ]; then
	git clone -q --depth 1 --branch "$DXM_TAG" https://github.com/DisplayXR/displayxr-media.git "$DXM_SRC" 2>/dev/null || true
fi
if cmake -S "$DXM_SRC" -B "$OUT/dxm" -DCMAKE_BUILD_TYPE=Release -DDXRMEDIA_BUILD_TESTS=OFF -DDXRMEDIA_BUILD_TOOLS=ON >/dev/null 2>&1 &&
	cmake --build "$OUT/dxm" --target dxrmedia-info -j8 >/dev/null 2>&1; then
	info "dxrmedia-info" "built from displayxr-media ${DXRMEDIA_SOURCE_DIR:-$DXM_TAG}"
else
	INFO_BIN=""
	fail "dxrmedia-info build"
fi

# ---- 1. install, launch the rear camera --------------------------------------------
T0=$(now_dev)
if ad install -r -g "$APK" | grep -q Success; then pass "install (adb install -r -g)"; else fail "install"; exit 99; fi
ad shell pm grant "$PKG" android.permission.RECORD_AUDIO >/dev/null
ad shell pm clear-permission-flags "$PKG" android.permission.RECORD_AUDIO user-fixed >/dev/null
BEFORE=$(ad shell ls "$DCIM" | sort)
wake
sleep 1
if ad shell dumpsys window | grep -q "isKeyguardShowing=true"; then
	echo "REFUSING: the device is locked with a secure keyguard (nobody may unlock it)"; exit 99
fi
launch rear
if L=$(wait_log "$T0" "camera: first frame" 40); then pass "rear camera streams" "${L##*: first frame }"; else fail "rear camera streams" "no first frame in 40 s"; fi
wait_log "$T0" "capture: ready" 5 | sed 's/^/      /'
sleep 3 # a few convergence probes

# ---- 2. stills -----------------------------------------------------------------------
still() { # <label>
	local t; t=$(now_dev); wake; trigger photo
	local L
	if L=$(wait_log "$t" "still: (saved|NOT saved)" 25); then
		case "$L" in
		*"still: saved"*) pass "$1 still saved" "${L##*still: saved }" ;;
		*) fail "$1 still saved" "${L##*still: }" ;;
		esac
	else
		fail "$1 still saved" "no result line in 25 s"
	fi
	applog "$t" | grep -E "still: (full resolution|storing the stream frame|rectifying on the CPU|GPU rectification|CPU rectification)|camera: still" | sed 's/^/      /'
	if applog "$t" | grep -q "rectifying on the CPU"; then fail "$1 still rectified on the GPU" "CPU fallback (reason above)"; else pass "$1 still rectified on the GPU"; fi
	if applog "$t" | grep -q "still: storing the stream frame on screen"; then
		fail "$1 still from the full-resolution request" "fell back to the stream frame (reason above)"
	else
		pass "$1 still from the full-resolution request"
	fi
}
still rear
T=$(now_dev); wake; trigger front
if wait_log "$T" "camera: first frame" 30 >/dev/null; then pass "front camera streams"; sleep 3; still front; else skip "front still" "the front camera did not stream in 30 s"; fi
T=$(now_dev); trigger rear; wait_log "$T" "camera: first frame" 30 >/dev/null || fail "back to the rear camera"
sleep 2

# ---- 3. clips --------------------------------------------------------------------------
clip() { # <label>
	local t; t=$(now_dev); wake; trigger video
	local L
	if ! L=$(wait_log "$t" "video: (recording |NOT started|asking)" 15); then fail "$1: recording starts" "no line in 15 s"; return; fi
	case "$L" in *"NOT started"*) fail "$1: recording starts" "${L##*video: }"; return ;; esac
	wait_log "$t" "video: recording " 15 >/dev/null || { fail "$1: recording starts" "never started"; return; }
	pass "$1: recording starts" "$(applog "$t" | grep -E 'video: recording ' | head -1 | sed 's/.*video: recording //')"
	sleep "$CLIP_S"
	wake; trigger video
	if L=$(wait_log "$t" "video: (saved|NOT saved)" 40); then
		case "$L" in *"video: saved"*) pass "$1: clip saved" "${L##*video: saved }" ;; *) fail "$1: clip saved" "${L##*video: }" ;; esac
	else
		fail "$1: clip saved" "no result line in 40 s"
	fi
	applog "$t" | grep -E "video: (stop|finalize|encoder output|muxer started|encoder surface|RECORD_AUDIO|the microphone|no audio|the HEVC|the AAC)|recording: viewfinder|capture: notice" | tail -14 | sed 's/^/      /'
	if applog "$t" | grep -q "capture: notice"; then fail "$1: the clip ran to the user's stop" "$(applog "$t" | grep -o 'notice: .*' | head -1)"; fi
	if applog "$t" | grep -q "MediaMuxer refused the timed metadata track"; then fail "$1: MediaMuxer accepted the metadata track"; else
		if applog "$t" | grep -q "metadata [0-9]"; then pass "$1: MediaMuxer accepted the metadata track" "$(applog "$t" | grep -o 'tracks: video.*' | head -1)"; else skip "$1: MediaMuxer accepted the metadata track" "no muxer line"; fi
	fi
	L=$(applog "$t" | grep "video: finalize" | head -1)
	case "$L" in
	*"finalize OK"*) pass "$1: mp4_finalize_fd" ;;
	"") fail "$1: mp4_finalize_fd" "no finalize line" ;;
	*) fail "$1: mp4_finalize_fd" "${L##*finalize }" ;;
	esac
	case "$L" in
	*"before mdat"*) info "$1: moov" "before mdat (fast start)" ;;
	*"AT THE END"*) info "$1: moov" "at the end of the file (not fast start)" ;;
	esac
}
clip "clip with sound"

# Without sound: RECORD_AUDIO revoked and user-fixed, so the app's request is refused
# with no dialog (the app then records silently). Revoking stops the app's process.
NOAUDIO=0
ad shell pm revoke "$PKG" android.permission.RECORD_AUDIO >/dev/null
if ad shell pm set-permission-flags "$PKG" android.permission.RECORD_AUDIO user-fixed 2>&1 | grep -qiE "error|unknown|exception"; then
	skip "clip without sound" "pm set-permission-flags is not available: it would need a person at the dialog"
else
	NOAUDIO=1
	T=$(now_dev); wake; launch rear
	if wait_log "$T" "camera: first frame" 40 >/dev/null; then sleep 3; clip "clip without sound"; else fail "clip without sound" "the camera did not restart"; fi
	if applog "$T" | grep -qE "recording without sound|RECORD_AUDIO refused|no sound"; then pass "clip without sound: recorded silent"; else fail "clip without sound: recorded silent" "no 'without sound' line"; fi
fi
ad shell pm clear-permission-flags "$PKG" android.permission.RECORD_AUDIO user-fixed >/dev/null
ad shell pm grant "$PKG" android.permission.RECORD_AUDIO >/dev/null

# ---- 4. publish + pull -----------------------------------------------------------------
sleep 4
applog "$T0" > "$OUT/app.log"
NPUB=$(grep -c "published to the gallery" "$OUT/app.log")
NNOT=$(grep -c "NOT published" "$OUT/app.log")
check "publish to MediaStore DCIM/DisplayXR" "$([ "$NNOT" = 0 ] && [ "$NPUB" -ge 1 ] && echo 1 || echo 0)" "$NPUB published, $NNOT kept private"
LEFT=$(ad shell ls "$FILES/captures" | grep -cE '\.(jpg|mp4)$')
check "no file left in app-private storage" "$([ "$LEFT" = 0 ] && echo 1 || echo 0)" "$LEFT left"
AFTER=$(ad shell ls "$DCIM" | sort)
NEW=$(comm -13 <(printf '%s\n' "$BEFORE") <(printf '%s\n' "$AFTER") | grep -E '^DXR_.*\.(jpg|mp4)$')
for f in $NEW; do ad pull "$DCIM/$f" "$OUT/$f" >/dev/null; done
info "pulled" "$(echo $NEW)"

# ---- 5. the files ------------------------------------------------------------------------
NJ=0 NV=0
for f in $NEW; do
	p=$OUT/$f
	sz=$(wc -c <"$p" | tr -d ' ')
	case "$f" in
	*.jpg)
		NJ=$((NJ + 1))
		info "$f" "$((sz / 1024)) KB"
		if [ -n "$INFO_BIN" ]; then
			"$INFO_BIN" "$p" >"$p.info.txt" 2>&1; rc=$?
			check "$f: dxrmedia-info: ours" "$([ $rc = 0 ] && echo 1 || echo 0)" "exit $rc"
			check "$f: MPF pair (left + right)" "$(grep -q '\] .*right' "$p.info.txt" && echo 1 || echo 0)"
			check "$f: dxr:Layout mpf-pair, Rectified true" "$(grep -qE 'Layout +mpf-pair' "$p.info.txt" && grep -qE 'Rectified +true' "$p.info.txt" && echo 1 || echo 0)"
			if grep -qE '^ +Convergence ' "$p.info.txt"; then pass "$f: dxr:Convergence present"; else info "$f: dxr:Convergence absent" "the viewfinder had no estimate then (unknown = absent, FORMAT.md 0)"; fi
			info "$f: XMP fields" "$(grep -E '^ +(Convergence|EyeWidth|EyeHeight|PixelSource|SourceLossy|CameraName|Facing) ' "$p.info.txt" | awk '{print $1"="$2}' | tr '\n' ' ')"
			check "$f: calibration JSON present" "$(grep -qE '^ +Calibration +\{' "$p.info.txt" && echo 1 || echo 0)" "$(grep -o 'vertical_[a-z]*":[-0-9.e]*' "$p.info.txt" | tr '\n' ' ')"
		fi
		if command -v exiftool >/dev/null; then
			v=$(exiftool -s3 -validate "$p" 2>/dev/null)
			check "$f: exiftool -validate" "$([ "$v" = OK ] && echo 1 || echo 0)" "$v"
			check "$f: exiftool sees 2 MPF images" "$([ "$(exiftool -s3 -NumberOfImages "$p")" = 2 ] && echo 1 || echo 0)"
		else skip "$f: exiftool"; fi
		;;
	*.mp4)
		NV=$((NV + 1))
		info "$f" "$((sz / 1024)) KB"
		if [ -n "$INFO_BIN" ]; then
			"$INFO_BIN" "$p" --samples 3 >"$p.info.txt" 2>&1; rc=$?
			check "$f: dxrmedia-info: ours (XMP)" "$([ $rc = 0 ] && echo 1 || echo 0)" "exit $rc"
			check "$f: hvc1 carries st3d left-right" "$(grep -q "st3d mode 2" "$p.info.txt" && echo 1 || echo 0)"
			MT=$(grep -c "<- DisplayXR metadata" "$p.info.txt")
			check "$f: DisplayXR metadata track in the file" "$([ "$MT" -ge 1 ] && echo 1 || echo 0)" "$(grep "<- DisplayXR metadata" "$p.info.txt" | sed 's/^ *//')"
			VS=$(grep -E "handler 'vide'" "$p.info.txt" | grep -oE 'samples [0-9]+' | head -1 | awk '{print $2}')
			MS=$(grep "<- DisplayXR metadata" "$p.info.txt" | grep -oE 'samples [0-9]+' | awk '{print $2}')
			if [ -n "$MS" ]; then check "$f: one metadata sample per video frame" "$([ "$VS" = "$MS" ] && echo 1 || echo 0)" "video $VS, metadata $MS"; fi
			TOP=$(grep "top-level boxes" "$p.info.txt" | sed 's/top-level boxes: //')
			case "$TOP" in *moov*mdat*) info "$f: moov" "before mdat: $TOP" ;; *) info "$f: moov" "after mdat (not fast start): $TOP" ;; esac
			check "$f: dxr:Layout sbs-lr" "$(grep -qE 'Layout +sbs-lr' "$p.info.txt" && echo 1 || echo 0)" "$(grep -E '^ +(Convergence|EyeWidth|EyeHeight|PixelSource) ' "$p.info.txt" | awk '{print $1"="$2}' | tr '\n' ' ')"
		fi
		if command -v ffprobe >/dev/null; then
			ffprobe -v error -show_streams -show_format -of flat "$p" >"$p.ffprobe.txt" 2>&1
			V=$(grep -E 'streams.stream.[0-9]+.codec_name="hevc"' "$p.ffprobe.txt" | head -1 | cut -d. -f3)
			check "$f: ffprobe: HEVC video" "$([ -n "$V" ] && echo 1 || echo 0)" "$(grep -E "stream.$V.(width|height|avg_frame_rate|nb_frames|color_space|color_range)=" "$p.ffprobe.txt" | sed 's/.*stream.[0-9]*.//' | tr '\n' ' ')"
			HAS_A=$(grep -cE 'codec_name="aac"' "$p.ffprobe.txt")
			case "$f" in
			*) # the first clip had sound, the second not: report what ffprobe sees
				info "$f: audio streams" "$HAS_A aac ($(grep -E 'sample_rate=|channels=' "$p.ffprobe.txt" | sed 's/.*stream.[0-9]*.//' | tr '\n' ' '))" ;;
			esac
			D=$(grep -E '^format.duration=' "$p.ffprobe.txt" | cut -d'"' -f2)
			check "$f: ffprobe duration ~${CLIP_S} s" "$(awk -v d="${D:-0}" -v c="$CLIP_S" 'BEGIN{print (d > c - 1.5 && d < c + 2.5) ? 1 : 0}')" "${D:-?} s"
			info "$f: ffprobe data streams" "$(grep -cE 'codec_type="data"' "$p.ffprobe.txt")"
		else skip "$f: ffprobe"; fi
		;;
	esac
done
check "two stills in the gallery" "$([ "$NJ" -ge 2 ] && echo 1 || echo 0)" "$NJ"
check "clips in the gallery ($((1 + NOAUDIO)) expected)" "$([ "$NV" -ge $((1 + NOAUDIO)) ] && echo 1 || echo 0)" "$NV"
if [ "$NV" -ge 2 ]; then
	A1=$(grep -c 'codec_name="aac"' "$(ls "$OUT"/*.mp4.ffprobe.txt | head -1)")
	A2=$(grep -c 'codec_name="aac"' "$(ls "$OUT"/*.mp4.ffprobe.txt | tail -1)")
	check "first clip has sound, second has none" "$([ "$A1" -ge 1 ] && [ "$A2" = 0 ] && echo 1 || echo 0)" "aac streams: $A1 / $A2"
fi

# ---- 6. measurements from the log ------------------------------------------------------------
echo "measurements (app log, $OUT/app.log):"
grep -E "still: saved|video: saved|video: stop|recording: viewfinder|viewfinder: render" "$OUT/app.log" | grep -vE "viewfinder: render" | sed 's/^.*displayxr_camera: /  /'
grep -E "viewfinder: render" "$OUT/app.log" | tail -3 | sed 's/^.*displayxr_camera: /  /'

# ---- 7. clean up --------------------------------------------------------------------------------
ad shell am force-stop "$PKG" >/dev/null
if [ "${KEEP:-0}" != 1 ]; then
	for f in $NEW; do
		case "$f" in *.mp4) U=content://media/external/video/media ;; *) U=content://media/external/images/media ;; esac
		ad shell content delete --uri "$U" --where "_display_name=\\'$f\\'" >/dev/null
	done
	info "gallery" "the test captures were removed (KEEP=1 keeps them); copies are in $OUT"
fi
echo "summary: $NPASS pass, $NFAIL fail, $NSKIP skip  ($OUT)"
exit $((NFAIL > 99 ? 99 : NFAIL))
