import {createRequire} from "node:module";

export const {chromium} = createRequire(new URL("../src/web/package.json", import.meta.url))("playwright");

// Playwright-only module input. Each file contains a single slot number.
const files = Array.from({length: 5}, (_, slot) => ({
  name: `test-${slot}.bin`, mimeType: "application/octet-stream", buffer: Buffer.from([slot]),
}));

export async function mockRoms(page, {parity = false} = {}) {
  // Install before navigation so the page and its dedicated workers see the
  // same verifier. Keep the production stereo interleaving.
  await page.context().route("**/music-module.js", route => route.fulfill({
    contentType: "text/javascript", body: `
      import {recordingRenderer, MODULE_RATE} from "./music-module.js?production";
      export {recordingRenderer, MODULE_RATE};
      export async function verifyRoms(files, partial = false) {
        const slots = new Map();
        for (const file of files) {
          const bytes = new Uint8Array(await file.arrayBuffer());
          if (bytes.length !== 1 || bytes[0] >= 5 || slots.has(bytes[0])) throw Error("Invalid test ROM");
          slots.set(bytes[0], bytes);
        }
        if (!partial && slots.size !== 5) throw Error("Missing test ROM");
        return slots;
      }
      export async function makeRenderer(files, output) {
        const slots = await verifyRoms(files);
        if (output === "note") return (sequence, count) => {
          const [tick, [, key]] = JSON.parse(sequence).find(([, msg]) => (msg[0] & 240) === 144);
          const start = Math.round(tick * MODULE_RATE / 140);
          const step = 2 * Math.PI * 440 * 2 ** ((key - 69) / 12) / MODULE_RATE;
          const pcm = new Float32Array(count);
          for (let i = start; i < count; i++) pcm[i] = 0.25 * Math.sin((i - start) * step);
          return pcm;
        };
        const samples = Float32Array.from({length:1024}, (_, i) => i % 2 ? 0.375 : 0.125);
        return recordingRenderer({
          HEAPF32: samples, HEAPU8: new Uint8Array(1),
          _malloc: () => 0, _free() {}, _sc55_load_rom_data: () => 1,
          _sc55_init_emulator: () => 1, _sc55_finalize_roms: () => 1,
          _sc55_send_midi_byte() {}, _sc55_destroy() {},
          _sc55_render_samples: (_, frames) => frames,
        }, slots, output);
      }`,
  }));
  if (!parity) return;
  // Use integer PCM for exact image comparisons with test/web_image.py.
  await page.context().route("**/music-sampler.js", route => route.fulfill({
    contentType: "text/javascript", body: `
      import {verifyRoms} from "./music-module.js";
      export async function makeSampler(files) {
        await verifyRoms(files);
        return (program, root, frames) => {
          const patch = new Uint8Array(frames + 8);
          const header = new DataView(patch.buffer);
          header.setUint16(0, frames, true);
          header.setUint16(2, program === 128 ? 0 : frames - 32, true);
          patch[4] = root;
          header.setUint16(6, 1024, true);
          for (let i = 0; i < frames; i++) patch[i + 8] = program + root + i * 8;
          return patch;
        };
      }`,
  }));
}

export async function selectRoms(page, start = 0, end = 5) {
  await page.locator("#openSynth").click();
  await page.locator("#addRoms:enabled").waitFor();
  await page.locator("#synthRoms").setInputFiles(files.slice(start, end));
  if (end === 5) await waitForRoms(page);
  else await page.locator("#synthLibrary li.present").nth(end-1).waitFor({state:"attached"});
  await page.keyboard.press("Escape");
}

export async function waitForRoms(page) {
  await page.waitForFunction(() => ["musicEngine", "playerEngine"].every(id =>
    document.getElementById(id).querySelector('option[value="sc55"]')));
}
