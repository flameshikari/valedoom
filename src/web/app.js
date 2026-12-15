import {workerUrl, asset} from "./runtime.js";
import {installStats} from "./pedal/stats.js";
import {romsReady, selectedRoms, dropRoms} from "./audio/synthesizers.js";
import {musicPicker, preference, remember} from "./ui/preferences.js";
import {defaultBootEntry, inspectCampaign} from "./builder/image.js";
import {loadFirmware} from "./builder/engine.js";
import {setAction, scheduleDiskIntro, droppedFiles, enablePanelLinks} from "./ui/panels.js";
import {partitionMeter, historyReady, resetWorkbenchStorage, onClearHistory, lookupSize, preferencesStore, cacheWad, cachedWadNames, loadCachedWad, saveBuild, setCurrentBuild, setHistoryLocked, lookupBuild, onRestoreBuild, sameWad, hashFile, rememberBuild, latestBuild} from "./builder/history.js";
import {loadSoundtrack, clearSoundtrack} from "./audio/jukebox.js";
import { clearSkin, loadSkin, setBuildFace, showDropFace } from "./ui/skin.js";
import { episode, readChapters } from "./builder/campaign.js";
import { powerOnDisplay, preparePreview, resetPreview, loadPreview, showStandby, transitionBackdrop } from "./emulator/preview.js";
import * as gp5 from "./vendor/gp5flash.js";
import { parseMeta } from "./vendor/catalog.js";
import { webMidiPorts } from "./vendor/webmidi.js";
import {command, readPlatform, readValedoomVersion} from "./pedal/device.js";

const el = (id) => document.getElementById(id);
const bytes = (n) => `${new Intl.NumberFormat("en-US").format(n)} B`;
const modeNames = {
  [gp5.MODE_OPEN]: "OpenGP5",
  [gp5.MODE_STOCK]: "stock firmware",
  [gp5.MODE_LOADER]: "bootloader",
  [gp5.MODE_SILENT]: "port detected, no firmware response",
};
let campaignFile = null;
const availableWads = new Map();
const activeWadKey = "valedoom-active-wad";

function rememberWad(name) {
  try { localStorage.setItem(activeWadKey, name.toUpperCase()); } catch { /* Storage is optional in private browsing. */ }
}

function alternateWad() {
  return el("drop").classList.contains("sequel") ? "DOOM.WAD" : "DOOM2.WAD";
}
let chapters = [];
let worker = null;
let building = false;
let checkingCache = false;
let selection = 0;
let sourceRequest = 0;
let image = null;
let previewReady, soundtrackReady;
let ports = null;
let heartbeat = null;
let device = null;
let connecting = false;
let flashing = false;
const midiAvailable = window.isSecureContext && typeof navigator.requestMIDIAccess === "function";
const statsPanel = installStats({
  midiAvailable, syncControls,
  getPorts: async () => {
    await heartbeat;
    return ports ??= await webMidiPorts();
  },
  reportDevice(found, link) {
    el("agree").checked = false;
    return setDevice(found, link);
  },
});

function message(id, text = "", error = false) {
  const box = el(id);
  box.hidden = !text;
  box.textContent = text;
  box.classList.toggle("error", error);
}

function syncControls() {
  setBuildFace(building && !image);
  const usbBusy = connecting || flashing || statsPanel.active;
  el("openStats").disabled = usbBusy || !device?.version;
  const canWrite = Boolean(device && image && !building && !usbBusy);
  el("agree").disabled = !canWrite;
  el("flash").disabled = !canWrite || !el("agree").checked;
  el("connect").disabled = !midiAvailable || usbBusy;
  setHistoryLocked(flashing);
  el("openSynth").disabled = flashing || building;
  el("openSettings").disabled = !campaignFile || flashing || building;
  // The dialog can be reopened while the transfer owns the USB port.
  const openFlash = el("openFlash");
  openFlash.disabled = !flashing && (!image || building || usbBusy);
  openFlash.setAttribute("aria-busy", String(flashing));
  openFlash.setAttribute("aria-label", flashing ? "Show flash progress" : "Flash firmware");
  const dismiss = el("flashDialog").querySelector("[data-close]");
  dismiss.setAttribute("aria-label", flashing ? "Minimize Flash" : "Close Flash");
  dismiss.querySelector("use").setAttribute("href", flashing ? "#m-minimize" : "#m-close");
  el("mapOptions").disabled = flashing || building;
  const buildButton = el("buildCampaign");
  buildButton.disabled = !building && (matchesImage() || checkingCache || !selectedMaps().length) || flashing;
  el("insertWad").disabled = el("choose").disabled = flashing;
  el("swapWad").disabled = flashing || !availableWads.has(alternateWad());
  buildButton.setAttribute("aria-busy", String(building));
  const action = building ? "Cancel build" : "Build firmware";
  buildButton.setAttribute("aria-label", action);
}

