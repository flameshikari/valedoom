// Capture native module notes once and pack the pedal's PCM8 sample bank.
import {makeRenderer, MODULE_RATE} from "./music-module.js";

const LOOKAHEAD = 80;

// Allow three MIDI ticks for the program and controllers to settle before
// capturing a dry note. Channel 10 selects the standard drum kit.
function patchSequence(program, root) {
  const drum = program === 128, ch = drum ? 9 : 0;
  return [
    [0, [0xc0 | ch, drum ? 0 : program]],
    [0, [0xb0 | ch, 7, 100]], [0, [0xb0 | ch, 11, 127]],
    [0, [0xb0 | ch, 91, 0]], [0, [0xb0 | ch, 93, 0]],
    [3, [0x90 | ch, root, 112]],
  ];
}

const wideKeys = new Set([38, 40, 42, 44, 46, 49, 51, 52, 53, 55, 57, 59, 81]);

const fade = t => 0.5 - 0.5 * Math.cos(Math.PI * t);

function selectAttack(raw, frames, drum) {
  let peak = 0;
  for (const v of raw) peak = Math.max(peak, Math.abs(v));
  const onset = Math.max(0, raw.findIndex(v => Math.abs(v) > peak * 0.004) - 8);
  let start = onset;
  if (!drum) {
    // Slow strings and pads can still be nearly silent when a short slot
    // ends. Keep the rise into the first strong part of their sustain.
    const powers = [];
    for (let i = onset; i + 256 <= raw.length; i += 128) {
      let power = 0;
      for (let j = i; j < i + 256; j++) power += raw[j] * raw[j];
      powers.push(power);
    }
    const threshold = Math.max(...powers) * 0.45;
    const rise = 128 * powers.findIndex(p => p >= threshold);
    start += Math.max(0, rise - Math.round(frames * 0.55));
  }
  start = Math.min(start, raw.length - frames - LOOKAHEAD);
  const note = raw.subarray(start);
  if (start > onset) {
    const attack = Math.min(256, Math.floor(frames / 3));
    for (let i = 0; i < attack; i++) note[i] *= fade(i / attack);
  }
  return note;
}

function sustainLoop(note, end, root, rate) {
  const period = rate / (440 * 2 ** ((root - 69) / 12));
  const width = Math.min(256, Math.floor(end / 5));
  let best = -Infinity, loop = 0, similarity = 0;
  // Match a window on both sides of the splice. Search near whole
  // periods to avoid detuning bass notes or locking onto a harmonic.
  for (let lag = Math.ceil(end * 0.22); lag <= end * 0.67; lag++) {
    const error = Math.abs(lag - Math.max(1, Math.round(lag / period)) * period);
    if (error > 0.5 + lag * 0.012) continue;
    let aa = 0, bb = 0, ab = 0;
    for (let i = end - width; i < end + LOOKAHEAD; i++) {
      const a = note[i], b = note[i - lag];
      aa += a * a;
      bb += b * b;
      ab += a * b;
    }
    if (!aa || !bb) continue;
    // Symmetric normalization also penalizes a jump in loudness.
    const score = 2 * ab / (aa + bb) - 0.05 * Math.abs(lag / end - 0.45) -
      0.08 * (Math.max(0, error - 0.5) / (lag * 0.012)) ** 2;
    if (score > best) {
      best = score;
      loop = end - lag;
      similarity = Math.max(0, ab / Math.sqrt(aa * bb));
    }
  }
  if (!loop) return 0;
  // Blend into the samples immediately before the restart point. Correct
  // for power loss only to the extent that the waveforms are unrelated.
  for (let j = 0; j < width; j++) {
    const t = fade(j / (width - 1)), a = note[end - width + j], b = note[loop - width + j];
    note[end - width + j] = ((1 - t) * a + t * b) / Math.sqrt(1 - 2 * t * (1 - t) * (1 - similarity));
  }
  // The best match can still be several cents sharp during a guitar attack.
  // Resample the splice to the nearest whole number of nominal periods.
  const span = end - loop;
  const target = Math.round(Math.round(span / period) * period);
  if (target === span) return loop;
  const start = end - target;
  const src = note.slice(0, end + 2);
  src[end] = src[loop];
  src[end + 1] = src[loop + 1];
  for (let i = 1; i < end; i++) {
    const position = i < start ? i * loop / start : loop + (i - start) * span / target;
    const j = Math.floor(position), t = position - j;
    // Cubic interpolation keeps high harmonics on fractional sample positions.
    const a = src[Math.max(0, j - 1)], b = src[j], c = src[j + 1], d = src[j + 2];
    note[i] = b + 0.5 * t * (c - a + t * (2*a - 5*b + 4*c - d + t * (3*(b - c) + d - a)));
  }
  return start;
}

