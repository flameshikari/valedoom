/* global grant, lcd, requests, tone, tracks */
// Exercise the real preview.wasm with an oscillator. No microphone or MIDI access.
import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {chromium, mockRoms, selectRoms} from "./rom-fixture.mjs";

const [url, wad] = process.argv.slice(2);
if (!url || !wad) throw Error("Usage: node test/mic-preview.mjs URL WAD");
const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH});
try {
  const page = await browser.newPage({reducedMotion:"reduce"});
  await mockRoms(page);
  const errors = [];
  page.on("pageerror", error => errors.push(error.message));
  await page.addInitScript(() => {
    Object.defineProperty(navigator, "requestMIDIAccess", {value:undefined});
    // Test fractional resampling to the tuner's 48 kHz.
    window.AudioContext = class extends AudioContext {
      constructor() { super({sampleRate:44100}); }
    };
    window.requests = [];
    window.tracks = [];
    Object.defineProperty(navigator, "mediaDevices", {value:{async getUserMedia(options) {
      requests.push(options);
      if (window.deny) throw new DOMException("Denied", "NotAllowedError");
      if (window.delay) await new Promise(resolve => window.grant = resolve);
      const source = window.source ??= new AudioContext();
      await source.resume();
      const sink = source.createMediaStreamDestination();
      const tone = window.tone = source.createOscillator();
      tone.frequency.value = 440;
      tone.connect(sink);
      tone.start();
      tracks.push(sink.stream.getAudioTracks()[0]);
      return sink.stream;
    }}});
    window.lcd = (...box) => document.querySelector("#screen").getContext("2d").getImageData(...box).data.join();
  });
  await page.goto(url);
  const desktop = page.viewportSize();
  await page.setViewportSize({width:468, height:1300});
  await page.waitForSelector("html.ready");
  const layout = await page.evaluate(() => {
    const box = selector => document.querySelector(selector).getBoundingClientRect();
    const offset = (control, art) => {
      const a = box(control), b = box(art);
      return Math.hypot(a.x + a.width/2 - b.x - b.width/2, a.y + a.height/2 - b.y - b.height/2);
    };
    return {
      foot:offset("#pedalFoot", "#pedal-led"),
      volume:offset("#volumeDial", '[transform="translate(209 221)"] circle'),
      para:offset("#paraDial", '[transform="translate(433 219)"] circle'),
      links:box(".pedal footer").top - box("#pedal-led").bottom,
      cards:[".build-tools", ".controls", ".dock"].map(s => box(s).height),
    };
  });
  assert(layout.foot < 1 && layout.volume < 1 && layout.para < 1);
  assert(layout.links > 0 && layout.links < 60);
  assert(layout.cards.every(height => height >= 64 && height <= 76));
  await page.setViewportSize(desktop);
  const click = id => page.locator("#" + id).click();
  const key = value => page.keyboard.press(value);
  const mic = page.locator("#tunerMic");
  const name = /2\.wad$/i.test(wad) ? "DOOM2.WAD" : "DOOM.WAD";
  await page.locator("#file").setInputFiles({name, mimeType:"application/octet-stream", buffer:await readFile(wad)});
  await page.locator("#drop.loaded").waitFor();
  await selectRoms(page);
  await click("openSettings");
  await page.locator("#bootEntry").selectOption("fx");
  await key("Escape");
  await click("buildCampaign");
  await page.waitForFunction(() => !document.querySelector("#screenshot").disabled ||
    document.querySelector("#buildStatus").classList.contains("error"), null, {timeout:120000});
  assert(await page.locator("#screenshot").isEnabled(), await page.locator("#buildStatus").textContent());
  assert(await mic.isHidden());
  // Confirm a new preset, then advance again in the reloaded emulator.
  // The second selection only reaches Foundry Sub if restoration worked.
  const preset = () => {
    const bytes = JSON.parse(localStorage.getItem("valedoom-pref-settings-VDF1"));
    return bytes?.length === 4 ? bytes[0] : 0;
  };
  assert.equal(await page.evaluate(preset), 0);
  // An EFFECTS pluck with key repeat is one attack. Reopen the cached
  // firmware before the second attack to exercise both JS and WASM storage.
  for (const count of [1, 2]) {
    // Both input paths must depress the encoder in place until release.
    const knob = page.locator(".para-knob");
    const bounds = () => knob.evaluate(node => node.getBoundingClientRect().toJSON());
    const rest = await bounds();
    if (count === 1) {
      await page.locator("#paraDial").hover();
      await page.mouse.down();
    } else await page.keyboard.down("p");
    await page.waitForTimeout(200);
    const held = await bounds();
    assert(held.width < rest.width);
    for (const [axis, size] of [["x", "width"], ["y", "height"]]) {
      assert(Math.abs(held[axis] - rest[axis] + (held[size] - rest[size]) / 2) < 0.5);
    }
    if (count === 1) await page.mouse.up();
    else await page.keyboard.up("p");
    await page.waitForFunction(width =>
      Math.abs(document.querySelector(".para-knob").getBoundingClientRect().width - width) < 0.1, rest.width);
    await key("]");
    await key("p");
    await page.waitForFunction(id => JSON.parse(localStorage.getItem("valedoom-pref-settings-VDF1"))?.[0] === id,
      count + 1);
    await page.keyboard.down("n");
    await page.keyboard.down("n");
    await key("ArrowRight");
    await page.keyboard.up("n");
    await key("Tab");
    await page.waitForFunction(count => {
      const bytes = JSON.parse(localStorage.getItem("valedoom-pref-stats-VDS1"));
      return bytes?.length === 60 && new DataView(Uint8Array.from(bytes).buffer).getUint32(0, true) === count;
    }, count);
    if (count === 1) {
      await page.reload();
      await page.waitForFunction(() => !document.querySelector("#screenshot").disabled);
    }
  }
  console.log("Preset and stats survived reload, key repeat counted once");
  await key("]"); // LEVELS
  await key("]"); // JUKEBOX
  await key("]"); // GUITAR
  await key("p");
  assert(await mic.isHidden());
  await key("p"); // TUNER
  await mic.waitFor();
  await mic.evaluate(el => el.click()); // Untrusted events must not request input.
  assert.equal(await page.evaluate(() => requests.length), 0);

  // The seven-pixel pointer starts at y=41. Compare the rendered A4 and lock
  // indicator to keyboard input, ignoring minor 0.1 Hz rounding differences.
  const pointer = x => page.waitForFunction(x => {
    const color = lcd(x,41,1,1);
    return color !== lcd(x-4,41,1,1) && color !== lcd(x+4,41,1,1) &&
      Array.from({length:7}, (_,i) => lcd(x+i-3,41,1,1)).every(p => p === color);
  }, x);
  await page.keyboard.down("n");
  await pointer(80);
  const ring = color => page.waitForFunction(expected =>
    getComputedStyle(document.querySelector("#lp-ring-1 stop")).stopColor === expected &&
    getComputedStyle(document.querySelector("#pedal-led")).stroke === expected, color, {timeout:3000});
  await ring("rgb(50, 237, 101)");
  const tuned = await page.evaluate(() => lcd(10,15,100,14));
  for (const [arrow,x] of [["ArrowLeft",45], ["ArrowRight",115]]) {
    await page.keyboard.down(arrow);
    await pointer(x);
    await ring("rgb(255, 51, 48)");
    await page.keyboard.up(arrow);
  }
  await page.keyboard.up("n");
  await page.waitForFunction(a => lcd(10,15,100,14) !== a, tuned);
  await click("tunerMic");
  await page.waitForFunction(a => tracks.length === 1 && lcd(10,15,100,14) === a, tuned);
  await page.evaluate(() => { tone.frequency.value = 442; });
  await ring("rgb(255, 227, 50)");
  // The full OpenGP5 analysis window reaches a five-string bass's low B0.
  await page.evaluate(() => { tone.frequency.value = 440 * 2 ** ((23 - 69) / 12); });
  await page.waitForFunction(a => lcd(10,15,100,14) !== a, tuned);
  await pointer(80);
  assert.deepEqual(await page.evaluate(() => requests[0]), {
    audio:{channelCount:1, echoCancellation:false, noiseSuppression:false, autoGainControl:false}, video:false,
  });
  await key("Tab");
  await page.waitForFunction(() => tracks[0].readyState === "ended");
  assert(await mic.isHidden());
  await key("]"); // EFFECTS
  await key("["); // TUNER
  await key("p");
  assert.equal(await page.evaluate(() => requests.length), 1);
  await click("tunerMic");
  await page.waitForFunction(() => tracks[1]?.readyState === "live");
  await page.evaluate(() => window.dispatchEvent(new Event("blur")));
  await page.waitForFunction(() => tracks[1].readyState === "ended");
  await key("z");
  await page.evaluate(() => window.delay = true);
  await click("tunerMic");
  await page.waitForFunction(() => Boolean(window.grant));
  await key("Tab");
  await page.evaluate(() => grant());
  await page.waitForFunction(() => tracks[2]?.readyState === "ended");
  await key("p");
  await page.evaluate(() => window.deny = true);
  await click("tunerMic");
  await page.waitForFunction(() => document.querySelector("#previewState").textContent.endsWith("Mic denied"));
  assert.equal(await mic.getAttribute("aria-pressed"), "false");
  await page.evaluate(() => { window.delay = window.deny = false; });
  await page.locator(".lcd").click();
  await page.locator(".expanded #tunerMic").click();
  await page.waitForFunction(() => tracks[3]?.readyState === "live");
  await page.evaluate(() => window.dispatchEvent(new Event("pagehide")));
  await page.waitForFunction(() => tracks[3].readyState === "ended");
  assert(await mic.isHidden());
  assert.deepEqual(errors, []);
  console.log("Tuner keyboard, 44.1 kHz mic, mode changes and permission races passed");
} finally { await browser.close(); }