function cancelBuild() {
  selection++;
  checkingCache = false;
  building = false;
  worker?.terminate();
  worker = null;
}

function forgetImage() {
  cancelBuild();
  resetPreview();
  image = null;
  message("flashVersion");
  setCurrentBuild(null);
  el("agree").checked = false;
  resetFlashConsole();
  message("buildStatus");
  syncControls();
}

function resetSource() {
  if (flashing) return;
  sourceRequest++;
  stopMeasuring();
  el("drop").classList.remove("actions-open");
  forgetImage();
  clearSoundtrack();
  campaignFile = null;
  chapters = [];
  el("chapters").replaceChildren();
  el("mapOptions").hidden = true;
  syncControls();
  el("file").value = "";

}

function takeImage(buffer, campaign) {
  const data = new Uint8Array(buffer);
  const { sections } = gp5.inspect(data);
  const app = sections.find(([type]) => type === gp5.SECTIONS.app)?.[1];
  const dsp = sections.find(([type]) => type === gp5.SECTIONS.dsp)?.[1];
  if (sections.length !== 2 || !app || !dsp)
    throw Error("The image must contain both game and DSP sections.");
  if (app.length > 0x13f000 - 0x10000)
    throw Error("The app exceeds the GP-5 flash limit.");
  const meta = parseMeta(app);
  if (meta?.id !== "valedoom")
    throw Error("Choose a VALEDOOM firmware image.");
  if (meta.version === "1.1.5")
    throw Error("Version 1.1.5 has a startup fault. Rebuild from WAD.");
  if (image) resetPreview();
  previewReady = loadPreview(app, campaign.maps[0]);
  image = { sections, settings:settingsKey(campaign.options ?? buildOptions()) };
  el("agree").checked = false;
  resetFlashConsole();
  message("flashVersion", `VALEDOOM ${meta.version}  /  ${bytes(data.length)}`);
  const blob = new Blob([data], { type: "application/octet-stream" });
  message("buildStatus", "Firmware ready.");
  syncControls();
  return blob;
}

function showBuildError(err) {
  message("buildStatus", `Image unavailable. ${err.message || err}`, true);
}

function configureCampaign(file, found, savedBuild) {
  campaignFile = file;
  rememberWad(file.name);
  chapters = found;
  soundtrackReady = loadSoundtrack(file).catch(() => clearSoundtrack());
  el("drop").classList.toggle("sequel", file.name.toUpperCase() === "DOOM2.WAD");
  el("choose").setAttribute("aria-label", "WAD actions");
  el("drop").classList.add("loaded");
  const previousMaps = preference("maps-" + file.name.toUpperCase(), savedBuild?.options?.maps);
  for (const chapter of chapters) {
    const label = document.createElement("label");
    const input = document.createElement("input");
    input.type = "checkbox";
    input.checked = !Array.isArray(previousMaps) || chapter.maps.some(map => previousMaps.includes(map));
    label.dataset.tip = chapter.label;
    label.append(input, "E" + episode(chapter.maps[0]));
    el("chapters").append(label);
  }
  el("mapOptions").hidden = false;

  el("bootEntry").value = preference("bootEntry", savedBuild?.options?.bootEntry ?? defaultBootEntry);
  if (!el("bootEntry").value) el("bootEntry").value = defaultBootEntry;
  updateJukeboxOption(savedBuild?.options?.fullSoundtrack);
  music.restore(savedBuild?.options?.musicMode ?? (selectedRoms.length ? "compact" : "generaluser"));
}

