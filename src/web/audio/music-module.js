import {asset} from "../runtime.js";
// The firmware builder samples individual notes. The jukebox also renders stereo.
import {model} from "./rom-catalog.js";
import createModule from "../vendor/sc55/sc55_engine.js";

export const MODULE_RATE = 33075;
// Identify each ROM by content so the file names and selection order are immaterial.
export async function verifyRoms(files, partial = false) {
  if (!files?.length || files.length > model.slots.length) throw Error("Select all five SC-55mkII v1.01 ROM files.");
  const roms = new Map();
  for (const file of files) {
    if (file.size > 2097152) throw Error("Unexpected ROM size: " + file.name);
    const bytes = new Uint8Array(await file.arrayBuffer());
    const digest = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
    const hash = Array.from(digest, b => b.toString(16).padStart(2, "0")).join("");
    const slot = model.slots.findIndex(slot => slot.sha256 === hash);
    if (slot < 0 || roms.has(slot)) throw Error("Unexpected or duplicate ROM: " + file.name);
    roms.set(slot, bytes);
  }
  const missing = model.slots.filter((_, slot) => !roms.has(slot)).map(slot => slot.chip);
  if (!partial && missing.length) throw Error(`Missing ROMs: ${missing.join(", ")}. Select all five ROMs together.`);
  return roms;
}

export async function makeRenderer(files, output) {
  const roms = await verifyRoms(files);
  return recordingRenderer(await createModule(typeof self === "undefined" ? {} : {locateFile: () => asset("vendor/sc55/sc55_engine.wasm")}), roms, output);
}

export function recordingRenderer(core, roms, output) {
  if (output !== "note" && output !== "stereo") throw Error("Invalid module output.");
  const frames = 512;
  const buffer = core._malloc(frames * 8);
  const stereo = output === "stereo";
  let ready;

  function boot() {
    if (!core._sc55_init_emulator()) throw Error("Module initialization failed.");
    for (const [slot, bytes] of roms) {
      const ptr = core._malloc(bytes.length);
      try {
        core.HEAPU8.set(bytes, ptr);
        if (!core._sc55_load_rom_data(slot, ptr, bytes.length)) throw Error("Module ROM load failed.");
      } finally { core._free(ptr); }
    }
    if (!core._sc55_finalize_roms(0)) throw Error("Module startup failed.");
  }

  return (sequence, count, progress) => {
    // The pinned, single-threaded core holds all device state in WASM
    // memory between calls. Restore the exact silent boot state before
    // each note to avoid repeated ROM decoding and previous-note tails.
    // The snapshot belongs to this sampler only and dies with the worker.
    try {
      const samples = stereo ? new Int16Array(2 * count) : new Float32Array(count);
      let written = 0;
      function render(n, record) {
        while (n > 0) {
          const block = Math.min(n, frames);
          const got = core._sc55_render_samples(buffer, block);
          if (got <= 0 || got > block) throw Error("Module audio render failed.");
          n -= got;
          if (!record) continue;
          const source = core.HEAPF32.subarray(buffer / 4, buffer / 4 + got * 2);
          if (stereo) {
            for (let i = 0; i < source.length; i++)
              samples[written++] = Math.round(Math.max(-1, Math.min(1, source[i])) * 32767);
          } else {
            for (let i = 0; i < source.length; i += 2)
              samples[written++] = (source[i] + source[i + 1]) / 2;
          }
          progress?.(stereo ? written / 2 : written, count);
        }
      }
      if (ready) core.HEAPU8.set(ready);
      else {
        boot();
        render(MODULE_RATE, false);
        if (!stereo) {
          try { ready = core.HEAPU8.slice(); }
          catch (e) { if (!(e instanceof RangeError)) throw e; } // Low memory: cold boot per note.
        }
      }
      let position = 0;
      for (const [tick, message] of JSON.parse(sequence)) {
        const at = Math.min(count, Math.round(tick * MODULE_RATE / 140));
        render(at - position, true);
        position = at;
        for (const byte of message) core._sc55_send_midi_byte(byte);
      }
      render(count - position, true);
      return samples;
    } finally { if (!ready) core._sc55_destroy(); }
  };
}
