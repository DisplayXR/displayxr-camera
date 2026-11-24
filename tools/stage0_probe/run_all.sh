#!/usr/bin/env bash
# The stage-0 measurement sequence, in phases (each phase fits in one short pad-lock hold).
#   ANDROID_SERIAL=327343950099 S0_OUT=dir tools/stage0_probe/run_all.sh <phase> [stream WxH for stills]
# Phases: install | stream | focus_still | encode | combo_priv_jpeg | combo_yuv_jpeg | combo_priv_yuv | uninstall
# Stops at the first run that leaves the camera service unhealthy (run.sh exit 3).
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
RUN="$HERE/run.sh"
phase=$1; SW=${2:-1920}; SH=${3:-1440}
r() { "$RUN" "$@"; rc=$?; if [ $rc -eq 3 ]; then echo "STOP: camera service unhealthy after $1"; exit 3; fi; }

case "$phase" in
install)
    adb install -r -g "$HERE/app/build/outputs/apk/debug/app-debug.apk" ;;
stream)
    r chars --es test chars
    for s in 1280x960 1920x1440 2560x1920 3264x2448 4000x3000 4208x3120; do
        r "pair_yuv_$s" --es test pair --es fmt yuv --ei w "${s%x*}" --ei h "${s#*x}" --ei secs 10
    done
    for s in 1920x1440 2560x1920 3264x2448 4208x3120; do
        r "pair_priv_$s" --es test pair --es fmt priv --ei w "${s%x*}" --ei h "${s#*x}" --ei secs 10
    done ;;
focus_still)
    r focus --es test focus --ei w 1280 --ei h 960
    r "still_reconfig_${SW}x$SH" --es test still_reconfig --ei w "$SW" --ei h "$SH" --ei reps 3
    r still_jpeg --es test still_jpeg --ei reps 3 ;;
encode)
    r enc_3840x1080_paced --es test encode --ei w 3840 --ei h 1080 --ei bitrate 40000000 --ez paced true --ei frames 300
    r enc_3840x1080_unpaced --es test encode --ei w 3840 --ei h 1080 --ei bitrate 40000000 --ez paced false --ei frames 300
    r enc_5120x1440_paced --es test encode --ei w 5120 --ei h 1440 --ei bitrate 60000000 --ez paced true --ei frames 300
    r enc_5120x1440_unpaced --es test encode --ei w 5120 --ei h 1440 --ei bitrate 60000000 --ez paced false --ei frames 300 ;;
combo_priv_jpeg)
    r "combo_priv_${SW}x${SH}_jpeg" --es test still_combo --es fmt priv --ei w "$SW" --ei h "$SH" --es still jpeg --ei reps 3 ;;
combo_yuv_jpeg)
    r "combo_yuv_${SW}x${SH}_jpeg" --es test still_combo --es fmt yuv --ei w "$SW" --ei h "$SH" --es still jpeg --ei reps 3 ;;
combo_priv_yuv)
    r "combo_priv_${SW}x${SH}_yuvfull" --es test still_combo --es fmt priv --ei w "$SW" --ei h "$SH" --es still yuv --ei reps 3 ;;
uninstall)
    adb uninstall com.displayxr.camera.stage0 ;;
*) echo "unknown phase $phase"; exit 2 ;;
esac
