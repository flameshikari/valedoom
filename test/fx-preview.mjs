// Run with a BIN built by the current web builder. No MIDI devices are opened.
import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {inspect, SECTIONS} from "../opengp5/docs/flasher/gp5flash.js";
const {sections} = inspect(new Uint8Array(await readFile(process.argv[2])));
const app = sections.find(([type]) => type === SECTIONS.app)[1];
const {instance} = await WebAssembly.instantiate(await readFile("build/web-source/preview.wasm"));
const game = instance.exports;
const memory = new Uint8Array(game.memory.buffer);
memory.set(app, 0x10000);
const foot = device => { device.fw_foot_down(); device.fw_foot_up(); };
game.fw_init();
assert(game.preview_in_menu() && !game.guitar_tools_active());
game.preview_turn(3);
game.preview_confirm(); // GUITAR
game.preview_turn(1);
game.preview_confirm(); // EFFECTS
const frame = (reducedMotion = 1, connected = false) => {
  const ptr = game.frame(reducedMotion, connected);
  return memory.slice(ptr, ptr + 160 * 80 * 2);
};
let attacks = 0;
const pluck = () => {
  attacks++;
  game.preview_pitch(45, 110 * 16, 96);
  const bytes = new Int16Array(game.memory.buffer, game.sound_chunk(), 512);
  assert(bytes.some(v => v !== 0), "Expected audible output");
  return bytes.slice();
};
const selectNext = () => {
  game.preview_confirm();
  game.preview_turn(1);
  game.preview_confirm();
};
for (let i = 0; i < 6; i++) {
  pluck();
  selectNext();
}
const effect = frame();
const online = frame(1, true);
const offline = new Uint16Array(effect.buffer);
const badge = new Uint16Array(online.buffer).filter((v, i) => v !== offline[i]);
assert(badge.length > 10 && badge.length <= 19 && badge.every(v => v === 0x2d9f));
assert.deepEqual(frame(), effect, "disconnect clears the green plug");
const center = pixels => new Uint16Array(pixels.buffer, 37 * 160 * 2, 7 * 160);
const cursor = pixels => center(pixels).filter((_, i) => i % 160 >= 8 && i % 160 < 14);
assert(cursor(effect).includes(0xffff));
assert(center(effect).includes(0x9f4a), "active EFFECT label is red");
game.preview_turn(1);
const bypass = frame();
assert.notDeepEqual(bypass, effect);
assert.deepEqual(cursor(bypass), cursor(effect));
game.preview_turn(1);
assert.deepEqual(frame(), effect, "two rows wrap forward to EFFECT");
game.preview_turn(-1);
assert.deepEqual(frame(), bypass, "EFFECT wraps backward to BYPASS");
game.preview_turn(1);
assert.deepEqual(frame(), effect);
pluck();
game.preview_pitch(45, 111 * 16, 96, 1); // Held pitch bend
foot(game); // GUITAR
foot(game); // MAIN MENU
game.preview_turn(-3);
const statsOwner = 0x56445331; // VDS1
assert.equal(game.store_take(statsOwner), 60);
assert.equal(new DataView(game.memory.buffer).getUint32(game.store_ptr(statsOwner), true), attacks, "held pluck counted once");
assert.equal(game.store_take(statsOwner), 0);
game.preview_turn(-1);
const aboutSelected = frame();
game.preview_confirm();
const buildInfo = frame();
game.preview_turn(1);
assert.deepEqual(frame(0), buildInfo, "page transition begins on BUILD");
for (let i = 0; i < 8; i++) game.tick(0, 0);
const midway = frame(0);
const title = pixels => new Uint16Array(pixels.buffer, 4 * 160 * 2, 7 * 160)
  .filter((_, i) => i % 160 >= 100);