async function selectFile(file, dropped = false, chaptersRead, savedBuild) {
  if (!file || flashing) return;
  const request = ++sourceRequest;
  const unchanged = await sameWad(campaignFile, file).catch(() => false);
  if (request !== sourceRequest || flashing) return;
  if (unchanged) {
    if (dropped) showDropFace();
    return;
  }
  resetSource();
  const mine = selection;
  try {
    const found = chaptersRead ?? await readChapters(file);
    if (mine !== selection) return;
    if (dropped) showDropFace();
    await romsReady;
    if (mine !== selection) return;
    configureCampaign(file, found, savedBuild);
    await checkCache();
  } catch (err) {
    if (mine === selection) {
      el("drop").classList.remove("loaded", "sequel");
      el("choose").removeAttribute("aria-label");
      showBuildError(err);
      clearSkin();
      if (mine === selection) showStandby();
    }
  }
}

function updateJukeboxOption(fallback = false) {
  const toggle = el("fullSoundtrack");
  const allSelected = chapters.length > 0 && !el("chapters").querySelector("input:not(:checked)");
  toggle.disabled = allSelected;
  toggle.checked = !allSelected && preference("fullSoundtrack", fallback);
}

function selectedMaps() {
  const inputs = el("chapters").querySelectorAll("input");
  return chapters.flatMap((chapter, i) => inputs[i].checked ? chapter.maps : []);
}

function buildOptions() {
  const musicMode = music.mode();
  const maps = selectedMaps();
  return {file:campaignFile, maps, startMap:maps[0],
    musicMode, bootEntry:el("bootEntry").value, fullSoundtrack:el("fullSoundtrack").checked,
    roms:musicMode === "compact" ? selectedRoms : []};
}

// Changing the next build's settings does not replace the running instance.
function settingsKey({maps, musicMode, fullSoundtrack, bootEntry = defaultBootEntry}) {
  return JSON.stringify([maps, musicMode, Boolean(fullSoundtrack), bootEntry]);
}
function matchesImage() {
  return image && (!campaignFile || image.settings === settingsKey(buildOptions()));
}

const total = el("budgetTotal");
const budget = total.closest(".flash-budget");
function showBudget(size) {
  const row = partitionMeter(size?.used ?? 0, size ? Number(total.dataset.dspUsed) : 0,
    Number(total.dataset.dspSize), size?.bin, size?.limit);
  row.querySelector("meter").id = "flashBudget";
  total.replaceChildren(row);
}
let measurement = 0;
let measureWorker, measureTimer;
function stopMeasuring() {
  measurement++;
  clearTimeout(measureTimer);
  measureWorker?.terminate();
  measureWorker = null;
  budget.setAttribute("aria-busy", "false");
  el("sizeHeading").textContent = "Firmware size";
}

async function measureSelection() {
  stopMeasuring();
  const options = buildOptions();
  const heading = el("sizeHeading");
  delete budget.dataset.tip;
  showBudget();
  if (!options.file || !options.startMap) return;

  const revision = measurement;
  budget.setAttribute("aria-busy", "true");
  heading.textContent = "Measuring…";
  const progress = total.querySelector(".history-values");
  progress.textContent = "0%";
  function display(size) {
    if (size.done < size.total) {
      progress.textContent = Math.floor(100 * size.done / size.total) + "%";
      return;
    }
    showBudget(size);
    stopMeasuring();
  }
  const {size, key, builderHash} = await lookupSize(options).catch(() => ({}));
  if (revision !== measurement) return;
  if (size?.bin != null && size.done === options.maps.length && size.done === size.total && size.limit > 0) {
    display(size);
    return;
  }
  measureTimer = setTimeout(() => {
    const active = measureWorker = new Worker(workerUrl("builder", "measure"));
    function failed(message) {
      stopMeasuring();
      budget.dataset.tip = message || "Could not measure this selection.";
      heading.textContent = "Size unavailable";
      progress.textContent = "—";
    }
    active.onerror = e => { if (measureWorker === active) failed(e.message); };
    active.onmessage = ({data}) => {
      if (measureWorker !== active) return;
      if (data.error) { failed(data.error); return; }
      const size = data.size;
      if (!size) return;
      display(size);
      if (size.done === size.total) {
        if (key && data.builderHash === builderHash)
          preferencesStore(store => store.put(size, key), "readwrite").catch(() => {});
      }
    };
    active.postMessage({...options, roms:null, measure:true});
  }, 200);
}
const resetDialog = el("resetAllDialog");
el("resetAll").onclick = () => {
  message("resetError");
  resetDialog.showModal();
};
resetDialog.oncancel = event => {
  if (el("confirmReset").disabled) event.preventDefault();
};
el("confirmReset").onclick = async () => {
  if (flashing || el("confirmReset").disabled) return;
  const buttons = resetDialog.querySelectorAll("button");
  for (const button of buttons) button.disabled = true;
  resetSource();
  try {
    await romsReady;
    await resetWorkbenchStorage();
    location.reload();
  } catch {
    message("resetError", "Could not finish clearing browser data. Try again.", true);
    for (const button of buttons) button.disabled = false;
  }
};
el("settings").addEventListener("panelopen", measureSelection);
el("settings").addEventListener("close", stopMeasuring);

