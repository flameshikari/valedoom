import {chromium, mockRoms} from "../rom-fixture.mjs";
import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";

const [url, image] = process.argv.slice(2);
const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH,ignoreDefaultArgs:["--hide-scrollbars"]});
try {
  const page = await browser.newPage({viewport:{width:1100,height:800}});
  const errors = [];
  page.on("pageerror", e => errors.push(e.message));
  await mockRoms(page);
  await page.goto(url);
  assert(await page.locator("#record").isDisabled());
  await page.locator("#file").setInputFiles(image);
  await page.locator("#screenshot:enabled").waitFor();
  const download = async selector => {
    const pending = page.waitForEvent("download");
    await page.locator(selector).click();
    return pending;
  };
  const shot = await download("#screenshot");
  const png = await readFile(await shot.path());
  assert.equal(png.readUInt32BE(16), 1600);
  assert.equal(png.readUInt32BE(20), 800);
  assert.match(shot.suggestedFilename(), /\.png$/);
  await page.evaluate(() => {
    const panel = document.querySelector(".workflow");
    const dock = panel.querySelector(".dock");
    const top = dock.offsetTop;
    window.layoutShift = false;
    function check() {
      if (panel.scrollWidth > panel.clientWidth || dock.offsetTop !== top) window.layoutShift = true;
      window.frameCheck = requestAnimationFrame(check);
    }
    check();
  });
  await page.locator("#record").click();
  assert.equal(await page.locator("#record").getAttribute("aria-pressed"), "true");
  await page.keyboard.press("Tab");
  await page.keyboard.press("Space");
  await page.waitForTimeout(1700);
  const clip = await download("#record");
  assert.match(clip.suggestedFilename(), /\.(webm|mp4)$/);
  assert((await readFile(await clip.path())).length > 1000);
  assert.equal(await page.locator("#record").getAttribute("aria-pressed"), "false");
  await page.waitForTimeout(250);
  assert(!await page.evaluate(() => {
    cancelAnimationFrame(window.frameCheck);
    return window.layoutShift;
  }), "Recording must not shift the PEDAL panel or overflow the workbench");
  assert.deepEqual(errors, []);
  if (process.env.CAPTURE_OUTPUT) {
    await shot.saveAs(process.env.CAPTURE_OUTPUT + ".png");
    await clip.saveAs(process.env.CAPTURE_OUTPUT + ".webm");
  }
} finally { await browser.close(); }
