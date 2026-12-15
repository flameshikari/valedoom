// Isolate the module worker's sample formats and cold-start behavior without ROMs.
import assert from "node:assert/strict";
import {webcrypto} from "node:crypto";
import {makeRenderer, recordingRenderer, MODULE_RATE, verifyRoms} from "../src/web/audio/music-module.js";

globalThis.crypto ??= webcrypto;
await assert.rejects(verifyRoms([]), /five SC-55mkII v1\.01/);
await assert.rejects(verifyRoms(Array(6).fill(null)), /five SC-55mkII v1\.01/);
await assert.rejects(verifyRoms([{size:2097153, name:"file.bin"}]), /Unexpected ROM size/);
const bad = {name:"R15199858", size:32768, arrayBuffer:async () => new ArrayBuffer(32768)};
await assert.rejects(verifyRoms([bad]), /Unexpected or duplicate ROM/);
await assert.rejects(makeRenderer([bad], "stereo"), /Unexpected or duplicate ROM/);

function chip() {
  const memory = new ArrayBuffer(8192);
  const heap = new Float32Array(memory);
  const state = 1024;
  return {
    HEAPF32: heap, HEAPU8: new Uint8Array(memory), boots: 0, destroys: 0,
    _malloc: () => 0,
    _sc55_init_emulator() { this.boots++; heap[state] = 0; return 1; },
    _sc55_finalize_roms: () => 1,
    _sc55_destroy() { this.destroys++; },
    _sc55_send_midi_byte(byte) { heap[state] += byte / 16; },
    _sc55_render_samples(ptr, count) {
      count = Math.min(count, 67); // Exercise partial blocks.
      for (let i = 0; i < count; i++) {
        heap[2*i] = heap[state];
        heap[2*i+1] = -0.25;
      }
      return count;
    },
  };
}

const module = chip();
const note = recordingRenderer(module, [], "note");
const a = note("[[0,[8]]]", 512);
assert(a.every(x => x === 0.125));
assert(note("[[0,[4]]]", 512).every(x => x === 0));
assert.deepEqual(note("[[0,[8]]]", 512), a);
assert.equal(module.boots, 1);
assert.equal(module.destroys, 0);

// If the startup snapshot cannot be allocated, each note gets a clean boot.
const cold = chip();
cold.HEAPU8.slice = () => { throw new RangeError(); };
const fallback = recordingRenderer(cold, [], "note");
assert.deepEqual(fallback("[[0,[8]]]", 512), a);
assert.deepEqual(fallback("[[0,[8]]]", 512), a);
assert.equal(cold.boots, 2);
assert.equal(cold.destroys, 2);

const full = chip(), stereo = recordingRenderer(full, [], "stereo");
let done = 0;
const pcm = stereo("[[1,[8]]]", 503, n => { done = n; });
assert.equal(done, 503);
assert.equal(pcm.length, 1006);
const offset = 2 * Math.round(MODULE_RATE / 140);
assert.deepEqual([...pcm.slice(offset-2, offset+2)], [0, -8192, 16384, -8192]);
assert.equal(full.destroys, 1);

assert.throws(() => recordingRenderer(chip(), [], "invalid"), /Invalid module output/);
console.log("Module note isolation and native stereo timing passed");