async function restoreCached(build, mine) {
  const buffer = await build.blob.arrayBuffer();
  if (mine !== selection) return false;
  takeImage(buffer, build);
  setCurrentBuild(build);
  rememberBuild(build);
  return true;
}

async function restoreHistoryImage(build, keepSettings = false) {
  if (flashing) throw Error("Wait for the transfer to finish.");
  const mine = selection;
  const request = sourceRequest;
  // Older history entries have no cache key. Verify their engine before running
  // their packed assets in the current WebAssembly emulator.
  const [buffer, {sections: [engine]}] = await Promise.all([build.blob.arrayBuffer(), loadFirmware(["engine.dat"])]);
  const app = gp5.inspect(new Uint8Array(buffer)).sections.find(([type]) => type === gp5.SECTIONS.app)?.[1];
  if (!app || !engine.every((byte, i) => byte === app[i])) return false;
  const name = build.wad.toUpperCase();
  await romsReady;
  let file = availableWads.get(name) ?? await loadCachedWad(name).catch(() => null);
  if (file && build.wadHash && await hashFile(file) !== build.wadHash) file = null;
  const found = file && await readChapters(file);
  if (mine !== selection || request !== sourceRequest || flashing) throw Error("Selection changed. Choose the image again.");
  resetSource();
  const options = build.options;
  if (options && !keepSettings) {
    remember("maps-" + name, options.maps);
    remember("fullSoundtrack", options.fullSoundtrack);
    remember("bootEntry", options.bootEntry ?? defaultBootEntry);
    remember("musicEngine", options.musicMode === "compact" ? "sc55" : options.musicMode);
  }
  if (file) {
    configureCampaign(file, found, build);
    message("wadNotice");
  } else {
    el("drop").classList.add("loaded");
    el("drop").classList.toggle("sequel", name === "DOOM2.WAD");
    el("choose").setAttribute("aria-label", "WAD actions");
    message("wadNotice", "Insert the original " + name + " to edit this build.");
  }
  takeImage(buffer, build);
  setCurrentBuild(build);
  rememberBuild(build);
  rememberWad(build.wad);
}
onRestoreBuild(restoreHistoryImage);

onClearHistory(async () => {
  const name = el("drop").classList.contains("sequel") ? "DOOM2.WAD" : "DOOM.WAD";
  const request = ++sourceRequest;
  forgetImage();
  const mine = selection;
  if (campaignFile) {
    await loadSkin(campaignFile, () => selection === mine, transitionBackdrop);
  } else {
    const file = await loadCachedWad(name).catch(() => null);
    if (sourceRequest !== request || selection !== mine) return;
    if (file) return selectFile(file);
    el("drop").classList.remove("loaded", "sequel", "actions-open");
    el("choose").removeAttribute("aria-label");
    clearSkin();
  }
  if (selection === mine) showStandby();
});

async function checkCache(measure = true) {
  if (measure && el("settings").open) measureSelection();
  if (image) {
    syncControls();
    return;
  }
  forgetImage();
  const mine = selection;
  if (!campaignFile) return;
  if (selectedMaps().length) {
    checkingCache = true;
    syncControls();
    try {
      const {build} = await lookupBuild(buildOptions());
      if (mine !== selection) return;
      if (build && await restoreCached(build, mine)) return;
    } catch { /* An unreadable cache entry can still be rebuilt. */ }
    finally {
      if (mine === selection) {
        checkingCache = false;
        syncControls();
      }
    }
  }
  if (mine !== selection) return;
  await loadSkin(campaignFile, () => mine === selection, transitionBackdrop);
  if (mine === selection) showStandby();
}

