import assert from "node:assert/strict";
import {chromium} from "../rom-fixture.mjs";

const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH});
try {
  const page = await browser.newPage({reducedMotion:"reduce"});
  page.setDefaultTimeout(5000);
  await page.addInitScript(() => Object.defineProperty(navigator, "requestMIDIAccess", {
    value:() => { throw Error("Unexpected MIDI access"); }
  }));
  await page.route("**/vendor/webmidi.js", route => route.fulfill({contentType:"text/javascript", body:`
    export const webMidiPorts = () => ({names:async () => ["Test GP-5"]});
  `}));
  await page.route("**/vendor/gp5flash.js", route => route.fulfill({contentType:"text/javascript", body:`
    export * from "./gp5flash.js?protocol";
    import {MODE_LOADER, MODE_OPEN, NAMES} from "./gp5flash.js?protocol";
    export const status = () => ["Test GP-5", MODE_LOADER];
    export async function flash(ports, sections, log, progress) {
      window.transfers = (window.transfers || 0) + 1;
      const name = NAMES[sections[0][0]];
      progress(name, 1, 4);
      await new Promise(resolve => { window.nextPacket = resolve; });
      log("Second packet");
      progress(name, 2, 4);
      await new Promise(resolve => { window.finishTransfer = resolve; });
      if (window.fail) throw Error("USB disconnected");
      return MODE_OPEN;
    }
  `}));
  await page.goto(process.argv[2]);
  const ui = selector => page.locator(selector);
  await ui("#file").setInputFiles(process.argv[3]);
  await ui("#paraDial:enabled").waitFor();
  await ui("#connect").click();
  await ui("#connect:enabled").waitFor();
  assert.equal(await ui("#connect use").getAttribute("href"), "#m-unplug");
  await ui("#openFlash").click();
  for (const fail of [false, true]) {
    await page.evaluate(value => { window.fail = value; }, fail);
    await ui("#agree").check();
    await ui("#flash").click();
    await ui("#progressText").getByText(/25%/).waitFor();
    assert.equal(await ui("#flashDialog header use").getAttribute("href"), "#m-minimize");
    await page.getByRole("button", {name:"Minimize Flash"}).click();
    await ui("#openFlash[aria-busy=true] .build-spinner").waitFor();
    for (const id of ["buildCampaign","openSettings","openSynth","connect","openStats","choose","insertWad","swapWad","agree","flash"])
      assert(await ui("#" + id).isDisabled(), id);
    assert(await ui("#screenshot").isEnabled());
    await ui("#openHistory").click();
    await ui("#historyEntries .history-actions a").first().waitFor();
    assert(await ui("#clearHistory").isDisabled());
    assert(await ui("#historyEntries .history-actions button").first().isDisabled());
    await page.evaluate(() => window.nextPacket());
    await page.keyboard.press("Escape");
    await ui("#openFlash").click();
    await ui("#progressText").getByText(/50%/).waitFor();
    assert.match(await ui("#logDetails").innerText(), /Second packet/);
    await page.keyboard.press("Escape");
    await page.evaluate(() => window.finishTransfer());
    await ui("#openFlash[aria-busy=false]").waitFor();
    assert(await ui("#connect").isEnabled());
    if (!fail) await ui("#openFlash").click();
    await ui("#flashDialog[open]").waitFor();
    assert.equal(await ui("#flashDialog header use").getAttribute("href"), "#m-close");
    assert.match(await ui("#flashStatus").innerText(), fail ? /USB disconnected/ : /Firmware written/);
    assert.equal(await page.evaluate(() => window.transfers), fail ? 2 : 1);
  }
  console.log("Background flash, progress, interlocks and disconnect recovery passed");
} finally {
  await browser.close();
}
