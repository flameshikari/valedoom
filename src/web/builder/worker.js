/* All requests load static dependencies. The selected File stays in this worker. */
async function local(path) {
  const response = await fetch(new URL(path, self.location.href), {mode: 'same-origin'});
  if (!response.ok) throw new Error('Could not load site component: ' + path);
  return response;
}

self.onmessage = async ({data: {file, startMap, maps, roms, musicMode, fullSoundtrack, bootEntry, measure = false}}) => {
  try {
    const {readChapters} = await import("./campaign.js");
    const allowed = (await readChapters(file)).flatMap(chapter => chapter.maps);
    if (!maps?.length || maps.some(map => !allowed.includes(map)))
      throw Error("Select at least one available chapter.");
    // Verify both binaries before spending time on the bank or campaign.
    const {loadFirmware} = await import("./engine.js");
    const {manifest, sections: [engine, dsp]} = await loadFirmware(measure ? [] : undefined);
    if (!["fm", "generaluser", "compact"].includes(musicMode)) throw Error("Unknown module playback mode.");
    const fm = musicMode === "fm";
    if (!measure && musicMode === "generaluser") {
      const {generalUserSampler} = await import("../audio/generaluser.js");
      self.renderPatch = await generalUserSampler();
    } else if (!measure && !fm) {
      self.postMessage({status: "Preparing instruments…"});
      const {makeSampler} = await import("../audio/music-sampler.js");
      self.renderPatch = await makeSampler(roms);
    }
    self.postMessage({status: 'Loading local builder…'});
    const {asset, python} = await import("../runtime.js");
    const py = await python();
    const {buildImage, containerBytes} = await import("./image.js");
    const dspBytes = manifest.dspBytes;
    // Packing stops at the first map that does not fit. Keep measuring
    // the whole selection for the warning, but report the actual BIN size.
    let bin = 0, full = false;
    self.reportSize = (map, used, done, total, limit) => {
      if (used > limit) full = true;
      if (!full) bin = used + dspBytes + containerBytes;
      self.postMessage({builderHash: manifest.builderHash, size: {map, used, done, total, limit, bin}});
    };
    await Promise.all(['wad_assets.py','demo_routes.py','web_assets.py','game_audio.py','sample_bank.py','titles.json'].map(async name => {
      py.FS.writeFile('/home/pyodide/'+name, await (await local(asset("builder/" + name) + "?v=" + manifest.builderHash)).text());
    }));
    self.postMessage({status: 'Packing campaign maps, textures and audio…'});
    py.FS.writeFile('/input.wad', new Uint8Array(await file.arrayBuffer()));
    py.globals.set("full_soundtrack", !!fullSoundtrack);
    py.globals.set("measuring", measure);
    py.globals.set("fm", fm);
    py.globals.set("generaluser", musicMode === "generaluser");
    py.globals.set("start_map", startMap || "");
    py.globals.set("selected_json", JSON.stringify(maps));
    const result = await py.runPythonAsync(`
from pathlib import Path
import json
from web_assets import pack_assets, STORAGE_START, APP_START
wad = Path("/input.wad").read_bytes()
available = sorted(set(json.loads(selected_json)))
import js
def patch(program, root, frames):
    js.postMessage(js.JSON.parse(json.dumps({"status": f"Sampling GM program {program}, key {root}…"})))
    return bytes(js.renderPatch(program, root, frames).to_py())
def report(name, used, done, total):
    js.reportSize(name, used, done, total, STORAGE_START - APP_START)
names, payload = pack_assets(wad, start_map, available, None,
                             None if fm else patch, full_soundtrack, report if measuring else None, generaluser=generaluser)
end = available.index(names[-1]) + 1
if not measuring:
    Path("/assets.bin").write_bytes(payload)
json.dumps({"maps": names, "next": available[end] if end < len(available) else None})
`);
    if (measure) return;
    const bytes = buildImage(engine, dsp, py.FS.readFile('/assets.bin'), manifest.assetOffset, bootEntry);
    self.postMessage({image: bytes.buffer, campaign: JSON.parse(result), builderHash: manifest.builderHash}, [bytes.buffer]);
  } catch (error) {
    const detail = String(error.message || error).trim().split('\n').at(-1);
    self.postMessage({error: detail || 'Could not process this IWAD.'});
  } finally { self.close(); }
};