assert.notDeepEqual(title(midway), title(buildInfo), "right title changes first");
assert.deepEqual(midway.slice(55 * 160 * 2), buildInfo.slice(55 * 160 * 2));
for (let i = 0; i < 10; i++) game.tick(0, 0);
const campaignInfo = frame(0);
assert.deepEqual(title(midway), title(campaignInfo));
assert.notDeepEqual(midway, campaignInfo);
let previous = campaignInfo;
for (const name of ["STATS", "COMBAT", "RECORDS"]) {
  game.preview_turn(1);
  const page = frame();
  assert.notDeepEqual(page, previous, name);
  previous = page;
}
game.preview_turn(1);
const credits = frame();
assert.notDeepEqual(campaignInfo, buildInfo);
assert.notDeepEqual(credits, campaignInfo);
game.preview_turn(1);
assert.deepEqual(frame(), buildInfo);
game.preview_turn(-1);
assert.deepEqual(frame(), credits);
foot(game);
assert.deepEqual(frame(), aboutSelected);
game.preview_confirm();
assert.deepEqual(frame(), buildInfo);
game.preview_confirm();
assert.deepEqual(frame(), aboutSelected);
game.preview_turn(1);
game.preview_turn(3);
game.preview_confirm(); // GUITAR
assert(!game.guitar_tools_active());
game.preview_confirm();
assert(game.tuner_active());
const dryInput = new Float32Array(game.memory.buffer, game.tuner_input_ptr(), 4096);
// OpenGP5 confirms a new pitch with two readings, 30 ms apart.
const listen = () => {
  game.tuner_listen();
  for (let i = 0; i < 10; i++) {
    game.tick(0, 0);
    game.frame(1);
  }
  return frame();
};
// The map behind the scale animates independently of pitch. Check the
// needle itself at y=41, including the direction and size of the offset.
function needle(pixels) {
  const row = new Uint16Array(pixels.buffer, 41 * 160 * 2, 160);
  for (let x = 10; x <= 150; x++) {
    if (([0x1f27, 0x2d9f, 0x9f21].includes(row[x])) &&
        row.slice(x - 3, x + 4).every(pixel => pixel === row[x])) return x;
  }
  return null;
}
dryInput.fill(0);
assert.equal(needle(listen()), null);
assert.equal(game.ring_rgb(), 0x0a0600);
function tune(hz, color, led) {
  for (let i = 0; i < dryInput.length; i++) dryInput[i] = 0.1 * Math.sin(i * 2 * Math.PI * hz / 48000);
  for (let i = 0; i < 10; i++) listen();
  const pixels = listen();
  const x = needle(pixels);
  assert.notEqual(x, null);
  assert.equal(new Uint16Array(pixels.buffer)[41 * 160 + x], color);
  assert.equal(game.ring_rgb(), led);
  return x;
}
tune(440, 0x2d9f, 0x002000);
tune(442, 0x1f27, 0x001820);
const flat = tune(435, 0x9f21, 0x000020);
assert.equal(flat, 52); // 435 Hz is 20 cents flat, 28 pixels left of centre.
dryInput.fill(0);
assert.equal(needle(listen()), flat, "the tuner should hold the last note");
for (let i = 0; i < 5; i++) listen();
assert.equal(needle(frame()), null, "display clears after the tuner's hold interval");
assert.equal(game.ring_rgb(), 0x0a0600);
game.preview_pitch(69, 435 * 16, 96);
assert.equal(needle(listen()), flat);
assert(new Int16Array(game.memory.buffer, game.sound_chunk(), 512).every(v => v === 0));
game.preview_confirm();
assert(!game.tuner_active());
game.preview_turn(1);
game.preview_confirm(); // GUITAR → EFFECTS
const inEffects = () => game.guitar_tools_active() && !game.tuner_active();
assert(inEffects());
foot(game);
assert(!game.guitar_tools_active());
game.preview_confirm(); // EFFECTS stays selected after returning to GUITAR.
assert(inEffects());
foot(game);
foot(game);
game.preview_turn(-3);
game.preview_confirm();
for (let i = 0; i < 30; i++) game.tick(0, 0);
assert.notDeepEqual(frame(), effect);
assert.deepEqual(frame(1, true), frame(), "no connection badge in gameplay");
game.fw_para_down();
for (let i = 0; i < 70; i++) game.tick(0, 0);
game.fw_para_up();
assert(new Set(new Uint16Array(frame().buffer)).size > 3);
game.preview_confirm(); // A short tap toggles the map.
assert.equal(new Set(new Uint16Array(frame(1, true).buffer)).size, 3);
game.preview_confirm();
assert(new Set(new Uint16Array(frame().buffer)).size > 3);
const lcd = game.frame(1, false);
game.fw_loader_screen();
const loader = new Uint16Array(memory.buffer, lcd, 160*80);
assert(loader.some(pixel => pixel !== 0));
assert(loader.every((pixel, i) => !pixel || (i%160 >= 50 && i%160 < 110 && i >= 1600 && i < 11200)));
console.log("WASM presets, cyclic effects menu, muted tuner input and game startup passed");

