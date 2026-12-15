import {buildLabels, mapTitle} from "./campaign.js";
import {engineManifest, loadFirmware} from "./engine.js";
import {defaultBootEntry} from "./image.js";
import {parseMeta} from "../vendor/catalog.js";
const panel = document.querySelector("#buildHistory");
const list = document.querySelector("#historyEntries");
const sheet = list.parentElement;
const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)");
let resizeAnimation;
const status = document.querySelector("#historyStatus");
let database;
let revision = 0;
let urls = [];
let saveError = "";
const openHistory = document.querySelector("#openHistory");
const clearHistory = document.querySelector("#clearHistory");
let hasBuilds = false;
let currentBuild = null;

export function setCurrentBuild(build) {
  currentBuild = build;
  setHistoryLocked(historyLocked);
  if (panel.open) refresh();
}

function isCurrent(build) {
  return currentBuild && (currentBuild === build ||
    (build.cacheKey && build.cacheKey === currentBuild.cacheKey) ||
    (build.id != null && build.id === currentBuild.id));
}
let historyLocked = false;
const changes = typeof BroadcastChannel === "function" ? new BroadcastChannel("valedoom-build-history") : null;

export function setHistoryLocked(locked) {
  const changed = historyLocked !== locked;
  historyLocked = locked;
  // Browsing and downloading remain available during a flash.
  openHistory.disabled = !hasBuilds && !currentBuild;
  clearHistory.disabled = locked || !hasBuilds;
  if (changed && panel.open) refresh();
}

function historyChanged() {
  changes?.postMessage("changed");
  return refresh();
}


function openDatabase() {
  if (!database) {
    database = new Promise((resolve, reject) => {
      const request = indexedDB.open("valedoom-builds", 5);
      request.onupgradeneeded = event => {
        const store = event.oldVersion === 0
          ? request.result.createObjectStore("builds", {keyPath:"id", autoIncrement:true})
          : request.transaction.objectStore("builds");
        if (event.oldVersion < 2) store.createIndex("cacheKey", "cacheKey", {unique:true});
        if (event.oldVersion < 3) request.result.createObjectStore("wads");
        if (event.oldVersion < 4) request.result.createObjectStore("tracks");
        request.result.createObjectStore("preferences");
      };
      request.onblocked = () => reject(Error("Close older workbench tabs to unlock build history."));
      request.onsuccess = () => {
        request.result.onversionchange = () => { request.result.close(); database = undefined; };
        resolve(request.result);
      };
      request.onerror = () => reject(request.error);
    }).catch(error => { database = undefined; throw error; });
  }
  return database;
}

async function transaction(mode, action, storeName = "builds") {
  const db = await openDatabase();
  return new Promise((resolve, reject) => {
    const tx = db.transaction(storeName, mode);
    const request = action(tx.objectStore(storeName));
    tx.oncomplete = () => resolve(request.result);
    tx.onabort = () => reject(tx.error);
  });
}

export function preferencesStore(action, mode = "readonly") {
  return transaction(mode, action, "preferences");
}

export async function resetWorkbenchStorage() {
  const db = await openDatabase();
  await new Promise((resolve, reject) => {
    const stores = Array.from(db.objectStoreNames);
    const tx = db.transaction(stores, "readwrite");
    for (const name of stores) tx.objectStore(name).clear();
    tx.oncomplete = resolve;
    tx.onabort = () => reject(tx.error);
  });
  if (globalThis.caches) {
    const names = await caches.keys();
    await Promise.all(names.filter(name => name.startsWith("valedoom-")).map(name => caches.delete(name)));
  }
  for (const name of Object.keys(localStorage)) {
    if (name.startsWith("valedoom-")) localStorage.removeItem(name);
  }
  changes?.postMessage("changed");
}

async function digest(bytes) {
  const hash = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
  return Array.from(hash, byte => byte.toString(16).padStart(2, "0")).join("");
}

const fileHashes = new WeakMap();
export function hashFile(file) {
  if (!fileHashes.has(file)) fileHashes.set(file, file.arrayBuffer().then(digest));
  return fileHashes.get(file);
}

const retailHashes = new Map([
  ["DOOM.WAD", "6fdf361847b46228cfebd9f3af09cd844282ac75f3edbb61ca4cb27103ce2e7f"],
  ["DOOM2.WAD", "10d67824b11025ddd9198e8cfc87ca335ee6e2d3e63af4180fa9b8a471893255"]
]);

export async function cacheWad(file) {
  const name = file.name.toUpperCase();
  if (!globalThis.crypto?.subtle || await hashFile(file) !== retailHashes.get(name)) return false;
  await transaction("readwrite", store => store.put(file, name), "wads");
  return true;
}

