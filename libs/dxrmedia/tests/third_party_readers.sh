#!/bin/sh
# SPDX-License-Identifier: Apache-2.0
#
# Independent readers on the files stills_test / video_test wrote:
#   exiftool  — EXIF, XMP-dxr, MPF index, -validate; MP4 XMP uuid box
#   ffprobe   — MP4 metadata track
#   Python PIL — MPO frames (set DXR_PYTHON to an interpreter that has Pillow)
# Each tool is optional; exit 77 (skip) when none is present, 1 on any mismatch.
#
# usage: third_party_readers.sh <test-out dir> <dxrmedia-info>
set -u
OUT="$1"
INFO="$2"
PY="${DXR_PYTHON:-python3}"
fails=0
passed=0
skipped=0
ran=0

skip() {  # skip <tool> <number of checks it would have run>
	echo "  SKIPPED $1: not installed ($2 checks)"
	skipped=$((skipped + $2))
}

check() {  # check <description> <expected> <actual>
	if [ "$2" = "$3" ]; then
		echo "  ok   $1"
		passed=$((passed + 1))
	else
		echo "  FAIL $1: expected '$2', got '$3'"
		fails=$((fails + 1))
	fi
}

# dxrmedia-info classifies (exit 0 ours, 1 not ours).
"$INFO" "$OUT/dxr_full.jpg" >/dev/null; check "dxrmedia-info dxr_full.jpg is ours" 0 $?
"$INFO" "$OUT/thirdparty.mpo" >/dev/null; check "dxrmedia-info thirdparty.mpo is not ours" 1 $?
"$INFO" "$OUT/metadata_track.mp4" >/dev/null; check "dxrmedia-info metadata_track.mp4 is ours" 0 $?

if command -v exiftool >/dev/null 2>&1; then
	ran=1
	echo "exiftool $(exiftool -ver)"
	F="$OUT/dxr_full.jpg"
	check "MPF NumberOfImages" 5 "$(exiftool -s3 -MPF0:NumberOfImages "$F")"
	check "MPImage1 type" "Multi-frame Disparity" "$(exiftool -s3 -MPImage1:MPImageType "$F")"
	check "MPImage1 flags" "Representative image" "$(exiftool -s3 -MPImage1:MPImageFlags "$F")"
	check "MPImage2 type" "Multi-frame Disparity" "$(exiftool -s3 -MPImage2:MPImageType "$F")"
	check "MPImage3 type" "Undefined" "$(exiftool -s3 -MPImage3:MPImageType "$F")"
	check "EXIF Make" "ACME" "$(exiftool -s3 -IFD0:Make "$F")"
	check "EXIF Orientation" 1 "$(exiftool -s3 -n -IFD0:Orientation "$F")"
	check "EXIF ExposureTime" "1/120" "$(exiftool -s3 -ExifIFD:ExposureTime "$F")"
	check "EXIF UserComment" "DisplayXR stereo v1; rear" "$(exiftool -s3 -ExifIFD:UserComment "$F")"
	check "XMP-dxr Version" 1 "$(exiftool -s3 -XMP-dxr:Version "$F")"
	check "XMP-dxr Convergence" 0.0125 "$(exiftool -s3 -XMP-dxr:Convergence "$F")"
	check "XMP-dxr BaselineMm" 24.97 "$(exiftool -s3 -XMP-dxr:BaselineMm "$F")"
	check "XMP-dxr DisparityMapIndex" 2 "$(exiftool -s3 -XMP-dxr:DisparityMapIndex "$F")"
	cal="$(exiftool -s3 -XMP-dxr:Calibration "$F")"
	case "$cal" in '{"raw":{"size":[4032,3024]'*) check "XMP-dxr Calibration JSON" ok ok ;;
		*) check "XMP-dxr Calibration JSON" '{"raw":...' "$cal" ;; esac
	for f in dxr_full.jpg dxr_sbs.jpg dxr_pair_minimal.jpg; do
		check "exiftool -validate $f" OK "$(exiftool -s3 -validate "$OUT/$f")"
	done
	# The right view exiftool extracts by its own MPF parse is a JPEG of one eye's size.
	exiftool -b -MPImage2 "$F" > "$OUT/exiftool_mpimage2.jpg"
	check "exiftool MPImage2 size" "320x180" "$(exiftool -s3 -ImageSize "$OUT/exiftool_mpimage2.jpg")"
	check "SBS layout" "sbs-lr" "$(exiftool -s3 -XMP-dxr:Layout "$OUT/dxr_sbs.jpg")"
	check "SBS has no MPF" "" "$(exiftool -s3 -MPF0:NumberOfImages "$OUT/dxr_sbs.jpg")"
	check "third-party MPO has no dxr" "" "$(exiftool -s3 -XMP-dxr:Version "$OUT/thirdparty.mpo")"
	for f in metadata_track.mp4 hevc_moov_end_sbs.mp4 hevc_faststart_sbs.mp4 hevc_moov_free_sbs.mp4; do
		[ -f "$OUT/$f" ] || continue
		check "MP4 XMP-dxr Layout $f" "sbs-lr" "$(exiftool -s3 -XMP-dxr:Layout "$OUT/$f")"
		check "MP4 exiftool -validate $f" OK "$(exiftool -s3 -validate "$OUT/$f")"
	done