el("chapters").onchange = () => {
  updateJukeboxOption();
  remember("maps-" + campaignFile.name.toUpperCase(), selectedMaps());
  checkCache();
};
const music = musicPicker("music", null, checkCache);
el("bootEntry").onchange = () => {
  remember("bootEntry", el("bootEntry").value);
  checkCache(false);
};
el("fullSoundtrack").onchange = () => {
  remember("fullSoundtrack", el("fullSoundtrack").checked);
  checkCache();
};
el("buildCampaign").onclick = async () => {
  if (building) {
    cancelBuild();
    syncControls();
    message("buildStatus", "Build canceled.");
    return;
  }
  await romsReady;
  if (matchesImage() || building || flashing || !campaignFile || !selectedMaps().length) return;
  if (music.mode() === "compact" && !selectedRoms.length) return showBuildError("Add the ROMs in Firmware → Synthesizer.");
  const options = buildOptions();
  cancelBuild();
  const mine = selection;
  const file = campaignFile;
  building = true;
  syncControls();
  try {
    const {cacheKey, build, builderHash, wadHash} = await lookupBuild(options).catch(() => ({}));
    if (mine !== selection) return;
    if (build) {
      try {
        if (await restoreCached(build, mine)) {
          building = false;
          syncControls();
        }
        return;
      }
      catch { /* Rebuild if the stored container cannot be read. */ }
    }
    if (mine !== selection) return;
    message("buildStatus", "Building firmware…");
    worker = new Worker(workerUrl("builder", builderHash ? "v=" + builderHash : ""));
    syncControls();
    const finish = () => {
      worker.terminate();
      worker = null;
      building = false;
      syncControls();
    };
    worker.onmessage = ({ data }) => {
      if (mine !== selection) return;
      if (data.error) {
        finish();
        showBuildError(data.error);
      } else if (data.image) {
        finish();
        try {
          const blob = takeImage(data.image, data.campaign);
          // A deployment between the cache lookup and the build invalidates the old key.
          const key = builderHash === data.builderHash ? cacheKey : undefined;
          saveBuild({cacheKey:key, wadHash, blob, wad:file.name, ...data.campaign,
            options:{maps:options.maps, startMap:options.startMap, musicMode:options.musicMode, fullSoundtrack:options.fullSoundtrack, bootEntry:options.bootEntry},
            music:options.musicMode === "fm" ? "FM" : options.musicMode === "generaluser" ? "GeneralUser GS" : "SC-55mkII – Pedal bank", created:Date.now()});
        }
        catch (err) { showBuildError(err); }
      } else if (data.status) {
        message("buildStatus", data.status);
      }
    };
    worker.onerror = (event) => {
      if (mine !== selection) return;
      finish();
      showBuildError(event.message || "Could not start the local builder.");
    };
    worker.postMessage(options);
  } catch (err) {
    if (mine === selection) {
      worker?.terminate();
      worker = null;
      building = false;
      syncControls();
      showBuildError(err);
    }
  }
};

el("insertWad").onclick = () => el("file").click();
el("choose").onclick = () => {
  if (el("drop").classList.contains("loaded")) {
    el("drop").classList.toggle("actions-open");
  } else el("file").click();
};
document.addEventListener("pointerdown", event => {
  if (!el("drop").contains(event.target)) el("drop").classList.remove("actions-open");
});
el("swapWad").onclick = async () => {
  if (flashing) return;
  const name = alternateWad();
  const request = ++sourceRequest;
  message("wadNotice");
  try {
    const file = availableWads.get(name) ?? await loadCachedWad(name);
    if (request !== sourceRequest || flashing) return;
    if (!file) {
      availableWads.delete(name);
      syncControls();
      message("wadNotice", "Insert " + name + " to enable Swap.");
      return;
    }
    await selectFile(file, true);
  } catch {
    if (request === sourceRequest) message("wadNotice", "Could not read " + name + ". Use Insert to choose the file.");
  }
};
async function importWads(files, dropped = false) {
  if (flashing || !files.length) return;
  const request = ++sourceRequest;
  message("wadNotice");
  const notices = [];
  const valid = [];
  const seen = new Set();
  for (const file of files) {
    const name = file.name.toUpperCase();
    try {
      if (seen.has(name)) throw Error("Duplicate filename.");
      const chapters = await readChapters(file);
      if (request !== sourceRequest || flashing) return;
      seen.add(name);
      availableWads.set(name, file);
      valid.push({name, file, chapters});
      try {
        if (!await cacheWad(file)) notices.push(name + " is available for this session only (unverified hash).");
      } catch { notices.push(name + " is available for this session only (cache unavailable)."); }
    } catch (error) { if (!dropped) notices.push(file.name + ": " + error.message); }
  }
  if (request !== sourceRequest || flashing) return;
  const chosen = valid.find(item => item.name === campaignFile?.name.toUpperCase())
    ?? valid.find(item => item.name === "DOOM.WAD") ?? valid[0];
  if (chosen) await selectFile(chosen.file, dropped, chosen.chapters);
  syncControls();
  message("wadNotice", notices.join(" "));
}

