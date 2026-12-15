import {asset} from "../runtime.js";
import {noteSampler} from "./music-sampler.js";

const RATE = 24000;
// FluidSynth's default output sits about 12 dB below the module captures.
const MAKEUP = 4;

export async function generalUserSampler() {
  const response = await fetch(asset("generaluser.dat"));
  if (!response.ok) throw Error("Cannot load GeneralUser GS.");
  const data = await response.arrayBuffer();
  const view = new DataView(data);
  if (view.getUint32(0) !== 0x56474d31) throw Error("Invalid GeneralUser GS bank.");
  const programs = Array.from({length:129}, () => []);
  for (let offset = 4; offset < data.byteLength;) {
    const program = view.getUint8(offset), key = view.getUint8(offset + 1);
    const count = view.getUint16(offset + 2, true);
    const scale = view.getFloat32(offset + 4, true);
    programs[program].push({key, scale, pcm:new Int8Array(data, offset + 8, count)});
    offset += 8 + count;
  }

  return noteSampler((sequence, count) => {
    const events = JSON.parse(sequence);
    const [tick, [status, key]] = events.at(-1);
    const drum = status === 0x99;
    const program = drum ? 128 : events[0][1][1];
    const notes = programs[program];
    const best = notes.reduce((a, b) => Math.abs(a.key - key) <= Math.abs(b.key - key) ? a : b);
    const step = drum ? 1 : 2 ** ((key - best.key) / 12);
    const out = new Float32Array(count);
    const gain = best.scale * MAKEUP;
    let pos = 0;
    for (let i = Math.round(tick * RATE / 140); i < count && pos < best.pcm.length - 1; i++, pos += step) {
      const j = Math.floor(pos);
      out[i] = (best.pcm[j] + (pos - j) * (best.pcm[j+1] - best.pcm[j])) * gain;
    }
    return out;
  }, RATE);
}