export const cachedWadNames = () => transaction("readonly", store => store.getAllKeys(), "wads");
export const loadCachedWad = name => transaction("readonly", store => store.get(name), "wads");

export async function sameWad(current, candidate) {
  if (!current || current.size !== candidate.size ||
      current.name.toUpperCase() !== candidate.name.toUpperCase()) return false;
  if (current === candidate) return true;
  if (globalThis.crypto?.subtle) {
    const [a, b] = await Promise.all([hashFile(current), hashFile(candidate)]);
    return a === b;
  }
  const [a, b] = await Promise.all([current.arrayBuffer(), candidate.arrayBuffer()]);
  const other = new Uint8Array(b);
  return new Uint8Array(a).every((byte, i) => byte === other[i]);
}

export async function trackCacheKey(blob, synth, roms) {
  const [{audioHash}, track, romHashes] = await Promise.all([
    engineManifest(), hashFile(blob), Promise.all(roms.map(hashFile))
  ]);
  if (!audioHash) throw Error("Missing audio renderer version");
  return JSON.stringify([audioHash, synth, track, romHashes.sort()]);
}
export const cachedTrack = key => transaction("readonly", store => store.get(key), "tracks");
export const saveTrack = (key, wav) => transaction("readwrite", store => store.put(wav, key), "tracks");

async function buildKey({file, maps, startMap, musicMode, fullSoundtrack, roms, bootEntry = defaultBootEntry}) {
  const [{builderHash}, wad, romHashes] = await Promise.all([engineManifest(), hashFile(file), Promise.all((roms || []).map(hashFile))]);
  if (!builderHash) throw Error("Missing builder version");
  const config = [builderHash, wad, file.name.toUpperCase(), maps, startMap, musicMode, fullSoundtrack, romHashes.sort(), bootEntry];
  const cacheKey = await digest(new TextEncoder().encode(JSON.stringify(config)));
  return {cacheKey, builderHash, wadHash:wad};
}

export async function lookupSize(options) {
  const {cacheKey, builderHash} = await buildKey({...options, bootEntry:"pedal"});
  const key = "size:" + cacheKey;
  const size = await preferencesStore(store => store.get(key)).catch(() => null);
  return {size, key, builderHash};
}

export async function lookupBuild(options) {
  const {cacheKey, builderHash, wadHash} = await buildKey(options);
  const build = await transaction("readonly", store => store.index("cacheKey").get(cacheKey));
  return {cacheKey, build, builderHash, wadHash};
}

export function rememberBuild(build) {
  try {
    localStorage.setItem("valedoom-last-image", JSON.stringify(build.cacheKey || build.id));
  } catch { /* IndexedDB can still be available without localStorage. */ }
}

function forgetLastBuild() {
  try { localStorage.setItem("valedoom-last-image", "false"); } catch { /* Storage is optional in private browsing. */ }
}

export async function latestBuild() {
  let key;
  try { key = JSON.parse(localStorage.getItem("valedoom-last-image")); } catch { /* Storage is optional in private browsing. */ }
  if (key === false) return;
  if (key) {
    const build = await transaction("readonly", store => typeof key === "string"
      ? store.index("cacheKey").get(key) : store.get(key));
    if (build) return build;
  }
  const newest = await transaction("readonly", store => store.openCursor(null, "prev"));
  return newest?.value;
}

export async function saveBuild(build) {
  setCurrentBuild(build);
  try {
    build.id = await transaction("readwrite", store => store.add(build));
    hasBuilds = true;
    if (currentBuild === build) rememberBuild(build);
    saveError = "";
  } catch (error) {
    if (error?.name !== "ConstraintError") saveError = "Storage unavailable. Download this BIN before closing the page.";
  }
  await historyChanged();
}

function resetList() {
  list.replaceChildren();
  urls.forEach(url => URL.revokeObjectURL(url));
  urls = [];
}

function historyTime(timestamp) {
  const d = new Date(timestamp);
  const two = n => String(n).padStart(2, "0");
  const date = [d.getFullYear() % 100, d.getMonth()+1, d.getDate()].map(two).join(".");
  const time = [d.getHours(), d.getMinutes(), d.getSeconds()].map(two).join(":");
  return date + " " + time;
}

