"""Build the static site in build/web without embedding a campaign."""

import argparse
import fcntl
import json
from hashlib import sha256
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

import web_assets

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "opengp5/tools"))
import gp5tool

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "build"
WEB = ROOT / "src/web"
DIST = BUILD / "web"
PLATFORM = ROOT / "opengp5"


def build_boot_logo(png, header):
    from png_to_screen import panel, read_png

    width, height, rgb = read_png(png)
    if (width, height) != (160, 80):
        raise ValueError("The boot logo must match the GP-5 display")
    pixels = [panel(*colour) for colour in rgb]
    # The source also has space for the web face. Centre only visible ink
    # on the physical LCD and omit empty margins from the firmware.
    ink = [i for i, colour in enumerate(pixels) if colour]
    if not ink:
        raise ValueError("The boot logo is empty")
    left = min(i % width for i in ink)
    right = max(i % width for i in ink) + 1
    top, bottom = ink[0] // width, ink[-1] // width + 1
    palette = sorted(set(pixels))
    if len(palette) > 256:
        raise ValueError("The boot logo exceeds the 256-colour palette")
    indices = {colour: i for i, colour in enumerate(palette)}
    data = web_assets.deflate(bytes(indices[c] for y in range(top, bottom)
                                    for c in pixels[y * width + left:y * width + right]))
    with header.open("w") as out:
        out.write(f"enum {{ BOOT_W = {right-left}, BOOT_H = {bottom-top} }};\n")
        for name, kind, values in (("palette", "uint16_t", palette), ("data", "uint8_t", data)):
            out.write(f"static const {kind} boot_{name}[] = {{")
            out.write(",".join(map(str, values)))
            out.write("};\n")


def check_boot_stack(out):
    """Check the NDS32 compiler's frames, including spills, before publishing."""
    sizes = {}
    for unit in ("main", "firmware"):
        for line in (out / (unit + ".su")).read_text().splitlines():
            location, size, kind = line.split("\t")
            name = location.rsplit(":", 1)[-1].split(".")[0]
            sizes[name] = max(sizes.get(name, 0), int(size))
    # Inlined helpers have no separate frame. Count both decoder branches
    # conservatively and leave half of the 4 KiB stack for other calls and IRQs.
    frames = ("main", "draw_logo", "inflate_asset", "build_tree", "symbol", "take_bits")
    if "main" not in sizes or "inflate_asset" not in sizes:
        raise ValueError("Missing NDS32 boot stack measurements")
    total = sum(sizes.get(name, 0) for name in frames)
    if total > 2048:
        raise ValueError(f"NDS32 boot stack budget exceeded ({total} bytes): {sizes}")
    print(f"NDS32 logo stack frames: {total} bytes (combined estimate, 4096 available)")


def build_engine(root, platform, tmp):
    stage = tmp / "source"
    stage.mkdir()
    for directory in ("nds32", "dsp"):
        shutil.copytree(root / directory, stage / directory)
    shutil.copy(root / "firmware.json", stage)
    (stage / "build").mkdir()
    for name, header in zip(("level.inc", "audio.inc"), web_assets.c_headers()):
        (stage / "build" / name).write_text(header)
    # Build with a private platform tree so the startup image and object files
    # belong to this build, including when another project uses the submodule.
    sdk = tmp / "sdk"
    shutil.copytree(platform / "platform", sdk / "platform", ignore=shutil.ignore_patterns("out", "__pycache__"))
    shutil.copytree(platform / "tools", sdk / "tools", ignore=shutil.ignore_patterns("__pycache__"))
    if sys.platform == "darwin":
        # The platform script bind-mounts this tree inside its Linux container.
        shutil.copytree(platform / "fw-build", sdk / "fw-build", symlinks=True,
                        copy_function=shutil.copy2)
    else:
        (sdk / "fw-build").symlink_to((platform / "fw-build").resolve(), target_is_directory=True)
    panel = sdk / "platform/nds32"
    build_boot_logo(root / "nds32/boot.png", panel / "boot_logo.h")
    patches = (root / "tools/patches").resolve()
    for name in ("boot-display", "audio-link", "tuner-display"):
        subprocess.run(["patch", "--batch", "-F0", "-p1", "-i", patches / (name + ".patch")],
                       cwd=panel, check=True)
    image = tmp / "engine.bin"
    subprocess.run(
        [sdk / "platform/build_firmware.sh", stage, image], check=True
    )
    check_boot_stack(panel / "out")
    sections = dict(gp5tool.inspect(image.read_bytes())[0])
    if len(sections[0x62]) >= web_assets.ASSET_BASE - web_assets.APP_START:
        raise ValueError("The engine overlaps the boot entry byte")
    return stage, sections


