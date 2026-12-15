// Pass the served workbench URL and an episode-based IWAD.
import assert from "node:assert/strict";
import {readFile} from "node:fs/promises";
import {chromium} from "../rom-fixture.mjs";
import {buildLabels} from "../../src/web/builder/campaign.js";

for (const [mode, tag] of [["fm", "fm"], ["compact", "sc55mkii"], ["generaluser", "generaluser"]]) {
  const options = {musicMode:mode, fullSoundtrack:true};
  const build = {wad:"DOOM.WAD", maps:["E1M1", "E2M1", "E3M1"], options};
  const labels = buildLabels(build, "1.3.0");
  assert.equal(labels.filename, `valedoom_1.3.0_doom_e1-e3+jb_${tag}.bin`);
  assert.equal(labels.historyEpisodes, "E1-E3 + JB");
  build.maps.push("E4M1");
  assert.equal(buildLabels(build, "1.3.0").historyEpisodes, "E1-E4");
  assert.equal(buildLabels(build, "1.3.0").filename, `valedoom_1.3.0_doom_e1-e4+jb_${tag}.bin`);
}

const [url, path] = process.argv.slice(2);
const wad = {name:"DOOM.WAD", mimeType:"application/octet-stream", buffer:await readFile(path)};
const browser = await chromium.launch({executablePath:process.env.CHROMIUM_PATH});
try {
  const page = await browser.newPage();
  let builds = 0, measurements = 0;
  page.on("worker", worker => {
    const url = new URL(worker.url());
    if (url.pathname.endsWith("/worker.js")) {
      if (url.searchParams.has("measure")) measurements++;
      else builds++;
    }
  });
  const errors = [];
  page.on("pageerror", error => errors.push(error.message));
  await page.goto(url);
  const pedal = page.locator("#paraDial");
  const historyButton = page.locator("#openHistory");
  assert(await historyButton.isDisabled());
  assert(await pedal.isDisabled());
  assert(await page.locator("#volumeDial").isDisabled());
  await page.locator("#file").setInputFiles(wad);
  await page.locator("#drop.loaded").waitFor();
  assert.equal(await page.locator("#musicEngine").inputValue(), "generaluser");
  const episodes = page.locator("#chapters input");
  const jukebox = page.locator("#fullSoundtrack");
  assert(await episodes.count() > 1);
  assert(await episodes.evaluateAll(inputs => inputs.every(input => input.checked)));
  assert(await jukebox.isDisabled());
  // Select E1 before opening Settings so only this selection starts a size worker.
  await episodes.evaluateAll(inputs => inputs.slice(1).forEach(input => input.click()));
  assert(await jukebox.isEnabled());
  const measured = async () => {
    await page.waitForFunction(() => document.querySelector("#flashBudget")?.value > 0 &&
      document.querySelector("#sizeHeading").textContent === "Firmware size", null, {timeout:120000});
    return page.locator("#budgetTotal").textContent();
  };
  await page.locator("#openSettings").click();
  const boot = page.locator("#bootEntry");
  assert.equal(await boot.inputValue(), "menu");
  const budget = page.locator("#flashBudget");
  const height = await page.locator("#settings").evaluate(el => el.offsetHeight);
  const firstSize = await measured();
  assert.equal(await page.locator("dialog header .history-legend").count(), 0);
  await boot.selectOption("tuner");
  assert.equal(await measured(), firstSize);
  assert.equal(await budget.count(), 1);
  assert.equal(await budget.evaluate(el => el.offsetHeight), 6);
  assert.deepEqual(await page.locator("#budgetTotal meter").evaluateAll(nodes => nodes.map(n => n.getAttribute("aria-label"))), ["APP", "DSP"]);
  assert.equal(await page.locator("#chapters").evaluate(el => getComputedStyle(el).borderRadius),
    await page.locator("#musicEngine").evaluate(el => getComputedStyle(el).borderRadius));
  assert.equal(await page.locator("#settings").evaluate(el => el.offsetHeight), height);
  const estimate = await budget.evaluate(el => [el.value, el.max]);
  assert.equal(measurements, 1);
  await page.keyboard.press("Escape");
  await page.locator("#buildCampaign").click();
  await page.locator("#paraDial:enabled").waitFor({timeout:120000});
  await page.locator("#tunerMic:visible").waitFor();
  assert.equal(builds, 1);
  assert(await historyButton.isEnabled());
  await page.locator("#openHistory").click();
  const current = page.locator("#historyEntries [aria-current]");
  await current.waitFor();
  assert.equal(await page.locator("#historyEntries li").count(), 1);
  for (const name of ["APP", "DSP"]) {
    const meter = current.getByRole("meter", {name});
    const fraction = await meter.evaluate(el => el.value / el.max);
    const used = Number(await meter.getAttribute("aria-valuenow"));
    const limit = Number(await meter.getAttribute("aria-valuemax"));
    assert(used > 0 && used <= limit && Math.abs(fraction - used / limit) < 1e-6);
    assert((await meter.getAttribute("aria-valuetext")).includes(used.toLocaleString("en-US") + " B"));
  }
  for (const container of [current, page.locator("#budgetTotal")]) {
    const meter = container.locator(".history-meter");
    assert.equal(await meter.locator(".history-bar").count(), 1);
    const parts = await meter.locator("meter").evaluateAll(nodes=>nodes.map(el=>[Number(el.getAttribute("aria-valuetext").split(" ")[0].replaceAll(",","")),el.max]));
    assert.equal(await meter.textContent(), firstSize);
    const over = parts[0][0] > parts[0][1];
    assert.equal(await meter.evaluate(el => el.classList.contains("over")), over);
    assert.match(await meter.getAttribute("data-tip"), over ? /APP .*over.*\nDSP .*free/ : /APP .*free.*\nDSP .*free/);
  }
  assert.equal(await current.locator(".history-game").textContent(), "DOOM");
  assert.equal(await current.locator(".history-heading .history-episodes").textContent(), "E1");
  assert.equal(await current.locator(".history-heading .history-synth").textContent(), "GeneralUser GS");

  const app = await current.getByRole("meter", {name:"APP"}).evaluate(el => el.value);
  if (estimate[0] < estimate[1]) assert.equal(estimate[0], app);
  else assert(app <= estimate[1]);
  assert.equal(await page.locator('#budgetTotal meter[aria-label="DSP"]').evaluate(el => el.value),
    await current.getByRole("meter", {name:"DSP"}).evaluate(el => el.value));
  const download = await current.locator("a").getAttribute("download");
  const binSize = await current.locator("a").evaluate(async a => (await (await fetch(a.href)).blob()).size);
  assert.equal(firstSize, binSize.toLocaleString("en-US") + " B");
  const widths = await current.locator("meter").evaluateAll(nodes => nodes.map(n => n.getBoundingClientRect().width));
  assert(Math.abs(widths[0] - 3 * widths[1]) < 1);
  await current.locator(".history-bar").hover();
  await page.waitForSelector("#floatingTip .partition-tip.dsp");
  assert.equal(await page.locator("#floatingTip .partition-tip svg").count(), 2);
  assert.equal(await page.locator("#floatingTip strong").count(), 0);
  assert.equal(await page.locator("#floatingTip > *").count(), 2);
  assert(await page.locator("#floatingTip .partition-tip").evaluateAll(rows => rows.every(row =>
    row.querySelector("small").textContent.endsWith(" free") &&
    row.querySelector("small").offsetTop === row.querySelector("span").offsetTop)));
  assert.equal(await current.locator("[title]").count(), 0);
  const tip = page.getByRole("tooltip");
  assert.equal(await current.getAttribute("data-tip"), "ALREADY LOADED");
  await current.locator(".history-game").hover();
  await tip.waitFor();
  assert.equal(await tip.textContent(), "ALREADY LOADED");
  assert.equal(await current.evaluate(el => getComputedStyle(el).cursor), "not-allowed");
  for (const action of await current.locator(".history-actions .icon").all())
    assert.equal(await action.evaluate(el => getComputedStyle(el).cursor), "pointer");
  await current.locator("a").hover();
  await tip.waitFor();
  assert((await tip.textContent()).includes(download));
  assert(await tip.evaluate(el => {
    const css = getComputedStyle(el);
    return css.borderLeft === css.borderRight;
  }));
  assert.equal(await tip.evaluate(el => getComputedStyle(el).pointerEvents), "none");
  await page.mouse.move(2, 2);
  await tip.waitFor({state:"detached"});
  await page.reload();
  await page.locator("#paraDial:enabled").waitFor();
  await page.locator("#file").setInputFiles(wad);
  await page.locator("#paraDial:enabled").waitFor();
  await page.locator("#openSettings").click();
  assert(await episodes.first().isChecked());
  assert.equal(await page.locator("#chapters input:checked").count(), 1);
  assert.equal(await boot.inputValue(), "tuner");
  assert.equal(await measured(), firstSize);
  assert.equal(measurements, 1, "Reload should use the saved measurement");
  await page.locator("#fullSoundtrack").click();
  assert.equal(await budget.evaluate(el => el.value), 0);
  assert.equal(await page.locator("#sizeHeading").textContent(), "Measuring…");
  assert.match(await page.locator("#budgetTotal .history-values").innerText(), /^\d+%$/);
  assert.equal(await page.locator(".flash-budget").getAttribute("aria-busy"), "true");
  assert.equal(await page.locator("#settings").evaluate(el => el.offsetHeight), height);
  await measured();
  assert.equal(measurements, 2, "The jukebox setting must change the size key");
  await page.keyboard.press("Escape");
  await page.locator("#openHistory").click();
  const row = page.locator("#historyEntries li");
  await row.waitFor();
  assert.equal(await current.count(), 1);
  assert(await pedal.isEnabled());
  await page.keyboard.press("Escape");
  assert(await page.locator("#buildCampaign").isEnabled());
  await page.locator("#openSettings").click();
  await page.locator("#fullSoundtrack").click();
  await page.keyboard.press("Escape");
  assert(await page.locator("#buildCampaign").isDisabled());
  await page.reload();
  await page.locator("#file").setInputFiles(wad);
  await page.locator("#paraDial:enabled").waitFor();
  await page.locator("#openSettings").click();
  await page.locator("#fullSoundtrack").click();
  await page.locator("#buildCampaign:enabled").waitFor();
  assert(await pedal.isEnabled());
  assert(await historyButton.isEnabled());
  assert.equal(await page.locator("#buildCampaign .build-label").textContent(), "Build");
  await page.locator("#fullSoundtrack").click();
  await page.keyboard.press("Escape");
  await page.locator("#paraDial:enabled").waitFor();
  await page.locator("#lcdWipe").waitFor({state:"hidden"});
  await page.evaluate(() => {
    window.displayChanges = 0;
    new MutationObserver(records => { window.displayChanges += records.length; })
      .observe(document.querySelector("#lcdWipe"), {attributes:true, attributeFilter:["hidden"]});
  });
  await page.locator("#file").setInputFiles(wad);
  assert(await page.locator("#buildCampaign").isDisabled());
  assert.equal(await page.locator("#buildCampaign .build-label").textContent(), "Build");
  await page.waitForLoadState("networkidle");
  await page.locator("#openHistory").click();
  assert.equal(await current.locator("a").getAttribute("download"), download);
  await page.keyboard.press("Escape");
  assert(await pedal.isEnabled());
  assert.equal(await page.evaluate(() => window.displayChanges), 0);
  assert.equal(builds, 1, "Restoring from history or matching inputs started the builder");
  await page.locator("#openHistory").focus();
  await page.keyboard.press("Minus");
  assert.equal(await page.locator("#volumeDial").getAttribute("aria-valuenow"), "95");
  await page.keyboard.press("NumpadAdd");
  assert.equal(await page.locator("#volumeDial").getAttribute("aria-valuenow"), "100");
  await page.keyboard.press("BracketRight");
  assert.equal(await pedal.evaluate(e => e.style.getPropertyValue("--angle")), "15deg");
  await page.keyboard.press("BracketLeft");
  await page.keyboard.press("p");
  await page.waitForTimeout(100);
  const frame = await page.locator("#screen").evaluate(c => c.toDataURL());
  await page.keyboard.down("p");
  try {
    await page.waitForFunction(old => document.querySelector("#screen").toDataURL() !== old, frame);
  } finally { await page.keyboard.up("p"); }
  await page.locator("#pedalFoot").hover();
  await page.mouse.down();
  await page.locator("#pedalFoot.pressed").waitFor();
  await page.mouse.up();
  assert.equal(await page.locator("#pedalFoot.pressed").count(), 0);
  await page.locator("#openSettings").click();
  await jukebox.check();
  for (const episode of await episodes.all()) await episode.check();
  assert(await jukebox.isDisabled());
  assert.equal(await jukebox.isChecked(), false);
  await episodes.last().uncheck();
  assert(await jukebox.isEnabled());
  assert(await jukebox.isChecked());
  assert.deepEqual(errors, []);
  console.log("Verified firmware cache reuse, settings invalidation and restore without a WAD.");
} finally { await browser.close(); }