// Include the complete engine after the HTFW header and DSP. The version
// record sits near the end of the engine, beyond 128 KiB in recent builds.
async function describe(build, firmware) {
  const engine = firmware?.sections[0];
  const prefix = firmware ? 88 + firmware.manifest.dspBytes + firmware.manifest.assetOffset : 160 * 1024;
  const head = new Uint8Array(await build.blob.slice(0, prefix).arrayBuffer());
  const meta = parseMeta(head);
  const view = new DataView(head.buffer);
  if (head.length < 88 || head[0x22] !== 2 || head[0x3b] !== 0x63 || head[0x4b] !== 0x62)
    return {meta};
  const dspSize = view.getUint32(0x44, true), appSize = view.getUint32(0x54, true);
  if (88 + dspSize + appSize !== build.blob.size || dspSize > head.length - 88) return {meta};
  // OpenGP5 pads its fixed DSP partition with erased words (0xff).
  let used = dspSize;
  while (used >= 4 && view.getUint32(88 + used - 4, true) === 0xffffffff) used -= 4;
  const compatible = engine && appSize >= engine.length &&
    engine.every((byte, i) => byte === head[88 + dspSize + i]);
  return {meta, appSize, dspSize, used, compatible};
}

function node(tag, text, className) {
  const element = document.createElement(tag);
  if (text) element.textContent = text;
  if (className) element.className = className;
  return element;
}

function action(icon, label, tag = "button") {
  const control = node(tag, "", "icon");
  if (tag === "button") control.type = "button";
  control.setAttribute("aria-label", label);
  control.dataset.tip = label;
  control.innerHTML = '<svg aria-hidden="true" viewBox="0 0 18 18"><use href="#m-' + icon + '"/></svg>';
  return control;
}

const sizeText = n => n.toLocaleString("en-US") + " B";
export function partitionMeter(app, dsp, dspSize, bin, appSize = 0x13f000 - 0x10000) {
  const row = node("div", "", "history-meter");
  const rail = node("div", "", "history-bar");
  const values = node("span", "", "history-values");
  const details = [];
  for (const [label, used, limit] of [["APP", app, appSize], ["DSP", dsp, dspSize]]) {
    const segment = node("meter");
    segment.max = limit;
    segment.value = used;
    segment.style.setProperty("--usage", 100 * segment.value / segment.max + "%");
    const over = used > limit;
    const balance = sizeText(Math.abs(limit - used)) + (over ? " over" : " free");
    const detail = sizeText(used) + " / " + sizeText(limit) + " – " + balance;
    details.push(label + " " + detail);
    segment.classList.toggle("over", over);
    segment.setAttribute("role", "meter");
    segment.setAttribute("aria-label", label);
    segment.setAttribute("aria-valuemin", 0);
    segment.setAttribute("aria-valuemax", limit);
    segment.setAttribute("aria-valuenow", Math.min(used, limit));
    segment.setAttribute("aria-valuetext", detail);
    rail.append(segment);
  }
  row.classList.toggle("over", app > appSize || dsp > dspSize);
  if (app || dsp) {
    row.dataset.tip = details.join("\n");
    row.tabIndex = 0;
  }
  values.textContent = bin ? sizeText(bin) : "—";
  row.append(rail, values);
  return row;
}

function entry(build, {meta, appSize, dspSize, used, compatible}) {
  const item = node("li");
  const heading = node("div", "", "history-heading");
  const active = isCurrent(build);
  const unsafe = meta?.version === "1.1.5";
  const canLoad = !historyLocked && !active && !unsafe && compatible && meta?.id === "valedoom";
  if (!active && !canLoad) {
    item.dataset.unavailable = "";
    item.dataset.tip = historyLocked ? "Wait for the transfer to finish." :
      unsafe ? "1.1.5 startup fault. Rebuild from WAD." :
      meta?.id !== "valedoom" ? "Different firmware ID. Rebuild from WAD." :
      "Incompatible engine. Rebuild from WAD or download the BIN.";
  }
  const version = meta?.version?.replace(/^v/i, "") || "unknown";
  const labels = buildLabels(build, version);
  const title = node(canLoad ? "button" : "strong", labels.game);
  title.className = "history-game";
  const stamp = node("div", "", "history-stamp");
  stamp.append(node("time", historyTime(build.created)));
  heading.append(title, node("span", version, "history-version"),
    node("span", labels.historyEpisodes, "history-episodes"),
    node("span", labels.synth, "history-synth"), stamp);
  if (active) {
    item.setAttribute("aria-current", "true");
    item.dataset.tip = "ALREADY LOADED";
    stamp.append(node("span", "Loaded", "history-loaded"));
  }
  const actions = node("div", "", "history-actions");
  if (canLoad) {
    title.type = "button";
    title.setAttribute("aria-label", "Load " + title.textContent + " · " + historyTime(build.created));
    title.onclick = async () => {
      title.disabled = true;
      try { if (await restoreBuild(build) === false) await refresh(); else panel.close(); }
      catch (error) { status.textContent = error.message || "Could not load this image."; }
      finally { title.disabled = false; }
    };
  }
  // 1.1.5 overflows the panel stack while decoding its logo.
  if (!unsafe) {
    const link = action("download", "Download BIN", "a");
    link.href = URL.createObjectURL(build.blob);
    urls.push(link.href);
    link.download = labels.filename;
    link.dataset.tip = "Download BIN\n" + labels.filename;
    if (build.next) link.dataset.tip += "\nNext volume starts at " + mapTitle(build.next);
    actions.append(link);
  }
  const remove = action("trash", "Remove");
  remove.disabled = historyLocked;
  remove.onclick = async () => {
    if (historyLocked) return;
    remove.disabled = true;
    try {
      if (build.id != null) await transaction("readwrite", store => store.delete(build.id));
      if (isCurrent(build)) { forgetLastBuild(); clearImage?.(); }
      await historyChanged();
    } catch { status.textContent = "Could not remove this build."; remove.disabled = false; }
  };
  actions.append(remove);
  heading.append(actions);
  item.append(heading);
  if (appSize && dspSize) {
    const meter = partitionMeter(appSize, used, dspSize, build.blob.size);
    if (canLoad) meter.onclick = () => title.click();
    item.append(meter);
  }
  return item;
}

