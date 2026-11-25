#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# Fast-start copies checked by ffmpeg / ffprobe: for every clip (the video_test outputs
# that are real HEVC, and the device clips in $3 when given, read only), the copy has its
# moov before mdat, and ffmpeg demuxes the SAME packets from source and copy: same packet
# count per stream (ffprobe) and the same per-stream hashes of the demuxed packets
# (ffmpeg -c copy -f streamhash). Exit 77 = skipped (no ffmpeg / no clips).
set -u
OUT=$1
FASTSTART=$2
CLIPS=${3:-}
command -v ffmpeg >/dev/null && command -v ffprobe >/dev/null || { echo "faststart_ffmpeg: no ffmpeg: SKIPPED"; exit 77; }
work="$OUT/faststart_ffmpeg"
mkdir -p "$work"
inputs=()
for f in "$OUT"/*.mp4; do
	case "$(basename "$f")" in fs_*|*faststart*) continue ;; esac
	ffprobe -v error -select_streams v:0 -show_entries stream=codec_name -of csv=p=0 "$f" 2>/dev/null | grep -q hevc && inputs+=("$f")
done
if [ -n "$CLIPS" ] && [ -d "$CLIPS" ]; then
	for f in "$CLIPS"/*_sbs.mp4; do [ -f "$f" ] && inputs+=("$f"); done
fi
[ ${#inputs[@]} -gt 0 ] || { echo "faststart_ffmpeg: no HEVC inputs: SKIPPED"; exit 77; }
fails=0 n=0
for src in "${inputs[@]}"; do
	dst="$work/$(basename "$src" .mp4)_faststart.mp4"
	if ! "$FASTSTART" "$src" "$dst" >/dev/null 2>"$work/err.txt"; then
		# A refused copy is right only for a source that is not a complete MP4 (the
		# video_test's deliberately truncated files): ffmpeg must find errors in it too.
		if ffprobe -v error -count_packets -show_entries stream=nb_read_packets "$src" 2>&1 >/dev/null | grep -q .; then
			echo "  $(basename "$src"): refused ($(cat "$work/err.txt")); the source is broken for ffmpeg too"
		else
			echo "FAIL $src: copy failed: $(cat "$work/err.txt")"; fails=$((fails + 1))
		fi
		continue
	fi
	# moov before mdat (top-level scan)
	order=$(python3 - "$dst" <<'PY'
import struct,sys
d=open(sys.argv[1],'rb').read();p=0;o=[]
while p+8<=len(d):
    s,=struct.unpack('>I',d[p:p+4]);t=d[p+4:p+8].decode('latin1')
    if s==1: s,=struct.unpack('>Q',d[p+8:p+16])
    if s==0: s=len(d)-p
    o.append(t);p+=s
print(' '.join(o))
PY
)
	case "$order" in *moov*mdat*) ;; *) echo "FAIL $src: copy order $order"; fails=$((fails + 1)) ;; esac
	pc() { ffprobe -v error -show_entries stream=index,nb_read_packets -count_packets -of csv=p=0 "$1"; }
	sh() { ffmpeg -v error -i "$1" -map 0 -c copy -f streamhash -hash sha256 - 2>/dev/null; }
	if [ "$(pc "$src")" != "$(pc "$dst")" ]; then echo "FAIL $src: packet counts differ"; fails=$((fails + 1)); fi
	hs=$(sh "$src"); hd=$(sh "$dst")
	if [ -z "$hs" ] || [ "$hs" != "$hd" ]; then echo "FAIL $src: stream hashes differ"; fails=$((fails + 1)); fi
	# every video frame decodes in the copy (as many as in the source)
	fs=$(ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$src")
	fd=$(ffprobe -v error -select_streams v:0 -count_frames -show_entries stream=nb_read_frames -of csv=p=0 "$dst")
	[ "$fs" = "$fd" ] || { echo "FAIL $src: decoded frames $fs vs $fd"; fails=$((fails + 1)); }
	echo "  $(basename "$src"): [$order] packets $(pc "$dst" | tr '\n' ' ')decoded frames $fd, stream hashes equal"
	n=$((n + 1))
done
echo "faststart_ffmpeg: $n clips, $fails failures"
[ $fails -eq 0 ]
