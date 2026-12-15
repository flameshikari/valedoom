// Confirm that the Freedoom test image and the packaged web builder agree.
import assert from "node:assert/strict";
import {readFileSync as read} from "node:fs";
import {inspect, SECTIONS, updateVersion} from "../build/web-source/vendor/gp5flash.js";
import {describe, parseSettings} from "../src/web/pedal/backup.js";
import {parseMeta} from "../build/web-source/vendor/catalog.js";

const {id, version} = JSON.parse(read("firmware.json"));
const {sections} = inspect(new Uint8Array(read("build/GP-5_valedoom.bin")));
const byType = new Map(sections);
const app = byType.get(SECTIONS.app);
const engine = read("build/web-source/engine.dat");
const meta = parseMeta(app);
assert.equal(meta.id, id);
assert.equal(meta.version, version);
assert(engine.equals(app.subarray(0, engine.length)), "Firmware and site engines differ");
assert(read("build/web-source/dsp.dat").equals(byType.get(SECTIONS.dsp)), "DSP mismatch");
const announcement = "V" + version.split(".").map(n => Math.min(+n, 9)).join("");
assert.equal(updateVersion(sections), announcement);
console.log("Firmware, site and USB version check agree:", version, announcement);

// Check the files that ship, including assets renamed by the bundler.
const {createHash} = await import("node:crypto");
const {readdirSync} = await import("node:fs");
const {model} = await import("../src/web/audio/rom-catalog.js");
const hash = data => createHash("sha256").update(data).digest("hex");
const forbidden = new Set(model.slots.map(slot => slot.sha256));
const site = "build/web/";
assert.deepEqual(readdirSync(site).sort(), ["CNAME", "assets", "index.html"]);
const assets = readdirSync(site + "assets");
assert.equal(assets.filter(name => name.endsWith(".js")).length, 1);
for (const name of assets) {
  const data = read(site + "assets/" + name);
  const digest = hash(data);
  assert.match(name, /^[a-f0-9]{8}\.(dat|js|jpg|json|png|py|ttf|txt|wasm|woff2|zip)$/);
  assert.equal(name.slice(0, 8), digest.slice(0, 8));
  assert(!forbidden.has(digest), name);
  assert.notEqual(data.toString("ascii", 0, 4), "IWAD");
  assert.notEqual(data.toString("ascii", 0, 4), "PWAD");
}
const html = read(site + "index.html", "utf8");
const notices = new Set(assets.filter(name => name.endsWith(".txt")));
for (const file of ["LICENSE", ...readdirSync("licenses").filter(name => name.endsWith(".txt")).map(name => "licenses/" + name)]) {
  const notice = read(file);
  const name = hash(notice).slice(0, 8) + ".txt";
  assert(notices.delete(name), "Missing or duplicate notice for " + file);
  const asset = "assets/" + name;
  assert(notice.length && read(site + asset).equals(notice), file);
  assert(html.includes("./" + asset), "Missing credit link for " + file);
}
assert.equal(notices.size, 0, "Unexpected notices in release: " + [...notices].join(", "));
for (const part of [engine, byType.get(SECTIONS.dsp)]) {
  assert(read(site + "assets/" + hash(part).slice(0, 8) + ".dat").equals(part));
}
console.log("Site assets and packaged firmware sections verified");

// Boot selection is part of the app section, outside the asset budget.
const {buildImage, inspectCampaign} = await import("../build/web-source/builder/image.js");
const manifest = JSON.parse(read("build/web-source/engine.json"));
const dsp = byType.get(SECTIONS.dsp);
const wasm = await WebAssembly.compile(read("build/web-source/preview.wasm"));
for (const settings of [{}, {bootEntry:"unknown"}]) {
  assert.equal(describe(parseSettings(settings)).bootEntry, "Main Menu");
}
for (const [bootEntry, expected] of [[undefined, "menu"], ["pedal", "fx"], ["fx", "fx"], ["menu", "menu"], ["tuner", "tuner"]]) {
  const bytes = buildImage(engine, dsp, app.subarray(manifest.assetOffset), manifest.assetOffset, bootEntry);
  const campaign = inspectCampaign(bytes, {manifest, sections:[engine, dsp]});
  assert.equal(campaign.options.bootEntry, bootEntry ?? "menu");
  const rebuilt = new Map(inspect(bytes).sections).get(SECTIONS.app);
  assert.equal(rebuilt.length, app.length);
  const {exports: game} = await WebAssembly.instantiate(wasm);
  const memory = new Uint8Array(game.memory.buffer);
  memory.set(rebuilt, 0x10000);
  // Only Pedal Setting should honor an existing FX preference in an untagged record.
  memory.set([1, 0, bootEntry === "fx" || bootEntry === "tuner" ? 32 : 0, 0], game.store_restore(0x56444631, 4));
  game.fw_init();
  const actual = game.tuner_active() ? "tuner" : game.guitar_tools_active() ? "fx" : "menu";
  assert.equal(actual, expected, bootEntry);
  const words = new Uint32Array(game.memory.buffer, game.preview_profile(), 18);
  const original = {settings:words[15], controls:Array.from(words.slice(16)), hasGate:true};
  const data = describe(original);
  assert.equal(data.run, 55);
  assert.equal(data.nextWeapon, 60);
  assert.deepEqual(parseSettings(data), original);
  assert.equal(data.inputGate, 3);
  data.inputGate = 6;
  data.run = 56;
  data.nextWeapon = 67;
  const changed = parseSettings(data);
  words[15] = changed.settings;
  words.set(changed.controls, 16);
  assert(game.preview_apply_profile());
  game.fw_init();
  const restored = new Uint32Array(game.memory.buffer, game.preview_profile(), 18);
  assert.deepEqual(Array.from(restored.slice(16)), changed.controls);
  assert.equal(describe({settings:restored[15], controls:changed.controls}).inputGate, 6);
  data.run = data.fire;
  assert.deepEqual(parseSettings(data).controls, original.controls);
}
console.log("Boot entries verified in firmware images and emulator");