async function insertFiles(files) {
  if (flashing || !files.length) return;
  const wads = [], roms = [], images = [];
  const request = ++sourceRequest;
  for (const file of files) {
    if (/\.wad$/i.test(file.name)) wads.push(file);
    else if (/\.bin$/i.test(file.name)) {
      const header = await file.slice(0, 4).text();
      (header === "HTFW" ? images : roms).push(file);
    }
  }
  if (request !== sourceRequest || flashing) return;
  if (images.length > 1) throw Error("Insert one firmware image at a time.");
  if (roms.length) dropRoms(roms, true);
  if (wads.length) await importWads(wads);
  if (!images.length || flashing) return;
  const revision = sourceRequest;
  const blob = images[0];
  if (blob.size > 0x140000) throw Error("Firmware image exceeds the GP-5 capacity.");
  const [buffer, firmware, digest] = await Promise.all([blob.arrayBuffer(), loadFirmware(), hashFile(blob)]);
  const campaign = inspectCampaign(new Uint8Array(buffer), firmware);
  if (revision !== sourceRequest || flashing) return;
  const build = {...campaign, blob, created:Date.now(), cacheKey:"bin:" + digest};
  if (await restoreHistoryImage(build) === false) throw Error("This BIN needs a different engine. Rebuild from WAD.");
  await saveBuild(build);
}

el("file").onchange = event => {
  const files = Array.from(event.target.files);
  event.target.value = "";
  el("drop").classList.remove("actions-open");
  insertFiles(files).catch(error => message("wadNotice", error.message, true));
};
let fileDragDepth = 0;
function updateFileDrag(event) {
  if (!event.dataTransfer.types.includes("Files")) return;
  event.preventDefault();
  event.dataTransfer.dropEffect = flashing ? "none" : "copy";
  el("drop").classList.toggle("drag", !flashing && !el("synthDialog").open);
}

document.addEventListener("dragenter", event => {
  if (event.dataTransfer.types.includes("Files")) {
    fileDragDepth++;
    el("drop").classList.remove("actions-open");
  }
  updateFileDrag(event);
});
document.addEventListener("dragover", updateFileDrag);
document.addEventListener("dragleave", event => {
  if (!event.dataTransfer.types.includes("Files")) return;
  fileDragDepth = Math.max(0, fileDragDepth - 1);
  if (!fileDragDepth) el("drop").classList.remove("drag");
});
document.addEventListener("drop", event => {
  fileDragDepth = 0;
  el("drop").classList.remove("drag");
  if (!event.dataTransfer.types.includes("Files")) return;
  event.preventDefault();
  if (flashing) return;
  const wads = [], roms = [];
  for (const file of droppedFiles(event.dataTransfer)) {
    (/\.wad$/i.test(file.name) ? wads : roms).push(file);
  }
  if (roms.length && !building) dropRoms(roms, true);
  if (wads.length) importWads(wads, true);
});

async function setDevice(found, existingLink) {
  let version;
  const [name, mode] = found;
  let label = name ? `${name} – ${modeNames[mode] || mode}` : "Pedal not found";
  if (name && mode === gp5.MODE_OPEN) {
    label = "OPENGP5";
    try {
      const link = existingLink ?? await ports.open(name);
      try {
        const platform = await readPlatform(link);
        label += " " + platform.version;
        version = await readValedoomVersion(link, platform);
        label += " – VALEDOOM " + version;
      }
      finally { if (!existingLink) await link.close(); }
    } catch { /* Older builds may only identify the USB port. */ }
  }
  device = name ? {name, mode, version} : null;
  el("screen").toggleAttribute("data-connected", !!version);
  el("deviceState").textContent = label;
  if (device) setAction(el("connect"), "Disconnect pedal", "unplug", "Disconnect");
  else setAction(el("connect"), "Connect pedal", "plug", "Connect");
  return version;
}

