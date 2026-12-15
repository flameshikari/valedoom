#!/usr/bin/env bash
# Single entry point for local builds and CI.
set -euo pipefail

root=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
usage() {
    cat <<'HELP'
Usage: ./src/build.sh COMMAND [OPTIONS]

  web [--test]            Export build/web and optionally build/web-source
  portable [OS/ARCH ...]  Export the site ZIP and executables to build/portable
  serve                   Build and start the Compose service
  firmware SOURCE         Build build/GP-5_valedoom.bin
  test SOURCE             Run native tests and simulate the firmware
  test-web                Test the site after web --test and test --freedoom

SOURCE is --wad PATH, --freedoom [1|2], or the DOOM_WAD environment variable.
Set JS_RUNTIME=npm to use npm and Node.js instead of Bun for web builds.
HELP
}

docker_build() {
    docker buildx build --platform linux/amd64 --build-arg "JS_RUNTIME=${JS_RUNTIME:-bun}" "$@" .
}

export_build() (
    local stage kind=$1
    shift
    stage=$(mktemp -d build/.export.XXXXXX)
    trap 'rm -rf "$stage"' EXIT
    if [[ $kind == portable ]]; then
        docker_build --target portable --build-arg "PORTABLE_TARGETS=$*" --output "type=local,dest=$stage/portable"
    elif [[ ${1:-} == --test ]]; then
        docker_build --target test-site --output "type=local,dest=$stage"
    else
        docker_build --target site --output "type=local,dest=$stage/web"
    fi
    for directory in "$stage"/*; do
        local dest="build/${directory##*/}"
        if [[ -d $dest ]]; then
            mv "$dest" "$stage/old-${directory##*/}"
        fi
        mv "$directory" "$dest"
    done
)

check_audio_link() (
    src=${OPENGP5:-opengp5}/platform/nds32
    tmp=$(mktemp -d)
    trap 'rm -rf "$tmp"' EXIT
    mkdir "$tmp/hal"
    cp "$src/audio_link.c" "$tmp/"
    cp "$src/hal"/spis.{c,h} "$tmp/hal/"
    patch -s -f -F0 -d "$tmp" -p1 < tools/patches/audio-link.patch
    # Cache maintenance converts pointers to 32-bit NDS32 addresses. The mock
    # discards those addresses on 64-bit hosts.
    cc -std=c99 -O2 -Wall -Wextra -Werror -Wno-pointer-to-int-cast \
        -I"$tmp" -I"$src/test/include" -I"$src" test/audio_link.c -o "$tmp/link"
    "$tmp/link"
)

