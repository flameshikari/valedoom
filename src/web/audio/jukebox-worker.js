let engine;

function renderPedal(player, data, count, progress) {
  // Match web_assets.player_data's fixed flash addresses in preview.wasm.
  const music = new Uint8Array(player.memory.buffer, 0x20000, 0x13f000 - 0x20000);
  music.set(data);
  player.player_start();
  const samples = new Int16Array(count);
  for (let offset = 0; offset < count; offset += 512) {
    const length = Math.min(512, count - offset);
    samples.set(new Int16Array(player.memory.buffer, player.player_chunk(), length), offset);
    progress(offset + length, count);
  }
  return samples;
}

async function init(synth, files) {
  const {asset, python} = await import("../runtime.js");
  const py = await python();
  async function local(path) {
    const response = await fetch(path);
    if (!response.ok) throw Error("Could not load " + path);
    return response;
  }
  const modules = ["game_audio.py"];
  const pedal = ["compact", "generaluser", "fm"].includes(synth);
  if (pedal) modules.push("web_assets.py", "demo_routes.py", "wad_assets.py", "sample_bank.py", "titles.json");
  await Promise.all(modules.map(async name => {
    py.FS.writeFile("/home/pyodide/" + name, await (await local(asset("builder/" + name))).text());
  }));
  if (pedal) {
    const {instance} = await WebAssembly.instantiate(await (await local(asset("preview.wasm"))).arrayBuffer());
    if (synth === "generaluser") {
      const {generalUserSampler} = await import("./generaluser.js");
      self.renderPatch = await generalUserSampler();
    } else if (synth === "fm") {
      py.FS.writeFile("/genmidi", new Uint8Array(await files[0].arrayBuffer()));
    } else {
      const {makeSampler} = await import("./music-sampler.js");
      self.renderPatch = await makeSampler(files);
    }
    return {py, render: renderPedal.bind(null, instance.exports)};
  }
  if (synth === "module") {
    const {makeRenderer, MODULE_RATE} = await import("./music-module.js");
    return {py, render: await makeRenderer(files, "stereo"), stereoRate: MODULE_RATE};
  }
  throw Error("Unknown module playback mode.");
}

self.onmessage = async ({data}) => {
  try {
    const {py, render, stereoRate} = await (engine ||= init(data.synth, data.files));
    py.FS.writeFile("/track", new Uint8Array(await data.track.arrayBuffer()));
    const channels = stereoRate ? 2 : 1;
    const rate = stereoRate || (data.synth === "fm" ? 11025 : 48000);
    py.globals.set("fm", data.synth === "fm");
    py.globals.set("pedal", !stereoRate);
    py.globals.set("output_rate", rate);
    const count = py.runPython(`
import game_audio, json
from pathlib import Path
blob = Path("/track").read_bytes()
if pedal:
    from web_assets import player_data
    import js
    def patch(program, root, frames):
        return bytes(js.renderPatch(program, root, frames).to_py())
    packed, count = player_data(blob, Path("/genmidi").read_bytes() if fm else b"", None if fm else patch)
    Path("/packed").write_bytes(packed)
else:
    events = list((game_audio.midi if blob.startswith(b"MThd") else game_audio.mus)(blob, raw=True))
    count = round(max(e[0] for e in events) * output_rate / 140)
    sequence = json.dumps([(t, msg) for t, kind, _, msg, _ in events if kind == "raw"])
if not 0 < count <= output_rate * 1800:
    raise ValueError("Unsupported track duration")
count
`);
    const sequence = !stereoRate ? py.FS.readFile("/packed") : py.globals.get("sequence");
    let lastPercent = -1;
    const pcm = render(sequence, count, (done, total) => {
      const percent = Math.floor(100 * done / total);
      if (percent !== lastPercent) {
        self.postMessage({progress:percent});
        lastPercent = percent;
      }
    });
    const header = new ArrayBuffer(44), view = new DataView(header);
    for (const [at, text] of [[0,"RIFF"],[8,"WAVEfmt "],[36,"data"]])
      [...text].forEach((ch,i) => view.setUint8(at+i,ch.charCodeAt(0)));
    for (const [at,n] of [[4,36+pcm.byteLength],[16,16],[24,rate],[28,2*channels*rate],[40,pcm.byteLength]]) view.setUint32(at,n,true);
    for (const [at,n] of [[20,1],[22,channels],[32,2*channels],[34,16]]) view.setUint16(at,n,true);
    self.postMessage({wav:new Blob([header,pcm],{type:"audio/wav"})});
  } catch (e) { engine = null; self.postMessage({error:String(e.message || e).split("\n").filter(Boolean).at(-1)}); }
};
