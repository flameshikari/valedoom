import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {chromium} from "../rom-fixture.mjs";

const [url, path] = process.argv.slice(2);
const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH, ignoreDefaultArgs:["--hide-scrollbars"]});
try {
  const page = await browser.newPage({viewport:{width:390,height:840}});
  await page.addInitScript(() => {
    window.startupOverflow = 0;
    function inspectFrame() {
      const root = document.documentElement;
      if (root?.classList.contains("ready"))
        window.startupOverflow = Math.max(window.startupOverflow, root.scrollWidth - root.clientWidth);
      window.startupFrame = requestAnimationFrame(inspectFrame);
    }
    inspectFrame();
  });
  const errors = [];
  page.on("pageerror", e => { console.error(e); errors.push(e.message); });
  page.on("response", r => { if (!r.ok() && r.status() !== 304) errors.push(r.url()); });
  page.on("console", m => { if (m.type() === "error") console.error(m.text()); });
  await page.goto(url);
  await page.waitForSelector("html.ready");
  await page.evaluate(async () => {
    await Promise.all(document.querySelector(".stage").getAnimations().map(animation => animation.finished));
    cancelAnimationFrame(window.startupFrame);
  });
  assert.equal(await page.evaluate(() => window.startupOverflow), 0);
  await page.setViewportSize({width:1100,height:800});
  assert.equal(await page.locator("script").count(), 1);
  const image = new URL(await page.locator('[property="og:image"]').getAttribute("content"));
  assert.match(image.pathname, /^\/assets\/[a-f0-9]{8}\.png$/);
  assert((await page.request.get(new URL(image.pathname, url).href)).ok());
  const root = new URL(url).href;
  await page.goto(root + "#help");
  await page.waitForSelector("#help:modal");
  assert.match(await page.locator("#help aside").innerText(), /No WAD files, proprietary binaries or ROMs/);
  assert.deepEqual(await page.locator("#help section > button").allInnerTexts(),
    ["QUICK START", "FLASHING", "CONTROLS", "SOUND", "DATA", "EMULATOR"]);
  assert(await page.locator("#help .sheet").evaluate(sheet => {
    const style = getComputedStyle(sheet);
    return style.paddingTop === "0px" && style.paddingBottom === "0px" &&
      [...sheet.querySelectorAll("section")].every(section => getComputedStyle(section).borderTopWidth === "0px");
  }));
  await page.locator('[aria-controls="help-music"]').click();
  await page.locator("#help-music strong").first().waitFor({state:"visible"});
  assert.match(await page.locator("#help-music").innerText(), /Roland SC-55mkII/);
  await page.goto(root + "#licenses");
  await page.waitForSelector("#licensesDialog:modal");
  await page.locator("#help").waitFor({state:"hidden"});
  assert.equal(await page.locator("#licensesDialog .sheet h2").first().evaluate(
    h => getComputedStyle(h, "::before").content), "none");
  await page.goBack();
  await page.waitForSelector("#help:modal");
  await page.keyboard.press("Escape");
  await page.waitForURL(root);
  await page.locator('[data-dialog="licensesDialog"]').click();
  await page.waitForURL(root + "#licenses");
  await page.goBack();
  await page.waitForURL(root);
  await page.goForward();
  await page.waitForSelector("#licensesDialog:modal");
  await page.reload();
  await page.waitForSelector("#licensesDialog:modal");
  await page.locator("#licensesDialog [data-close]").click();
  await page.waitForURL(root);
  await page.locator("#file").setInputFiles({name:/doom2\.wad$/i.test(path) ? "DOOM2.WAD" : "DOOM.WAD", mimeType:"application/octet-stream", buffer:await readFile(path)});
  await page.locator("#drop.loaded").waitFor();
  await page.locator("#buildCampaign").click();
  await page.locator("#screenshot:enabled").waitFor({timeout:60000});
  await page.locator("#openMusic").click();
  await page.locator("#listen").click();
  await page.waitForFunction(() => document.querySelector("#trackAudio").src.startsWith("blob:"), null, {timeout:60000});
  assert.deepEqual(errors, []);
  console.log("Bundled site, Open Graph, build worker and jukebox OK");
} finally {
  await browser.close();
}
