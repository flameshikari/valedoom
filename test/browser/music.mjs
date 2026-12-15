// Test the real verifier separately from the synthetic module audio paths.
import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {chromium, mockRoms, selectRoms, waitForRoms} from "../rom-fixture.mjs";

const [url, path] = process.argv.slice(2);
const wad = {name:"DOOM.WAD", mimeType:"application/octet-stream", buffer:await readFile(path)};
async function dropOnPage(page, files) {
  const input = await page.evaluateHandle(() => Object.assign(document.createElement("input"), {type:"file", multiple:true}));
  await input.setInputFiles(files);
  await input.evaluate(el => {
    const dataTransfer = new DataTransfer();
    for (const file of el.files) dataTransfer.items.add(file);
    document.body.dispatchEvent(new DragEvent("drop", {dataTransfer, bubbles:true, cancelable:true}));
  });
  await input.dispose();
  await page.evaluate(async () => (await import("./audio/synthesizers.js")).romsReady);
}

const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH});
try {
  const genuine = await browser.newPage();
  await genuine.goto(url);
  const loaded = await genuine.evaluate(async () => {
    const core = await (await import("./vendor/sc55/sc55_engine.js")).default();
    const ok = core._sc55_init_emulator();
    core._sc55_destroy();
    return ok;
  });
  assert.equal(loaded, 1);
  await assert.rejects(genuine.evaluate(async () => (await import("./audio/music-module.js")).verifyRoms([])), /all five/);
  await assert.rejects(genuine.evaluate(async () => {
    const {verifyRoms} = await import("./audio/music-module.js");
    await verifyRoms([new File(["invalid"], "R00233567.bin")]);
  }), /Unexpected or duplicate ROM/);
  const available = '#musicEngine option[value="sc55"], #playerEngine option[value="sc55"]';
  assert.equal(await genuine.locator(available).count(), 0);
  assert.equal(await genuine.locator("#settings input[type=file], #musicDialog input[type=file]").count(), 0);
  assert.deepEqual(await genuine.evaluate(async () => {
    const {droppedFiles} = await import("./ui/panels.js");
    const limit = 15 * 1024 * 1024;
    const files = [0, limit, limit + 1, 1].map(size => new File([new Uint8Array(size)], "test"));
    return droppedFiles({files}).map(file => file.size);
  }), [15 * 1024 * 1024, 1]);
  await dropOnPage(genuine, {
    name:"R00233567.bin", mimeType:"application/octet-stream", buffer:Buffer.from("invalid"),
  });
  assert.equal(await genuine.locator("#synthCount.error, #synthDialog[open]").count(), 0);
  await genuine.locator("#openSynth").click();
  const files = genuine.locator("#romFiles");
  assert(await files.isHidden());
  await genuine.locator("#toggleRoms").click();
  await files.waitFor();
  const copy = files.locator("button").first();
  assert.equal(await files.locator("button").count(), 5);
  assert.equal(await copy.getAttribute("data-tip"), "COPY SHA-256");
  await genuine.context().grantPermissions(["clipboard-read", "clipboard-write"]);
  await files.evaluate(el => Promise.all(el.parentElement.getAnimations().map(anim => anim.finished)));
  const dialogHeight = () => genuine.locator("#synthDialog").evaluate(el => el.offsetHeight);
  const height = await dialogHeight();
  await copy.click();
  await copy.locator('use[href="#m-check"]').waitFor({state:"attached"});
  assert.equal(await genuine.evaluate(() => navigator.clipboard.readText()),
    await genuine.evaluate(async () => (await import("./audio/rom-catalog.js")).model.slots[0].sha256));
  assert.equal(await dialogHeight(), height);
  await copy.locator('use[href="#m-copy"]').waitFor({state:"attached"});
  await genuine.locator("#toggleRoms").click();
  await files.waitFor({state:"hidden"});
  await genuine.locator("#toggleRoms").click();
  await files.waitFor();
  assert.equal(await genuine.locator(available).count(), 0);
  await genuine.close();

  const page = await browser.newPage();
  await mockRoms(page);
  await page.goto(url);
  const large = wad.buffer.length > 15 * 1024 * 1024;
  if (large) await page.locator("#file").setInputFiles(wad);
  const invalid = {name:"bad.bin", mimeType:"application/octet-stream", buffer:Buffer.from([99])};
  await dropOnPage(page, [large ? invalid : wad, {...invalid, name:"bad.wad"},
    ...Array(4).fill(invalid), ...[0, 1, 1, 2, 3].map(slot => ({
    name:"chip-" + slot, mimeType:"application/octet-stream", buffer:Buffer.from([slot]),
  }))]);
  assert.equal(await page.locator("#synthDialog[open]").count(), 0);
  assert.equal(await page.locator("#synthLibrary li.present").count(), 3);
  assert.equal(await page.locator("#synthCount.error").count(), 0);
  await page.keyboard.press("Escape");
  await page.locator("#drop.loaded").waitFor();
  const modes = ["compact", "module"];
  assert.equal(await page.locator("#musicMode").count(), 0);
  {
    const picker = page.locator("#playerSynth");
    assert.deepEqual(await picker.evaluate(el => Array.from(el.options, o => o.value)), modes);
    assert.equal(await picker.inputValue(), modes[0]);
  }
  assert.doesNotMatch(await page.locator("#wadNotice").textContent(), /chip-/);
  assert.equal(await page.locator(available).count(), 0);
  await page.reload();
  await page.locator("#synthLibrary li.present").nth(2).waitFor({state:"attached"});
  assert.equal(await page.locator(available).count(), 0);
  await page.locator("#file").setInputFiles(wad);
  await page.locator("#openMusic").click();
  assert(await page.locator("#playerEngine").isEnabled());
  assert(await page.locator("#musicEngine").isEnabled());
  const allModes = ["generaluser", "fm", ...modes];
  for (const mode of allModes) {
    if (mode === "compact") {
      await page.keyboard.press("Escape");
      await selectRoms(page, 3);
      assert(await page.locator("#playerEngine").isEnabled());
      assert(await page.locator("#musicEngine").isEnabled());
      for (const id of ["playerEngine", "musicEngine"]) {
        assert.equal(await page.locator("#" + id).inputValue(), "sc55");
        assert.equal(await page.evaluate(id => JSON.parse(localStorage.getItem("valedoom-pref-" + id)), id), "sc55");
      }
      await page.locator("#openMusic").click();
    }
    if (mode === "fm") await page.locator("#playerEngine").selectOption("fm");
    if (modes.includes(mode)) await page.locator("#playerSynth").selectOption(mode, {force:true});
    if (mode === "fm") {
      const [download] = await Promise.all([
        page.waitForEvent("download", {timeout:120000}),
        page.locator("#downloadTrack").click(),
      ]);
      assert.match(download.suggestedFilename(), /\(fm\)\.wav$/);
      const data = await readFile(await download.path());
      assert.equal(data.toString("ascii", 8, 12), "WAVE");
      assert(await page.locator("#trackAudio").evaluate(player => player.paused));
      await page.locator("#trackTime").click();
      assert.match(await page.locator("#trackTime").textContent(), /^−/);
      await page.locator("#trackTime").click();
      assert.equal(await page.locator("#trackCount").count(), 0);
      assert(await page.locator("#trackList option").evaluateAll(options =>
        options.every((option, i) => option.dataset.number === String(i + 1))));
    }
    await page.locator("#listen").click();
    await page.waitForFunction(() => document.querySelector("#trackAudio").src.startsWith("blob:") ||
      document.querySelector("#trackState").textContent, null, {timeout:120000});
    assert.equal(await page.locator("#trackState").textContent(), "");
    const wav = await page.locator("#trackAudio").evaluate(async player => {
      player.pause();
      const bytes = await (await fetch(player.src)).arrayBuffer();
      const view = new DataView(bytes);
      const samples = new Int16Array(bytes, 44);
      return {rate:view.getUint32(24, true), channels:view.getUint16(22, true),
        audible:samples.some(x => Math.abs(x) > 100), first:[samples[0], samples[1]]};
    });
    assert(wav.audible);
    if (mode === "module") {
      assert.equal(wav.rate, 33075);
      assert.equal(wav.channels, 2);
      assert.deepEqual(wav.first, [4096, 12288]);
    } else {
      assert.equal(wav.rate, mode === "fm" ? 11025 : 48000);
      assert.equal(wav.channels, 1);
    }
  }
  await page.keyboard.press("Escape");
  await page.evaluate(() => localStorage.setItem("valedoom-pref-musicMode", JSON.stringify("module")));
  for (const mode of ["fm", "generaluser", "compact"]) {
    await page.locator("#openSettings").click();
    if (mode === "fm") {
      // Use the same episode for the three synthesizer comparisons.
      const episodes = await page.locator("#chapters input").all();
      for (const episode of episodes.slice(1)) await episode.uncheck();
    }
    await page.locator("#musicEngine").selectOption(mode === "compact" ? "sc55" : mode);
    await page.keyboard.press("Escape");
    await page.locator("#buildCampaign").click();
    await page.locator('#buildCampaign[aria-busy="false"]').waitFor({timeout:120000});
    await page.waitForFunction(() => !document.querySelector("#screenshot").disabled ||
      document.querySelector("#buildStatus").classList.contains("error"), null, {timeout:120000});
    assert(await page.locator("#screenshot").isEnabled(), await page.locator("#buildStatus").innerText());
    await page.locator("#openHistory").click();
    await page.locator("#historyEntries [aria-current] a").waitFor();
    const samples = await page.evaluate(async () => {
      const bytes = new Uint8Array(await (await fetch(document.querySelector("#historyEntries [aria-current] a").href)).arrayBuffer());
      const {inspect, SECTIONS} = await import("./vendor/gp5flash.js");
      const app = inspect(bytes).sections.find(([kind]) => kind === SECTIONS.app)[1];
      const {instance} = await WebAssembly.instantiateStreaming(fetch("./preview.wasm"));
      const fw = instance.exports;
      new Uint8Array(fw.memory.buffer, 0x10000, app.length).set(app);
      fw.fw_init();
      if (fw.guitar_tools_active()) throw Error("Expected to start in the main menu");
      fw.preview_confirm(); // MAIN MENU → RESUME
      const audio = [];
      for (let i = 0; i < 32; i++) audio.push(...new Int16Array(fw.memory.buffer, fw.sound_chunk(), 512));
      return audio;
    });
    assert(samples.some(v => Math.abs(v) > 100), mode + " produced silence");
    if (mode === "compact") {
      const last = "E1M9";
      assert.equal(await page.locator("#historyEntries [aria-current] .history-episodes").textContent(), "E1");
      assert.equal(await page.evaluate(async () => (await (await import("./builder/history.js")).latestBuild()).maps.at(-1)), last);
      assert.match(await page.locator("#historyEntries [aria-current] a").getAttribute("download"), /^valedoom_\d+\.\d+\.\d+_doom_e1_sc55mkii\.bin$/);
      assert(samples.some(v => v < -100));
    }
    assert.equal(await page.evaluate(async () => (await (await import("./builder/history.js")).latestBuild()).options.musicMode), mode);
    await page.keyboard.press("Escape");
  }
  await page.reload();
  await waitForRoms(page);
  assert.equal(await page.locator("#playerSynth").inputValue(), "module");
  await page.locator("#openSynth").click();
  page.once("dialog", dialog => dialog.accept());
  await page.locator("#removeRoms").click();
  await page.locator("#addRoms:enabled").waitFor();
  assert.equal(await page.locator(available).count(), 0);
  assert.equal(await page.locator("#playerEngine").inputValue(), "generaluser");
  assert(await page.locator("#playerEngine").isEnabled());
  assert(await page.locator("#musicEngine").isEnabled());
  console.log("module verification, shared ROMs, GeneralUser GS, FM and both SC-55mkII formats and firmware audio passed.");
} finally { await browser.close(); }