def compile_engine(tmp, dest):
    stage, sections = build_engine(ROOT, PLATFORM, tmp)
    dest.mkdir()
    for name, section in (("engine.dat", 0x62), ("dsp.dat", 0x63)):
        (dest / name).write_bytes(sections[section])
    # Firmware assets occupy absolute addresses below STORAGE_START. Keep
    # the WebAssembly stack and globals above that same flash window.
    subprocess.run([
        "clang", "--target=wasm32", "-mbulk-memory", "-Oz", "-ffreestanding", "-nostdlib",
        "-DGP5_TUNER", "-DGP5_SAMPLE_RATE=48000u", tmp / "sdk/platform/nds32/gp5_tuner.c",
        "-I", PLATFORM / "platform/nds32", "-I", PLATFORM / "platform/dsp",
        "-I", stage / "nds32", stage / "nds32/firmware.c", stage / "nds32/game_audio.c",
        WEB / "emulator/preview.c",
        f"-Wl,--global-base={web_assets.STORAGE_START}",
        "-Wl,--no-entry,--export=ring_rgb,--export=led_brightness,--export=fw_init,--export=fw_loader_screen,--export=tick,--export=frame,--export=sound_chunk,--export=active_map_name,--export=preview_pitch,--export=guitar_tools_active,--export=preview_in_menu,--export=preview_checkpoint,--export=preview_back,--export=preview_confirm,--export=preview_turn,--export=fw_para_down,--export=fw_para_up,--export=fw_foot_down,--export=fw_foot_up",
        "-Wl,--export=player_start,--export=player_chunk",
        "-Wl,--export=preview_action,--export=preview_profile,--export=preview_apply_profile",
        "-Wl,--export=store_ptr,--export=store_restore,--export=store_take",
        "-Wl,--export=input_meter,--export=tuner_active,--export=tuner_input_ptr,--export=tuner_listen",
        "-o", dest / "preview.wasm",
    ], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", choices=("bun", "npm"), default="bun")
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--engine-only", action="store_true", help="Compile firmware and preview for a separate Docker layer")
    mode.add_argument("--reuse-engine", action="store_true", help="Bundle with the engine and dependencies provided by Docker")
    args = parser.parse_args()
    BUILD.mkdir(exist_ok=True)
    if not (args.engine_only or args.reuse_engine):
        install = (["bun", "install", "--frozen-lockfile", "--production"] if args.runtime == "bun"
                   else ["npm", "install", "--package-lock=false", "--omit=dev", "--no-audit", "--no-fund"])
        subprocess.run([*install, "--ignore-scripts"], cwd=WEB, check=True)
    with (
        tempfile.TemporaryDirectory(dir=BUILD) as tmp,
        (BUILD / ".build.lock").open("a") as lock,
    ):
        fcntl.flock(lock, fcntl.LOCK_EX)
        engine = BUILD / "web-engine"
        dest = Path(tmp) / "web"
        if args.reuse_engine:
            shutil.copytree(engine, dest)
        else:
            compile_engine(Path(tmp), dest)
            if args.engine_only:
                if engine.exists():
                    shutil.rmtree(engine)
                dest.rename(engine)
                return
        dsp = (dest / "dsp.dat").read_bytes()
        manifest = {name: sha256((dest / name).read_bytes()).hexdigest()
                    for name in ("engine.dat", "dsp.dat")}
        manifest["dspBytes"] = len(dsp)
        manifest["assetOffset"] = web_assets.ASSET_BASE - web_assets.APP_START
        enclosure = (WEB / "partials/gp5.svg").read_text()
        html = (WEB / "index.html").read_text().replace("<!-- inline GP-5 enclosure -->", enclosure[enclosure.index("<svg"):])
        for marker, partial in (("licenses", "credits"), ("help", "help")):
            html = html.replace(f"<!-- inline {marker} -->", (WEB / f"partials/{partial}.html").read_text())
        html = html.replace("<!-- engine version -->", json.loads((ROOT / "firmware.json").read_text())["version"])
        # Match the history meter's exclusion of erased, word-aligned padding.
        used = manifest["dspBytes"]
        while used >= 4 and dsp[used-4:used] == b"\xff" * 4:
            used -= 4
        html = html.replace('data-dsp-size="DSP_SIZE"', f'data-dsp-size="{len(dsp)}"')
        html = html.replace('data-dsp-used="DSP_USED"', f'data-dsp-used="{used}"')
        (dest / "index.html").write_text(html)
        for entry in ("app.js", "runtime.js"):
            shutil.copy(WEB / entry, dest)
        shutil.copytree(WEB / "public", dest, dirs_exist_ok=True)
        for directory in ("audio", "builder", "emulator", "pedal", "styles", "ui"):
            for source in (WEB / directory).iterdir():
                if source.suffix in {".js", ".css", ".json"}:
                    (dest / directory).mkdir(exist_ok=True)
                    shutil.copy(source, dest / directory)
        for name in ("web_assets.py", "demo_routes.py", "wad_assets.py", "game_audio.py", "sample_bank.py"):
            shutil.copy(ROOT / "tools" / name, dest / "builder")
        if (ROOT / "licenses/OpenGP5-MIT.txt").read_text() != (PLATFORM / "LICENSE").read_text():
            raise ValueError("Update licenses/OpenGP5-MIT.txt to match the OpenGP5 submodule")
        (dest / "licenses").mkdir()
        for notice in (ROOT / "licenses").glob("*.txt"):
            shutil.copy(notice, dest / "licenses")
        vendor = dest / "vendor"
        vendor.mkdir()
        # ROMs are supplied in the browser.
        module = vendor / "sc55"
        module.mkdir()
        for name in ("sc55_engine.js", "sc55_engine.wasm"):
            shutil.copy(WEB / "vendor/sc55" / name, module / name)
        shutil.copy(PLATFORM / "docs/remote/lib/gp5store.js", vendor)
        flasher = PLATFORM / "docs/flasher"
        for name in ("gp5flash.js", "webmidi.js", "catalog.js"):
            shutil.copy(flasher / name, vendor / name)
        subprocess.run(["patch", "--batch", "-F0", str(vendor / "webmidi.js"),
                        str(ROOT / "tools/patches/web-midi.patch")], check=True)
        runtime = vendor / "pyodide"
        runtime.mkdir()
        for name in (
            "pyodide.js",
            "pyodide.asm.js",
            "pyodide.asm.wasm",
            "pyodide-lock.json",
            "python_stdlib.zip",
        ):
            shutil.copy(WEB / "node_modules/pyodide" / name, runtime / name)
        shutil.copy(ROOT / "LICENSE", dest / "LICENSE.txt")
        # The sampler and emulator affect firmware and cached tracks.
        def fingerprint(names):
            return [(name, sha256((dest / name).read_bytes()).hexdigest()) for name in sorted(names)]

        shared = {"generaluser.dat", "audio/generaluser.js", "audio/music-module.js", "audio/music-sampler.js",
                  "audio/rom-catalog.js", "builder/game_audio.py", "builder/sample_bank.py",
                  "builder/web_assets.py", "builder/demo_routes.py", "builder/wad_assets.py", "builder/titles.json"}
        for directory in ("sc55", "pyodide"):
            shared.update(path.relative_to(dest).as_posix() for path in (vendor / directory).rglob("*") if path.is_file())
        hashes = fingerprint(shared | {"engine.dat", "dsp.dat", "builder/worker.js", "builder/campaign.js",
                                       "builder/engine.js", "builder/image.js", "vendor/gp5flash.js", "vendor/catalog.js"})
        manifest["builderHash"] = sha256(json.dumps([manifest["assetOffset"], hashes]).encode()).hexdigest()
        audio_inputs = fingerprint(shared | {"audio/jukebox-worker.js", "preview.wasm"})
        manifest["audioHash"] = sha256(json.dumps(audio_inputs).encode()).hexdigest()
        (dest / "engine.json").write_text(json.dumps(manifest))
        bundle = Path(tmp) / "dist"
        subprocess.run(["bun" if args.runtime == "bun" else "node", WEB / "bundle.mjs", dest, bundle], check=True)
        sources = DIST.with_name("web-source")
        if sources.exists():
            shutil.rmtree(sources)
        dest.rename(sources)
        if DIST.exists():
            shutil.rmtree(DIST)
        bundle.rename(DIST)
    print("Static site:", DIST)


if __name__ == "__main__":
    main()