async function disconnectPedal() {
  connecting = true;
  syncControls();
  await heartbeat;
  el("statsResetDialog").close("cancel");
  el("statsDialog").close();
  el("agree").checked = false;
  device = null;
  syncControls();
  try {
    await ports?.disconnect?.();
  } finally {
    ports = null;
    await setDevice([null, null]);
    el("deviceState").textContent = "Disconnected";
    message("midiHelp", "Select Connect in the Pedal menu and allow MIDI access.");
    connecting = false;
    syncControls();
  }
}

// Only probe an idle matching pedal, and
// let transfers drain the pending read before taking ownership of the port.
async function keepAlive(name) {
  const link = await ports.open(name);
  try {
    await command(link, 0x11, [0x80, 0x56, 1], 500);
  } finally {
    await link.close();
  }
}
setInterval(async () => {
  const current = device;
  if (!current || !ports || connecting || flashing || statsPanel.active) return;
  const names = await ports.names().catch(() => []);
  if (device !== current || connecting || flashing) return;
  if (!names.includes(current.name)) return disconnectPedal();
  if (heartbeat || statsPanel.active || current.version !== el("engineVersion").textContent.trim()) return;
  heartbeat = keepAlive(current.name).then(() => true, () => false);
  const ok = await heartbeat;
  heartbeat = null;
  if (!ok && device === current && !connecting && !flashing && !statsPanel.active) await disconnectPedal();
}, 1000);

// Keep the newest output visible until the user scrolls up to read older lines.
const flashLog = el("log");
let followLog = true;
flashLog.addEventListener("scroll", () => {
  if (flashLog.clientHeight)
    followLog = flashLog.scrollHeight - flashLog.scrollTop - flashLog.clientHeight <= 2;
});
const logResize = new ResizeObserver(() => {
  if (followLog) flashLog.scrollTop = flashLog.scrollHeight;
});
logResize.observe(flashLog);
logResize.observe(flashLog.firstElementChild);

function resetFlashConsole(label = "Transfer idle") {
  followLog = true;
  el("logDetails").replaceChildren();
  el("midiHelp").hidden = false;
  message("flashStatus");
  el("progress").value = 0;
  el("progressText").textContent = label;
}

function addLog(line) {
  const entry = document.createElement("p");
  entry.textContent = line;
  el("logDetails").append(entry);
}

el("connect").onclick = async () => {
  if (el("connect").disabled) return;
  if (device) return disconnectPedal();
  connecting = true;
  resetFlashConsole();
  message("midiHelp", "Looking for the GP-5…");
  el("agree").checked = false;
  el("deviceState").textContent = "Looking for pedal…";
  device = null;
  syncControls();
  try {
    ports ??= await webMidiPorts();
    await setDevice(await gp5.status(ports));
    message("midiHelp", device
      ? `${el("deviceState").textContent}\nReview the image and confirm below.`
      : "Pedal not found. Check the power and USB cable, then try again.", !device);
  } catch (err) {
    ports = null;
    await setDevice([null, null]);
    message("midiHelp", err.name === "NotAllowedError" || err.name === "SecurityError"
      ? "Allow MIDI SysEx in site settings and reconnect."
      : `Connection failed. ${err.message || err}`, true);
  } finally {
    connecting = false;
    syncControls();
  }
};
el("agree").onchange = syncControls;

window.addEventListener("beforeunload", (event) => {
  if (flashing || statsPanel.writing) { event.preventDefault(); event.returnValue = ""; }
});