check_native() (
    sdk=${OPENGP5:-opengp5}
    [ -f "$sdk/tools/simulate.py" ] || { echo "OpenGP5 missing: run  git submodule update --init"; exit 1; }
    check_audio_link
    if [[ $OSTYPE == linux* ]]; then
        python3 test/asset_codecs.py
        python3 test/score_columns.py
    fi
    cc -std=c99 -O1 -fno-builtin -I"$sdk/platform/nds32" -I"$sdk/platform/dsp" test/route.c -o build/route-test
    build/route-test
    cc -std=c99 -O2 test/audio.c -o build/audio-test
    build/audio-test
    cc -std=c99 -O2 test/canvas.c -o build/canvas-test
    build/canvas-test
    python3 test/sampled_music.py
    cc -std=c99 -O2 test/effects.c -o build/effects-test
    build/effects-test
    cc -std=c99 -O2 -DGP5_LINK_WORDS=248 -DGP5_SAMPLE_RATE=48000 -I"$sdk/platform/nds32" test/guitar_pitch.c -lm -o build/guitar-pitch
    build/guitar-pitch
    cc -std=c99 -O2 -DGP5_SAMPLE_RATE=48000u -DGP5_TUNER \
        -I"$sdk/platform/nds32/test/include" -I"$sdk/platform/nds32" -I"$sdk/platform/dsp" \
        "$sdk/platform/nds32/test/tuner_test.c" -lm -o build/tuner-test
    build/tuner-test
    python3 - <<'PY'
import wave
with wave.open("build/silence.wav", "wb") as w:
    w.setparams((1, 2, 48000, 0, "NONE", ""))
    w.writeframes(bytes(2 * 48000 * 4))
PY
    # Keep raw PPM frames even when Pillow is installed on the host.
    python3 -S "$sdk/tools/simulate.py" . --script test/controls.txt --in build/silence.wav --check --out build/sim/out.wav --shots build/sim
    # Render the same input without the footswitch to separate the gunshot from the music.
    # Match the route too. Moving can trigger pickups, landings or enemy alerts.
    sed '/^1[.]75 foot$/d' test/controls.txt > build/no-controls.txt
    python3 -S "$sdk/tools/simulate.py" . --script build/no-controls.txt --in build/silence.wav --check --out build/music.wav --shots build/music-sim >build/music-sim.log 2>&1
    python3 - <<'PY'
from pathlib import Path
import wave
with wave.open("build/sim/out.wav") as w, wave.open("build/music.wav") as music:
    rate = w.getframerate()
    intro = w.readframes(int(rate * 1.75))
    assert any(intro) and intro == music.readframes(w.tell()), "level audio differs before firing"
    assert "guitar " not in Path("build/music-sim.log").read_text(), "game audio triggered a guitar command"
    w.setpos(int(rate * 1.75))
    music.setpos(w.tell())
    assert w.readframes(rate // 4) != music.readframes(rate // 4), "gunshot missing from mix"
shots = Path("build/sim")
def frame(name):
    return (shots / (name + ".ppm")).read_bytes()
assert frame("menu") != frame("start")
assert len({frame(name) for name in ("start", "automap", "turned", "fire")}) == 4
# Ammo changes permanently and other actors animate. Compare the muzzle itself.
def muzzle(name):
    pixels = frame(name)[-160*80*3:]
    return b"".join(pixels[(y*160+74)*3:(y*160+86)*3] for y in range(41,54))
assert muzzle("turned") == muzzle("idle") != muzzle("fire"), "muzzle flash did not clear"
print("Verified automap, turning, pistol flash and pistol audio")
PY
    python3 test/guitar.py "$sdk/tools/simulate.py"
    python3 test/performance.py "$sdk/tools/simulate.py"
)

test_web() (
    local server bundle_server gameplay music status=0
    unzip -qo build/wads/freedoom.zip '*/freedoom?.wad' -d build/browser-fixtures
    wads=build/browser-fixtures/freedoom-0.13.0
    url=http://127.0.0.1:8261/
    bundle_url=http://127.0.0.1:8262/
    python3 -m http.server 8261 --bind 127.0.0.1 --directory build/web-source >build/web-server.log 2>&1 &
    server=$!
    python3 -m http.server 8262 --bind 127.0.0.1 --directory build/web >build/bundle-server.log 2>&1 &
    bundle_server=$!
    trap 'kill "$server" "$bundle_server" 2>/dev/null || true' EXIT
    curl --retry 5 --retry-connrefused -fsS "$url" >/dev/null
    curl --retry 5 --retry-connrefused -fsS "$bundle_url" >/dev/null

    # Only the first group depends on the image written by workbench.mjs.
    (
        node test/browser/workbench.mjs "$url" "$wads"/freedoom?.wad
        image=build/browser-test-0.bin
        for suite in stats flash vanilla capture; do
            node "test/browser/$suite.mjs" "$url" "$image"
        done
        node test/fx-preview.mjs "$image"
        node test/guitar-loops.mjs
        node test/module-audio.mjs
        node test/browser/bundle.mjs "$bundle_url" "$wads/freedoom1.wad"
    ) &
    gameplay=$!
    (
        node test/browser/cache.mjs "$url" "$wads/freedoom1.wad"
        node test/browser/music.mjs "$url" "$wads/freedoom1.wad"
        node test/mic-preview.mjs "$url" "$wads/freedoom1.wad"
    ) &
    music=$!
    wait "$gameplay" || status=$?
    wait "$music" || status=$?
    return "$status"
)

command=${1:-help}
if (( $# )); then shift; fi
case "$command" in
    -h|--help|help) usage; exit 0 ;;
    firmware) exec python3 "$root/tools/level.py" build "$@" ;;
    test) exec python3 "$root/tools/level.py" test "$@" ;;
    web) [[ $# == 0 || ( $# == 1 && $1 == --test ) ]] || { usage >&2; exit 2; } ;;
    portable) ;;
    serve|test-web|check-native) [[ $# == 0 ]] || { usage >&2; exit 2; } ;;
    *) usage >&2; exit 2 ;;
esac

cd "$root"
mkdir -p build
case "$command" in
    web|portable) export_build "$command" "$@" ;;
    serve) exec docker compose up --build -d ;;
    test-web) test_web ;;
    # level.py holds the asset lock while this command runs.
    check-native) check_native ;;
esac