// A fresh rack has no delay tail. Check menu silence on the audio samples
// themselves, with the same packed bank that is played by the firmware.
const {instance: fresh} = await WebAssembly.instantiate(await readFile("build/web-source/preview.wasm"));
const pedal = fresh.exports, mem = pedal.memory.buffer;
new Uint8Array(mem).set(app, 0x10000);
const chunk = (size = 512) => new Int16Array(mem, pedal.sound_chunk(size), size);
const back = () => foot(pedal);
const select = delta => { pedal.preview_turn(delta); pedal.preview_confirm(); };
const silent = () => {
  chunk(); // flush the resampler and the final fraction of a block
  for (let i=0; i<10; i++) assert(chunk().every(sample => sample === 0), "unexpected music");
};
const audible = () => {
  for (let i=0; i<120; i++) if (chunk().some(sample => sample)) return;
  assert.fail("Expected music");
};
pedal.fw_init();
silent();
select(2); // browse MUSIC
silent();
select(0);
audible();
select(0); // The playing song toggles off.
silent();
select(0);
audible();
back();
silent();
select(0); // re-entering the list must not begin playback
silent();
select(0);
audible();
back();
select(1); // GUITAR
silent();
select(2); // METRONOME starts at 120 BPM on the 12 kHz link.
const clicks = [];
for (let i=0; i<26; i++) clicks.push(...chunk());
const beats = [];
for (let i=0; i<clicks.length; i++) {
  if (Math.abs(clicks[i]) > 200 && (!beats.length || i - beats.at(-1) > 400)) beats.push(i);
}
assert.equal(beats.length, 3);
assert.equal(beats[2] - beats[0], 12000);
select(0);
silent();
pedal.preview_back();
select(1); // MONITOR
assert.equal(pedal.input_meter(), 1);
const input = new Float32Array(mem, pedal.tuner_input_ptr(), 4096);
function sendTone(volume) {
  for (let i=0; i<input.length; i++) input[i] = volume * Math.sin(i * 2*Math.PI*110/48000);
  pedal.tuner_listen();
  pedal.tick(0,0);
}
sendTone(.1);
const display = () => new Uint16Array(mem, pedal.frame(1), 160*80).slice();
const signal = display();
sendTone(0);
assert.notDeepEqual(display(), signal);
back();
select(1); // CALIBRATION
assert.equal(pedal.input_meter(), 2);
select(0);
for (let i=0; i<120; i++) sendTone(0);
for (let i=0; i<301; i++) sendTone(.1);
select(0);
assert.equal(pedal.input_meter(), 0);
assert.equal(new Uint8Array(mem, pedal.store_ptr(0x56444631), 4)[0] >>> 5, 5 ^ 2);
select(1); // Wrap to TUNER.
assert(pedal.tuner_active());
back();
back(); // Main menu, GUITAR selected.
silent();
select(-3);
audible();
pedal.preview_back();
pedal.tick(0,0);
silent();
select(0);
audible();
console.log("Muted menus, explicit soundtrack playback, play and resume passed");
