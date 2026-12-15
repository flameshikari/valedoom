// Run against the staged static site and a local IWAD. No Web MIDI access.
import {mapTitle, readChapters} from '../../src/web/builder/campaign.js';
import assert from 'node:assert/strict';
import {spawnSync} from 'node:child_process';
import {resolve, basename} from 'node:path';
import {readFile} from 'node:fs/promises';
import {fileURLToPath} from 'node:url';
import {chromium, mockRoms, selectRoms} from '../rom-fixture.mjs';

const [url, ...wads] = process.argv.slice(2);
if (!url || !wads.length) throw Error('Usage: node test/browser/workbench.mjs URL WAD [WAD...]');
const root = fileURLToPath(new URL('../../', import.meta.url));
const browser = await chromium.launch({executablePath: process.env.CHROMIUM_PATH});
try {
  const page = await browser.newPage();
  await mockRoms(page, {parity:true});
  const unexpected = [];
  page.context().on('request', request => {
    if (request.method() !== 'GET' || new URL(request.url()).origin !== new URL(url).origin)
      unexpected.push(request.url());
  });
  await page.addInitScript(() => {
    const start = AudioBufferSourceNode.prototype.start;
    AudioBufferSourceNode.prototype.start = function (...args) {
      if (this.buffer?.getChannelData(0).some(sample => sample !== 0)) window.hasGameAudio = true;
      return start.apply(this, args);
    };
  });
  await page.goto(url);
  // A stale section is retried once. Never accept a persistently wrong DSP.
  for (const [section, permanent] of [['engine.dat', false], ['dsp.dat', true]]) {
    let attempts = 0;
    const target = request => request.pathname.endsWith('/' + section);
    await page.route(target, route => {
      attempts++;
      assert(route.request().url().includes('?sha256='));
      return attempts === 1 || permanent ? route.fulfill({body:'stale'}) : route.continue();
    });
    const load = page.evaluate(async () => {
      const {loadFirmware} = await import('./builder/engine.js');
      const {sections, manifest} = await loadFirmware();
      return sections[0].length > 0 && sections[1].length === manifest.dspBytes;
    });
    if (permanent) await assert.rejects(load, /Checksum mismatch after retry for dsp\.dat/);
    else assert(await load);
    assert.equal(attempts, 2);
    await page.unroute(target);
  }
  await page.locator('#file').setInputFiles({name:'other.wad',mimeType:'application/octet-stream',buffer:Buffer.alloc(12)});
  await page.waitForFunction(() => document.querySelector('#wadNotice').textContent.length > 0);
  assert.match(await page.locator('#wadNotice').textContent(), /DOOM.WAD or DOOM2.WAD/);
  for (const [i, wad] of wads.entries()) {
    await page.evaluate(() => { window.hasGameAudio = false; });
    const name = basename(wad).includes('2') ? 'DOOM2.WAD' : 'DOOM.WAD';
    await page.locator('#file').setInputFiles({name, mimeType:'application/octet-stream', buffer:await readFile(wad)});
    await page.waitForFunction(sequel => {
      const disk = document.querySelector('#drop').classList;
      return disk.contains('loaded') && disk.contains('sequel') === sequel;
    }, name === 'DOOM2.WAD');
    // A cached alternate WAD enables Swap but must never change the hover action.
    await page.locator('#drop').hover();
    await page.waitForFunction(() => getComputedStyle(document.querySelector('.disk-actions')).opacity === '1',
      null, {timeout:3000});
    assert(await page.locator('.drop-plus').isHidden());
    await page.locator('#insertWad').hover();
    await page.mouse.move(0, 0);
    if (!i) await selectRoms(page);
    await page.locator('#openSettings').click();
    assert.equal(await page.locator('#musicMode').count(), 0);
    if (!i) {
      await page.locator('#musicEngine').selectOption('sc55');
    }
    const episodes = page.locator('#chapters input');
    assert(await episodes.count() > 0);
    assert(await episodes.evaluateAll(inputs => inputs.every(input => input.checked)), name + ' should start with all episodes selected');
    assert(await page.locator('#fullSoundtrack').isDisabled());
    await page.keyboard.press('Escape');
    await page.locator('#buildCampaign').click();
    await page.waitForFunction(() => !document.querySelector('#screenshot').disabled ||
      document.querySelector('#buildStatus').classList.contains('error'), null, {timeout: 120000});
    assert(await page.locator('#screenshot').isEnabled(), await page.locator('#buildStatus').innerText());
    await page.waitForFunction(() => !document.querySelector('#screenshot').disabled);
    const screen = page.locator('#screen');
    const initial = await screen.evaluate(canvas => canvas.toDataURL());
    await page.locator('#openSettings').click();
    await page.keyboard.press('w');
    assert.match(await page.locator('#previewState').textContent(), /Ready|Paused/);
    await page.keyboard.press('Escape');
    await page.locator('#openHistory').focus();
    await page.keyboard.press('Tab'); // The emulator handles Back even when a page button has focus.
    for (const key of ['w', 'a', 's', 'd', 'ArrowUp', 'ArrowLeft', 'ArrowDown', 'ArrowRight']) await page.keyboard.press(key);
    assert.match(await page.locator('#previewState').textContent(), /Playing/);
    assert.equal(await page.evaluate(() => document.activeElement.id), 'screen');
    await page.waitForTimeout(300);
    assert(!await page.evaluate(() => window.hasGameAudio), 'Main menu must be silent');
    assert.equal(await page.locator('#sound').count(), 0);
    await page.keyboard.press('Space');
    await page.waitForFunction(() => window.hasGameAudio === true);
    await page.keyboard.down('q');
    try {
      await page.waitForFunction(before => document.querySelector('#screen').toDataURL() !== before, initial);
    } finally { await page.keyboard.up('q'); }
    assert.equal(await page.locator('#buildStatus').textContent(), 'Firmware ready.');
    await page.locator('#openHistory').click();
    const download = page.locator('#historyEntries [aria-current] a');
    const filename = await download.getAttribute('download');
    assert.match(filename, /^valedoom_\d+\.\d+\.\d+_doom2?_e1(-e\d)?_sc55mkii\.bin$/);
    const {maps:packed, options} = await page.evaluate(async () => {
      const {maps, options} = await (await import("./builder/history.js")).latestBuild();
      return {maps, options};
    });
    const first = packed[0], last = packed.at(-1);
    await page.keyboard.press('Escape');
    const available = (await readChapters(new File([await readFile(wad)], name))).flatMap(chapter => chapter.maps);
    assert.deepEqual(options.maps, available);
    const names = available.slice(available.indexOf(first), available.indexOf(last) + 1);
    assert.equal(names[0], first);
    assert.equal(names.at(-1), last);
    for (const name of names.slice(1)) {
      await page.keyboard.press('Backspace');
      await page.keyboard.press('ArrowDown');
      await page.keyboard.press('Space'); // Levels opens at the current map.
      await page.keyboard.press('ArrowRight');
      await page.keyboard.press('Space');
      await page.waitForFunction(n => document.querySelector('#previewState').textContent.startsWith(n + ' –'), mapTitle(name));
    }
    await page.evaluate(() => window.dispatchEvent(new Event('blur')));
    assert.match(await page.locator('#previewState').textContent(), /Paused/);
    await page.locator('[data-guide="pedal"]').click();
    const frets = page.locator('#previewKeys [data-pitch]');
    assert.equal(await frets.count(), 11);
    assert.equal(await page.locator('.fretboard button').count(), 0);
    await frets.nth(1).click();
    assert.match(await page.locator('#previewState').textContent(), /Paused/);
    await page.locator('.pedal-guide').waitFor();
    assert(await page.locator('.keys-guide').isHidden());
    await page.keyboard.press('Escape');
    await page.locator('[data-guide="keys"]').click();
    await page.locator('.keys-guide').waitFor();
    assert(await page.locator('.guitar-guide').isHidden());
    await page.keyboard.press('Escape');
    await page.locator('.lcd').click();
    await page.locator('.expanded .lcd').click();
    assert.equal(await page.locator('.expanded .lcd').evaluate(el => getComputedStyle(el).cursor), 'default');
    await page.locator('#zoomControls').click();
    await page.locator('.keys-guide').waitFor();
    assert(await page.locator('.pedal-guide').isHidden());
    assert(await page.locator('.guitar-guide').isHidden());
    assert.equal(await page.locator('.control-tabs').count(), 0);
    await page.keyboard.press('Escape');
    await page.keyboard.press('Escape');
    const pending = page.waitForEvent('download');
    await page.locator('#openHistory').click();
    await download.click();
    const path = resolve(root, 'build', 'browser-test-' + i + '.bin');
    await (await pending).saveAs(path);
    await page.keyboard.press('Escape');
    const imported = await browser.newPage();
    await imported.goto(url);
    const input = imported.locator('#file');
    assert.equal(await input.getAttribute('accept'), '.wad,.bin');
    await input.setInputFiles(path);
    await imported.locator('#paraDial:enabled').waitFor();
    await imported.locator('#openHistory').click();
    assert.equal(await imported.locator('#historyEntries [aria-current] .history-game').innerText(),
      name === 'DOOM.WAD' ? 'DOOM' : 'DOOM II');
    await imported.reload();
    await imported.locator('#paraDial:enabled').waitFor();
    await imported.close();
    const check = spawnSync('python3',['test/web_image.py',path,resolve(wad)],{cwd:root,stdio:'inherit'});
    assert.equal(check.status,0);
  }
  assert.deepEqual(unexpected,[]);
} finally { await browser.close(); }
