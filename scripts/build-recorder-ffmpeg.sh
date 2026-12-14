#!/usr/bin/env bash
# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
#
# Build the ENCODE-ONLY FFmpeg the desktop recorder (src/desktop/recorder/) uses:
# libavcodec + libavutil, shared, LGPL v2.1+ (no --enable-gpl, no --enable-nonfree,
# no x264 / x265). No libavformat: the recorder writes its own MP4 (mp4_writer.h).
#
#   macOS     hevc / h264 through VideoToolbox, aac. Needs the Xcode command line tools.
#   Windows   hevc / h264 through Media Foundation, NVENC, Quick Sync (libvpl, linked
#             in) and AMF, aac. MSVC; run under MSYS2 bash with the MSVC environment
#             (cl, nmake, cmake) and GNU make. Every GPU library is loaded at run time:
#             the DLLs start on a PC with none of them.
#
# Adapted from the DisplayXR Media Player's decode-only build (its
# scripts/build-ffmpeg-slim.sh), same FFmpeg commit. The result holds
#   include/ lib/ [bin/]  licenses/   (licence texts, the configuration, where the source is)
# and is kept when it is already there (a stamp of this script).
#
#   RECORDER_FFMPEG_PREFIX=<out>  RECORDER_FFMPEG_WORK=<scratch>  scripts/build-recorder-ffmpeg.sh
set -euo pipefail

FFMPEG_SHA=e8031e5b9ad2def2a8ff51ca674f708812a7ec29 # 8.x: avcodec 62, avutil 60; the media player's pin
NVCODEC_TAG=n12.2.72.0                              # drivers from 2023 on; a newer header asks for a newer driver
AMF_TAG=v1.5.0
VPL_TAG=v2.15.0

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
PREFIX="${RECORDER_FFMPEG_PREFIX:-$ROOT/build-recorder-ffmpeg/install}"
WORK="${RECORDER_FFMPEG_WORK:-$ROOT/build-recorder-ffmpeg/work}"
SRC="$WORK/ffmpeg-src"
export GIT_TERMINAL_PROMPT=0

case "$(uname -s)" in
    Darwin) OS=macos; STAMP_TOOL="shasum -a 256" ;;
    MINGW*|MSYS*|CYGWIN*) OS=windows; STAMP_TOOL=sha256sum ;;
    *) echo "error: macOS and Windows only so far" >&2; exit 1 ;;
esac
STAMP="$(tr -d '\r' < "$0" | $STAMP_TOOL | cut -c1-40) $(uname -m) ${MACOSX_DEPLOYMENT_TARGET:-}"
if [ -f "$PREFIX/.stamp" ] && [ "$(cat "$PREFIX/.stamp")" = "$STAMP" ]; then
    echo "==> recorder FFmpeg is already at $PREFIX"
    exit 0
fi
mkdir -p "$WORK"

# fetch <dir> <url> <commit or tag>: that state of a repository, shallow.
fetch() {
    [ -f "$1/.fetched-$3" ] && return 0
    rm -rf "$1"
    git init -q "$1"
    git -C "$1" config core.autocrlf false
    git -C "$1" fetch -q --depth 1 "$2" "$3"
    git -C "$1" checkout -q FETCH_HEAD
    touch "$1/.fetched-$3"
}
fetch "$SRC" https://github.com/FFmpeg/FFmpeg.git "$FFMPEG_SHA"

FLAGS=(
    --prefix="$PREFIX"
    --enable-shared --disable-static
    --disable-everything --disable-autodetect
    --disable-programs --disable-doc --disable-debug
    --disable-avdevice --disable-avfilter --disable-avformat
    --disable-swscale --disable-swresample --disable-network
)
WANT=(CONFIG_AAC_ENCODER)

if [ "$OS" = macos ]; then
    export MACOSX_DEPLOYMENT_TARGET="${MACOSX_DEPLOYMENT_TARGET:-13.0}"
    JOBS="$(sysctl -n hw.ncpu)"
    # @rpath names: the libraries travel beside the app.
    FLAGS+=(
        --install-name-dir=@rpath
        --extra-cflags="-mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET"
        --extra-ldflags="-mmacosx-version-min=$MACOSX_DEPLOYMENT_TARGET"
        --enable-videotoolbox
        --enable-encoder=aac,hevc_videotoolbox,h264_videotoolbox
    )
    [ "$(uname -m)" = arm64 ] || FLAGS+=(--disable-x86asm)
    WANT+=(CONFIG_HEVC_VIDEOTOOLBOX_ENCODER CONFIG_H264_VIDEOTOOLBOX_ENCODER)