// Repeating a few captured cycles can turn bow and fret noise into a
// regular buzz. Average matching phases in the sustain, preserving its
// RMS and the original note attack. Leave a weak fundamental alone.
function smoothSustain(note, loop, end, root, rate, amount) {
  const size = end - loop;
  const cycles = Math.round(size * 440 * 2 ** ((root - 69) / 12) / rate);
  if (!loop || cycles < 2) return;
  const body = new Float32Array(size);
  let before = 0, after = 0;
  for (let i = 0; i < size; i++) {
    const sample = note[loop + i];
    let sum = sample;
    for (let j = 1; j < cycles; j++) {
      const t = (i + j * size / cycles) % size;
      const k = Math.floor(t), a = note[loop + k];
      sum += a + (t - k) * (note[loop + (k + 1) % size] - a);
    }
    const value = sample + amount * (sum / cycles - sample);
    body[i] = value;
    before += sample * sample;
    after += value * value;
  }
  if (!after || after < 0.5 * before) return;
  const gain = Math.sqrt(before / after), width = Math.min(220, loop, size);
  for (let i = -width; i < size; i++) {
    const t = i < 0 ? fade((i + width) / width) : 1;
    note[loop + i] += t * (gain * body[(i + size) % size] - note[loop + i]);
  }
}

// A short slot can end while the pick or slap transient is still ringing.
// Preserve the attack but loop a settled section of the same captured note.
function guitarLoop(note, end, root, rate) {
  const offset = Math.min(note.length - LOOKAHEAD, Math.round(rate * 0.45)) - end;
  if (offset < 64) return sustainLoop(note, end, root, rate);
  const sustain = note.slice(offset, offset + end + LOOKAHEAD);
  const loop = sustainLoop(sustain, end, root, rate);
  if (!loop) return sustainLoop(note, end, root, rate);

  const span = end - loop;
  const width = Math.min(240, span, Math.floor(loop * 0.4));
  let aa = 0, power = 0;
  for (let i = loop - width; i < loop; i++) aa += note[i] * note[i];
  for (let i = loop; i < end; i++) power += sustain[i] * sustain[i];
  if (width < 2 || !power || power * width * 16 < aa * span)
    return sustainLoop(note, end, root, rate);

  // Rotate the periodic section to match the attack before fading into it.
  // This keeps both the length and the pitch of the loop unchanged.
  let best = -Infinity, phase = 0;
  for (let shift = 0; shift < span; shift++) {
    let bb = 0, ab = 0, j = loop + (shift + span - width) % span;
    for (let i = loop - width; i < loop; i++) {
      ab += note[i] * sustain[j];
      bb += sustain[j] * sustain[j];
      if (++j === end) j = loop;
    }
    const fit = 2 * ab / (aa + bb);
    if (fit > best) { best = fit; phase = shift; }
  }
  const similarity = Math.max(0, best);
  for (let i = loop - width; i < end; i++) {
    const t = i < loop ? fade((i - loop + width) / (width - 1)) : 1;
    const b = sustain[loop + (i - loop + phase + span) % span];
    note[i] = ((1 - t) * note[i] + t * b) / Math.sqrt(1 - 2 * t * (1 - t) * (1 - similarity));
  }
  return loop;
}

// Equal-power overlap keeps the cymbal wash continuous through the wrap.
function cymbalLoop(note, end) {
  const width = Math.min(160, end >> 2);
  for (let i = 0; i < width; i++) {
    const phase = i * Math.PI / (2 * (width - 1));
    const j = end - width + i;
    note[j] = Math.cos(phase) * note[j] + Math.sin(phase) * note[i];
  }
  return width;
}

export async function makeSampler(files) {
  return noteSampler(await makeRenderer(files, "note"));
}