async function refresh() {
  const version = ++revision;
  try {
    const showing = panel.open;
    const result = await transaction("readonly", store => showing ? store.getAll() : store.count())
      .catch(error => { if (!currentBuild) throw error; return showing ? [] : 0; });
    if (version !== revision) return;
    hasBuilds = Boolean(showing ? result.length : result);
    setHistoryLocked(historyLocked);
    if (!showing || !panel.open) return;
    const builds = result.reverse();
    // Keep the loaded BIN downloadable even if IndexedDB is full or disabled.
    const index = builds.findIndex(isCurrent);
    if (index >= 0) builds.unshift(...builds.splice(index, 1));
    else if (currentBuild) builds.unshift(currentBuild);
    const firmware = await loadFirmware(["engine.dat"]).catch(() => null);
    const details = await Promise.all(builds.map(build => describe(build, firmware)));
    if (version !== revision || !panel.open) return;
    resetList();
    status.textContent = saveError || (builds.length ? "" : "Completed builds will appear here.");
    list.append(...builds.map((build, i) => entry(build, details[i])));
  } catch {
    if (version !== revision || !panel.open) return;
    status.textContent = saveError || "Build history is unavailable in this browser.";
  }
  if (sheet.hasAttribute("aria-busy")) {
    const from = sheet.offsetHeight;
    sheet.removeAttribute("aria-busy");
    limitRows();
    const to = sheet.offsetHeight;
    if (!reducedMotion.matches && from !== to) {
      resizeAnimation = sheet.animate([
        {height:from + "px", overflow:"hidden"},
        {height:to + "px", overflow:"hidden"}
      ], {duration:240, easing:"ease-out"});
    }
  } else limitRows();
}
// Measure the first five rows, including any next-volume or compatibility notes.
function limitRows() {
  if (sheet.hasAttribute("aria-busy")) return;
  const rows = Array.from(list.children).slice(0, 5);
  const height = rows.reduce((sum, row) => sum + row.getBoundingClientRect().height, status.offsetHeight);
  sheet.style.maxHeight = list.children.length > 5 ? Math.ceil(height) + "px" : "";
}
new ResizeObserver(limitRows).observe(list);

const confirmation = document.querySelector("#clearHistoryDialog");
clearHistory.onclick = () => {
  confirmation.returnValue = "";
  confirmation.showModal();
};
confirmation.onclose = async () => {
  if (confirmation.returnValue !== "clear" || clearHistory.disabled) return;
  clearHistory.disabled = true;
  try {
    await transaction("readwrite", store => store.clear());
    forgetLastBuild();
    clearImage?.();
    saveError = "";
    panel.close();
    await historyChanged();
  } catch {
    status.textContent = "Could not clear the history cache.";
    setHistoryLocked(historyLocked);
  }
};
panel.addEventListener("panelopen", () => {
  resizeAnimation?.cancel();
  sheet.style.maxHeight = "";
  sheet.setAttribute("aria-busy", "true");
  sheet.scrollTop = 0;
  refresh();
});
changes?.addEventListener("message", refresh);
export const historyReady = refresh();
window.addEventListener("pageshow", event => { if (event.persisted) refresh(); });
panel.addEventListener("close", async () => {
  await Promise.allSettled(panel.getAnimations().map(animation => animation.finished));
  if (!panel.open) {
    resetList();
    refresh();
  }
});

let clearImage;
export function onClearHistory(handler) { clearImage = handler; }

let restoreBuild;
export function onRestoreBuild(handler) { restoreBuild = handler; }