else
    JOBS="$(nproc)"
    clpath="$(command -v cl || true)"
    [ -n "$clpath" ] || { echo "error: cl is not on PATH: run in an MSVC environment" >&2; exit 1; }
    PATH="$(dirname "$clpath"):$PATH" # MSVC's link.exe before the shell's
    export PATH
    DEPS="$WORK/deps"
    DEPS_W="$(cygpath -m "$DEPS")" # D:/...: survives make and sh, and cl takes it
    mkdir -p "$DEPS/include" "$DEPS/lib" "$DEPS/pc"

    # Headers only (MIT): the NVIDIA and AMD libraries come with the graphics driver.
    fetch "$WORK/nv-codec-headers" https://github.com/FFmpeg/nv-codec-headers.git "$NVCODEC_TAG"
    cp -R "$WORK/nv-codec-headers/include/ffnvcodec" "$DEPS/include/"
    fetch "$WORK/amf" https://github.com/GPUOpen-LibrariesAndSDKs/AMF.git "$AMF_TAG"
    mkdir -p "$DEPS/include/AMF"
    cp -R "$WORK/amf/amf/public/include/." "$DEPS/include/AMF/"

    # Intel's dispatcher (MIT), static with the static C runtime like FFmpeg's own build.
    fetch "$WORK/libvpl" https://github.com/intel/libvpl.git "$VPL_TAG"
    if [ ! -f "$DEPS/lib/vpl.lib" ]; then
        cmake -S "$(cygpath -m "$WORK/libvpl")" -B "$(cygpath -m "$WORK/libvpl/_build")" -G "NMake Makefiles" \
            -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$DEPS_W" -DBUILD_SHARED_LIBS=OFF \
            -DCMAKE_POLICY_DEFAULT_CMP0091=NEW -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded -DUSE_MSVC_STATIC_RUNTIME=ON \
            -DBUILD_TESTS=OFF -DBUILD_EXAMPLES=OFF -DINSTALL_EXAMPLES=OFF
        cmake --build "$(cygpath -m "$WORK/libvpl/_build")"
        cmake --install "$(cygpath -m "$WORK/libvpl/_build")"
        [ -f "$DEPS/lib/vpl.lib" ] || { echo "error: libvpl built no vpl.lib" >&2; ls -R "$DEPS/lib" >&2; exit 1; }
    fi

    # configure asks pkg-config for two of them: this one answers for those two only,
    # so nothing else of the machine can slip in.
    cat > "$DEPS/pc/ffnvcodec.pc" <<PC
Version: ${NVCODEC_TAG#n}
Cflags: -I$DEPS_W/include
Libs:
PC
    cat > "$DEPS/pc/vpl.pc" <<PC
Version: ${VPL_TAG#v}
Cflags: -I$DEPS_W/include -I$DEPS_W/include/vpl
Libs: -L$DEPS_W/lib -lvpl -lole32 -lgdi32 -luuid -ladvapi32 -luser32
PC
    cat > "$DEPS/pc/pkg-config.sh" <<'SH'
#!/bin/sh
dir="$(cd "$(dirname "$0")" && pwd)"
mode=exists; pkg=
for a in "$@"; do
    case "$a" in
        --version) echo 0.29.2; exit 0 ;;
        --cflags*) mode=cflags ;;
        --libs*) mode=libs ;;
        --modversion) mode=version ;;
        --variable=*) mode=exists ;;
        -*) ;;
        *) [ -n "$pkg" ] || pkg="${a%% *}" ;;
    esac
done
f="$dir/$pkg.pc"
[ -n "$pkg" ] && [ -f "$f" ] || { echo "Package $pkg was not found" >&2; exit 1; }
case "$mode" in
    cflags) sed -n 's/^Cflags: //p' "$f" ;;
    libs) sed -n 's/^Libs: //p' "$f" ;;
    version) sed -n 's/^Version: //p' "$f" ;;