el("flash").onclick = async () => {
  if (el("flash").disabled || !image || !device || !ports || flashing) return;
  const target = device;
  const {sections} = image;
  flashing = true;
  el("agree").checked = false;
  syncControls();
  resetFlashConsole("Checking connection…");
  el("midiHelp").hidden = true;
  addLog(`${target.name} – ${modeNames[target.mode] || target.mode}`);
  let wake;
  let started = false;
  try {
    await heartbeat;
    const current = await gp5.status(ports);
    if (current[0] !== target.name || current[1] !== target.mode) {
      await setDevice(current);
      throw Error("Connection changed. Check the pedal and confirm again.");
    }
    try { wake = await navigator.wakeLock?.request("screen"); } catch { /* Optional on desktop. */ }
    const before = new Map();
    let packets = 0;
    for (const [type, data] of sections) {
      before.set(gp5.NAMES[type], packets);
      packets += Math.ceil((data.length + 2) / gp5.CHUNK);
    }
    started = true;
    el("progressText").textContent = "Starting bootloader…";
    const mode = await gp5.flash(ports, sections, addLog, (name, done, count) => {
      el("progress").value = (before.get(name) + done) / packets;
      const label = `Writing ${name.toUpperCase()} – ${Math.floor(done / count * 100)}%`;
      if (el("progressText").textContent !== label) el("progressText").textContent = label;
    });
    el("progress").value = 1;
    el("progressText").textContent = "Transfer complete";
    if (mode === gp5.MODE_OPEN) {
      message("flashStatus", "Firmware written. GP-5 restarted and responded as OpenGP5.");
    } else {
      message("flashStatus", `Image transferred. Game startup unconfirmed (${modeNames[mode] || "no USB response"}).`, true);
    }
  } catch (err) {
    message("flashStatus", (started ? "Write unconfirmed.\n" : "") + (err.message || String(err)), true);
    el("progressText").textContent = "Flash stopped";
    if (!el("flashDialog").open) el("flashDialog").showModal();
  } finally {
    try { await wake?.release(); } catch { /* Browser may release the lock on its own. */ }
    if (started) {
      try { await setDevice(await gp5.status(ports)); }
      catch { await setDevice([null, null]); }
    }
    flashing = false;
    syncControls();
  }
};

if (!midiAvailable) {
  el("deviceState").textContent = "USB MIDI unavailable";
  message("midiHelp", window.isSecureContext
    ? "Use desktop Chrome or Edge for USB MIDI. Downloads work here."
    : "Open via HTTPS or localhost for USB MIDI. Downloads work here.", true);
}
syncControls();

async function restoreWorkbench() {
  const [names, build] = await Promise.all([
    cachedWadNames().catch(() => []), latestBuild().catch(() => null)
  ]);
  for (const name of names) if (!availableWads.has(name)) availableWads.set(name, null);
  syncControls();
  if (sourceRequest || selection) return;

  let last;
  try { last = localStorage.getItem(activeWadKey); } catch { /* Storage is optional in private browsing. */ }
  const buildWad = build?.wad.toUpperCase();
  const name = names.includes(last) ? last : names.includes(buildWad) ? buildWad : names[0];
  const file = name && await loadCachedWad(name).catch(() => null);
  if (sourceRequest || selection) return;
  if (build && (!file || name === buildWad) && await restoreHistoryImage(build, true) !== false) return;
  if (file) await selectFile(file, false, undefined, name === buildWad ? build : null);

}

function animateStatusChanges() {
  for (const label of document.querySelectorAll(".menu-caption [role=status]")) {
    let previous = label.textContent, shake;
    new MutationObserver(() => {
      if (previous === label.textContent) return;
      previous = label.textContent;
      shake?.cancel();
      if (!previous || matchMedia("(prefers-reduced-motion: reduce)").matches) return;
      // Independent translate preserves the caption's vertical centering transform.
      shake = label.animate({
        translate:["0 0", "-2px 1px", "2px -1px", "-2px 0", "1px 1px", "-1px 0", "0 0"]
      }, {duration:180});
    }).observe(label, {childList:true, characterData:true, subtree:true});
  }
}

async function revealWorkbench() {
  // A cached build can start the emulator and track index during restoration.
  // Wait for both before revealing the disk and pedal together.
  const artwork = new Image();
  artwork.src = asset("assets/images/doom.jpg");
  await Promise.allSettled([
    artwork.decode(), ...Array.from(document.fonts, font => font.load()),
    preparePreview(), historyReady, romsReady, restoreWorkbench()
  ]);
  await Promise.allSettled([document.fonts.ready, previewReady, soundtrackReady]);
  // Let the enclosure ResizeObserver settle before starting the entrance animation.
  await new Promise(resolve => requestAnimationFrame(() => requestAnimationFrame(resolve)));
  el("drop").removeAttribute("aria-busy");
  document.documentElement.classList.replace("booting", "ready");
  enablePanelLinks();
  animateStatusChanges();
  powerOnDisplay();
  scheduleDiskIntro();
}
revealWorkbench();