// The renderer accepts a MIDI event sequence and returns native mono frames.
export function noteSampler(render, sourceRate = MODULE_RATE) {
  // Fractional-delay low-pass filters for the pedal's 12, 24 and 48 kHz
  // voices. Each rate reuses the same small set of fractional positions.
  const filters = new Map(), half = 32;
  function capture(sequence, count, rate) {
    const lead = Math.round(sequence.at(-1)[0] * sourceRate / 140);
    const length = Math.ceil(count * sourceRate / rate);
    const pcm = render(JSON.stringify(sequence), lead + length + half);
    const note = new Float32Array(count);
    const cutoff = 0.94 * Math.min(1, rate / sourceRate);
    for (let i = 0; i < count; i++) {
      const phase = i * sourceRate % rate, key = rate + phase;
      let taps = filters.get(key);
      if (!taps) {
        taps = Float32Array.from({length: 2 * half}, (_, j) => {
          const x = Math.PI * (j - half + 1 - phase / rate);
          const window = 0.42 + 0.5 * Math.cos(x / half) + 0.08 * Math.cos(2 * x / half);
          return window * (x === 0 ? cutoff : Math.sin(cutoff * x) / x);
        });
        filters.set(key, taps);
      }
      const offset = lead + Math.floor(i * sourceRate / rate) - half + 1;
      let value = 0;
      for (let j = 0; j < taps.length; j++) value += taps[j] * pcm[offset + j];
      note[i] = value;
    }
    return note;
  }

  return (program, root, frames) => {
    if (!Number.isInteger(program) || program < 0 || program > 128 ||
        !Number.isInteger(root) || root < 0 || root > 127 ||
        !Number.isInteger(frames) || frames < 64 || frames > 65535) throw Error("Invalid GM sample request.");
    const drum = program === 128;
    const paired = drum && wideKeys.has(root) && frames >= 2560 && !(frames & 1);
    const fullRate = paired && !(frames & 3) && ([42,44,46].includes(root) ||
                     (frames >= 8000 && [49,51,55,57,59].includes(root)));
    const reverse = program === 119;
    const wideNote = reverse || (program === 48 && root >= 48 && frames >= 3072);
    const rate = fullRate ? 48000 : paired || wideNote ? 24000 : 12000;
    const count = Math.max(frames + 512, drum ? 0 : wideNote ? 13312 : 6656);
    // The real reverse cymbal peaks just before 1.4 s. Keep the end of
    // that swell, then let the pedal apply the full crescendo envelope.
    let raw;
    if (reverse) {
      const end = Math.round(1.39 * rate);
      raw = capture(patchSequence(program, root), end, rate).subarray(end - frames);
    } else raw = capture(patchSequence(program, root), count, rate);
    const note = reverse ? raw : selectAttack(raw, frames, drum);
    const guitar = program === 29 || program === 30;
    const bass = program === 34 || program === 37;
    const findLoop = guitar || bass ? guitarLoop : sustainLoop;
    // Fret noise is a single scrape even when the MIDI note is held.
    const oneShot = drum || program === 120;
    const loop = oneShot ? 0 : reverse ? cymbalLoop(note, frames) : findLoop(note, frames, root, rate);
    if (loop) {
      // Low strings can hold the same two to five cycles for several seconds.
      // Suppress the resulting flutter more strongly than on the guitar.
      let amount = 0;
      if (program === 30 && root < 56) amount = 0.5;
      if (program === 37 && root < 40) amount = 1;
      if (program === 48 && root < 46) amount = 0.9;
      if (program === 48 && wideNote && root < 70) amount = 0.4;
      if (program === 51 && root < 40) amount = 0.75;
      if (amount) smoothSustain(note, loop, frames, root, rate, amount);
    } else {
      const cymbal = drum && [46, 49, 51, 52, 53, 55, 57, 59, 81].includes(root);
      const tail = Math.floor(frames * (cymbal ? 0.32 : 0.2));
      for (let i = 0; i < tail; i++) note[frames - 1 - i] *= fade(i / tail);
    }
    let peak = 0;
    for (let i = 0; i < frames; i++) peak = Math.max(peak, Math.abs(note[i]));
    // Store full-scale signed PCM and a separate Q12 gain so even quiet
    // sounds use all eight bits while retaining the bank's relative levels.
    const patch = new Uint8Array(8 + frames), header = new DataView(patch.buffer);
    header.setUint16(0, frames, true);
    header.setUint16(2, loop, true);
    patch[4] = root;
    if (program === 29) patch[5] = 7; // Short release for staccato rhythm parts.
    if (wideNote) patch[5] = 128;
    else if (rate >= 24000) patch[5] = rate / 1000;
    header.setUint16(6, Math.min(65535, Math.round(4096 * peak)), true);
    if (peak) for (let i = 0; i < frames; i++) patch[8 + i] = Math.round(note[i] * 127 / peak);
    return patch;
  };
}