esac
SH
    chmod +x "$DEPS/pc/pkg-config.sh"

    # configure's link test hands -D flags to link.exe, whose warning about them counts as
    # a failure (the media player found this): leave them out.
    if ! grep -q "filter_out '-D\*' \$flags" "$SRC/configure"; then
        sed -i "s|^    flags=\$(\$ldflags_filter \$flags)\$|    flags=\$(\$ldflags_filter \$(filter_out '-D*' \$flags))|" "$SRC/configure"
        grep -q "filter_out '-D\*' \$flags" "$SRC/configure" || { echo "error: the configure patch did not apply" >&2; exit 1; }
    fi
    # hevc_qsv reads parameter sets with code that refers to the SEI reader, and configure
    # does not know: clang and gcc drop the call, cl wants the function.
    sed -i -e 's|^hevcparse_select="golomb"$|hevcparse_select="golomb hevc_sei"|' \
        -e 's|^hevc_sei_select="atsc_a53 golomb"$|hevc_sei_select="atsc_a53 golomb itut_t35"|' "$SRC/configure"
    grep -q '^hevcparse_select="golomb hevc_sei"$' "$SRC/configure" &&
        grep -q '^hevc_sei_select="atsc_a53 golomb itut_t35"$' "$SRC/configure" ||
        { echo "error: the configure patch for hevc_sei did not apply" >&2; exit 1; }
    # No assembler: the encoding is the GPU's or Media Foundation's, and AAC does without.
    FLAGS+=(
        --toolchain=msvc --disable-x86asm
        --pkg-config="$DEPS/pc/pkg-config.sh"
        --extra-cflags="-I$DEPS_W/include"
        --enable-d3d11va --enable-mediafoundation --enable-ffnvcodec --enable-nvenc --enable-amf --enable-libvpl
        --enable-encoder=aac,hevc_mf,h264_mf,hevc_nvenc,h264_nvenc,hevc_qsv,h264_qsv,hevc_amf,h264_amf
    )
    for e in MF NVENC QSV AMF; do WANT+=("CONFIG_HEVC_${e}_ENCODER" "CONFIG_H264_${e}_ENCODER"); done
fi

BUILD="$WORK/build"
rm -rf "$BUILD" "$PREFIX"
mkdir -p "$BUILD"
cd "$BUILD"
"$SRC/configure" "${FLAGS[@]}" < /dev/null || { tail -60 ffbuild/config.log >&2; exit 1; }
# configure leaves out what it cannot build without failing.
for w in "${WANT[@]}"; do
    grep -q "^#define $w 1" config.h config_components.h || { echo "error: configure left out $w" >&2; exit 1; }
done
grep -q '^#define CONFIG_GPL 0' config.h && grep -q '^#define CONFIG_NONFREE 0' config.h ||
    { echo "error: not an LGPL configuration" >&2; exit 1; }
make -j"$JOBS" < /dev/null
make install < /dev/null

if [ "$OS" = windows ]; then
    cp -f "$PREFIX"/bin/*.lib "$PREFIX/lib/" # the import libraries
else
    for f in "$PREFIX"/lib/*.dylib; do
        bad="$(otool -L "$f" | tail -n +2 | awk '{print $1}' | grep -vE '^(/usr/lib/|/System/|@rpath/)' || true)"
        [ -z "$bad" ] || { echo "error: $f needs $bad" >&2; exit 1; }
    done
fi

# What has to travel with the binaries.
L="$PREFIX/licenses"
mkdir -p "$L"
cp "$SRC/COPYING.LGPLv2.1" "$L/FFmpeg-COPYING.LGPLv2.1.txt"
{
    echo "This application uses libraries from the FFmpeg project (avcodec, avutil)"
    echo "under the GNU Lesser General Public License, version 2.1 or later; the text is in"
    echo "FFmpeg-COPYING.LGPLv2.1.txt. They are separate shared libraries beside the"
    echo "application and can be replaced by others built from the same or changed source."
    echo
    echo "Source:         https://github.com/FFmpeg/FFmpeg at $FFMPEG_SHA"
    echo "Build script:   https://github.com/DisplayXR/displayxr-camera scripts/build-recorder-ffmpeg.sh"
    echo "Configuration:  $(sed -n 's/^#define FFMPEG_CONFIGURATION "\(.*\)"$/\1/p' config.h | sed -E "s#(=|-I| )[^ ]*(/[^ /]+)#\1...\2#g")"
    echo "Licence:        $(sed -n 's/^#define FFMPEG_LICENSE "\(.*\)"$/\1/p' config.h)"
    if [ "$OS" = windows ]; then
        echo
        echo "One change to the source, to configure only (it builds nothing else differently):"
        echo "-D flags are not handed to the linker in its link tests."
        echo
        echo "Linked into avcodec: Intel libvpl $VPL_TAG (MIT). Headers used: nv-codec-headers"
        echo "$NVCODEC_TAG (MIT), AMD AMF $AMF_TAG (MIT). Their notices are beside this file."
    fi
} > "$L/FFmpeg-NOTICE.txt"
if [ "$OS" = windows ]; then
    cp "$WORK/libvpl/LICENSE" "$L/libvpl-LICENSE.txt"
    cp "$WORK/amf/LICENSE.txt" "$L/AMF-LICENSE.txt"
    sed -n '1,/\*\//p' "$WORK/nv-codec-headers/include/ffnvcodec/nvEncodeAPI.h" > "$L/nv-codec-headers-LICENSE.txt"
fi
echo "$STAMP" > "$PREFIX/.stamp"
echo "==> recorder FFmpeg at $PREFIX"
ls -l "$PREFIX"/bin/*.dll "$PREFIX"/lib/*.dylib 2>/dev/null || true
cat "$L/FFmpeg-NOTICE.txt"
