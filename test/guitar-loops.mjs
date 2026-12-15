// Test the module sampler at its native input rate without ROMs or a browser.
import assert from "node:assert/strict";
import {MODULE_RATE} from "../src/web/audio/music-module.js";
import {makeSampler, noteSampler} from "../src/web/audio/music-sampler.js";

const hz = key => 440 * 2 ** ((key - 69) / 12);

// Generate dry mono frames from the same MIDI sequence sent to the real chip.
function synthetic(signal) {
  return noteSampler((sequence, count) => {
    const events = JSON.parse(sequence);
    const [status, patch] = events[0][1];
    const channel = status & 15, key = events.at(-1)[1][1];
    assert(channel === 0 || channel === 9);
    assert.deepEqual(events, [
      [0, [0xc0 | channel, channel ? 0 : patch]],
      [0, [0xb0 | channel, 7, 100]], [0, [0xb0 | channel, 11, 127]],
      [0, [0xb0 | channel, 91, 0]], [0, [0xb0 | channel, 93, 0]],
      [3, [0x90 | channel, key, 112]],
    ]);
    const start = Math.round(3 * MODULE_RATE / 140), wave = new Float32Array(count);
    const omega = hz(key) * 2 * Math.PI;
    for (let i = start; i < count; i++) {
      const t = (i - start) / MODULE_RATE;
      wave[i] = signal(t, omega * t, channel ? 128 : patch);
    }
    return wave;
  });
}

function amplitude(pcm, frequency, rate = 12000) {
  let real = 0, imag = 0;
  for (let i = 0; i < pcm.length; i++) {
    const phase = i * 2 * Math.PI * frequency / rate;
    real += pcm[i] * Math.cos(phase);
    imag += pcm[i] * Math.sin(phase);
  }
  return Math.hypot(real, imag) / pcm.length;
}

function readPatch(sample, program, key, frames, flags = 0) {
  const packed = sample(program, key, frames);
  const header = new DataView(packed.buffer);
  assert.equal(packed.length, frames + 8);
  assert.equal(header.getUint16(0, true), frames);
  assert.equal(packed[4], key);
  assert.equal(packed[5], flags);
  assert(header.getUint16(6, true) > 0, "positive Q12 gain");
  const pcm = new Int8Array(packed.buffer, 8);
  const start = header.getUint16(2, true);
  assert(Math.max(...pcm.map(Math.abs)) === 127, "normalized PCM8");
  if (program === 128 || program === 120) {
    assert.equal(start, 0, "play drums and fret noise once");
    assert.equal(pcm.at(-1), 0, "fade unlooped tails to silence");
  } else {
    assert(start > 0 && start < frames);
    if (program !== 119) {
      const rate = flags === 128 ? 24000 : 12000;
      const cycles = (frames - start) * hz(key) / rate;
      assert(Math.abs(cycles - Math.round(cycles)) <= hz(key) / (rate * 2), "loop pitch");
    }
  }
  return {pcm, loop:pcm.subarray(start), start};
}

await assert.rejects(makeSampler([]), /five SC-55mkII v1\.01/);
const plucked = decays => synthetic((t, phase) => {
  const pick = t < 0.18 ? 0.4 * Math.sin(14 * phase) : 0;
  const body = t < 0.18 || !decays ? 0.2 * Math.sin(phase) : 0;
  return pick + body;
});
const sample = plucked(false), fading = plucked(true);
for (const [program, key] of [[29,44], [30,43], [30,50], [34,35], [37,30]]) {
  for (const frames of [912,1592,3904]) {
    const flags = program === 29 ? 7 : 0;
    const {pcm, loop} = readPatch(sample, program, key, frames, flags);
    assert(amplitude(pcm.subarray(0, 200), 14 * hz(key)) > 10, "pick retained");
    if (frames === 3904) continue;
    const body = amplitude(loop, hz(key));
    assert(body > 5 && body > 8 * amplitude(loop, 14 * hz(key)), "loop after the pick");
    const quiet = readPatch(fading, program, key, frames, flags);
    assert(quiet.loop.some(v => v !== 0), "avoid looping a silent tail");
  }
}

const modulated = synthetic((t, phase) => 0.3 * Math.sin(phase) + 0.09 * Math.sin(phase * 2.5));
for (const [program, min, max] of [[30,.1,.2], [37,0,.01], [48,.01,.05], [51,.05,.1], [52,.25,.35]]) {
  const {pcm, start, loop} = readPatch(modulated, program, 30, 3904);
  const f = hz(30);
  assert(start > 960 && amplitude(pcm.subarray(0, 960), 2.5*f) > 10, "keep attack");
  const ratio = amplitude(loop, 2.5*f) / amplitude(loop, f);
  assert(ratio >= min && ratio < max, "sustain sideband for program " + program);
}

for (const [key, frames, flags] of [[47,3904,0], [48,3064,0], [48,3072,128], [60,3904,128]]) {
  readPatch(sample, 48, key, frames, flags);
}

const swell = synthetic((t, phase, program) => {
  assert.equal(program, 119);
  return t > 1.28 ? 0.4 * Math.sin(phase) : 0;
});
for (const frames of [592, 2352]) {
  const {pcm, start} = readPatch(swell, 119, 63, frames, 128);
  assert(start <= frames / 4 && pcm.at(-1) === pcm[start - 1], "continuous reverse cymbal");
}

// The 9 kHz component must not fold back to 3 kHz in 12 kHz slots.
const bright = synthetic((t, phase, program) => {
  assert(program === 128 || program === 120);
  return 0.2 * (Math.sin(2*Math.PI*1000*t) + Math.sin(2*Math.PI*9000*t));
});
for (const [key, frames, flags] of [[36,3840,0], [42,1040,0], [40,3840,24], [42,3840,48],
                                    [49,4000,24], [49,10800,48], [55,4000,24], [55,10800,48]]) {
  const {pcm} = readPatch(bright, 128, key, frames, flags);
  const rate = (flags || 12) * 1000;
  const window = pcm.subarray(24, 24 + rate / 20);
  assert(amplitude(window, 1000, rate) > 20);
  if (flags) assert(amplitude(window, 9000, rate) > 20);
  else assert(amplitude(window, 3000, rate) < 1);
}
for (const frames of [656, 2352]) readPatch(bright, 120, 36, frames);
console.log("module pitch, sustain, one-shot tails and 12/24/48 kHz resampling passed");