else
	skip exiftool 29
fi

if command -v ffprobe >/dev/null 2>&1; then
	ran=1
	M="$OUT/metadata_track.mp4"
	check "ffprobe metadata track tag" "mett" "$(ffprobe -v error -show_entries stream=codec_tag_string -of csv=p=0 "$M")"
	check "ffprobe metadata track type" "data" "$(ffprobe -v error -show_entries stream=codec_type -of csv=p=0 "$M")"
	check "ffprobe metadata track clean" "" "$(ffprobe -v error -show_entries stream=nb_frames "$M" 2>&1 >/dev/null)"
	check "ffprobe metadata packets" 5 "$(ffprobe -v error -count_packets -show_entries stream=nb_read_packets -of csv=p=0 "$M")"
else
	skip ffprobe 4
fi

if "$PY" -c "import PIL" >/dev/null 2>&1; then
	ran=1
	res="$("$PY" - "$OUT" <<'EOF'
import sys
from PIL import Image
out = sys.argv[1]
im = Image.open(out + "/dxr_full.jpg")
r = [im.format, str(getattr(im, "n_frames", 1)), "%dx%d" % im.size]
im.seek(1)
im.load()
r.append("%dx%d" % im.size)
# The PIL own MPF parse: absolute frame offsets (a private attribute; best effort).
offs = getattr(im, "_MpoImageFile__mpoffsets", None)
r.append(",".join(str(o) for o in offs) if offs else "?")
im2 = Image.open(out + "/thirdparty.mpo")
r.append(im2.format + ":" + str(im2.n_frames))
print(" ".join(r))
EOF
)"
	ours="$("$INFO" "$OUT/dxr_full.jpg" | awk '/^  \[[0-9]+\] offset/ {printf "%s%s", sep, $3; sep=","}')"
	check "PIL MPO (format frames size0 size1 offsets thirdparty)" "MPO 5 320x180 320x180 $ours MPO:2" "$res"
else
	skip "Python Pillow (set DXR_PYTHON)" 1
fi

# The XMP packet is well-formed XML 1.0 for a strict parser (Python's expat; stdlib).
if command -v python3 >/dev/null 2>&1; then
	ran=1
	res="$(python3 -I - "$OUT" <<'EOF2'
import sys, xml.dom.minidom
out = sys.argv[1]
ok = []
for name in ("dxr_full.jpg", "dxr_nasty_strings.jpg"):
    d = open(out + "/" + name, "rb").read()
    a = d.index(b"<?xpacket begin")
    b = d.index(b"<?xpacket end", a)
    b = d.index(b"?>", b) + 2
    xml.dom.minidom.parseString(d[a:b])
    ok.append(name)
print(" ".join(ok))
EOF2
)"
	check "XMP packets parse with expat" "dxr_full.jpg dxr_nasty_strings.jpg" "$res"
else
	skip python3 1
fi

[ "$ran" = 1 ] || { echo "third_party_readers: no independent reader installed, $skipped checks skipped"; exit 77; }
[ "$fails" = 0 ] || { echo "third_party_readers: $fails check(s) FAILED, $passed passed, $skipped checks skipped"; exit 1; }
if [ "$skipped" -gt 0 ]; then
	echo "third_party_readers: $passed checks passed, $skipped checks skipped"
else
	echo "third_party_readers: all $passed checks passed"
fi
