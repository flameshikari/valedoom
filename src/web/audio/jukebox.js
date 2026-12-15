import {workerUrl} from "../runtime.js";
import {musicPicker, preference, remember} from "../ui/preferences.js";
import {trackTitle} from "../builder/campaign.js";
import {romsReady, selectedRoms} from "./synthesizers.js";
import {trackCacheKey, cachedTrack, saveTrack} from "../builder/history.js";
const el = id => document.getElementById(id);
const list = el("trackList"), audio = el("trackAudio"), state = el("trackState");
const synth = musicPicker("player", "playerSynth", changeVoice);
let wad, genmidi, tracks = [], worker, source, busy;
let playRequest = 0;
romsReady.then(() => synth.restore(selectedRoms.length ? "compact" : "generaluser"));
const autoNext = el("autoNext");
autoNext.setAttribute("aria-pressed", String(preference("autoNext", true)));
autoNext.onclick = () => {
  const enabled = autoNext.getAttribute("aria-pressed") !== "true";
  autoNext.setAttribute("aria-pressed", String(enabled));
  remember("autoNext", enabled);
};
audio.volume = Math.max(0, Math.min(1, preference("playerVolume", 1)));
audio.muted = preference("playerMuted", false);
const seek = el("trackSeek"), renderBar = el("trackRender"), time = el("trackTime");
const download = el("downloadTrack");
const volume = el("trackVolume"), mute = el("trackMute"), transport = el("listen");

let remaining = preference("remainingTime", false);
time.onclick = () => {
  remaining = !remaining;
  remember("remainingTime", remaining);
  updateTransport();
};

function formatTime(seconds) {
  const whole = Math.floor(seconds || 0);
  return Math.floor(whole / 60) + ":" + String(whole % 60).padStart(2, "0");
}

function updateTransport() {
  const duration = Number.isFinite(audio.duration) && source ? audio.duration : 0;
  transport.disabled = download.disabled = Boolean(busy);
  const paused = audio.paused;
  transport.setAttribute("aria-busy", String(Boolean(busy)));
  transport.setAttribute("aria-label", busy ? "Rendering track" : paused ? "Play track" : "Pause track");
  transport.querySelector("use").setAttribute("href", paused ? "#m-play" : "#m-pause");
  renderBar.hidden = !busy;
  seek.hidden = Boolean(busy);
  seek.disabled = !duration;
  seek.max = duration || 1;
  seek.value = duration ? audio.currentTime : 0;
  seek.style.setProperty("--filled", (duration ? audio.currentTime / duration * 100 : 0) + "%");
  time.disabled = Boolean(busy);
  time.setAttribute("aria-label", remaining ? "Show elapsed time" : "Show remaining time");
  const elapsed = duration ? audio.currentTime : 0;
  if (!busy) time.textContent = remaining ? "−" + formatTime(Math.ceil(Math.max(0, duration - elapsed))) : formatTime(elapsed);
  el("trackDuration").textContent = formatTime(duration);
}

function showError(message) {
  state.textContent = message;
  state.hidden = !message;
}
function stop() {
  playRequest++;
  audio.pause();
  audio.removeAttribute("src");
  audio.load();
  if (source) URL.revokeObjectURL(source);
  source = null;
  if (busy) {worker?.terminate(); worker = null;}
  busy = false;
  showError("");
  updateTransport();
}
export function clearSoundtrack() {
  stop();
  worker?.terminate(); worker = null;
  wad = genmidi = null; tracks = [];
  list.replaceChildren(); el("jukebox").hidden = true; el("openMusic").disabled = true;
}
export async function loadSoundtrack(file) {
  wad = file;
  genmidi = null;
  const header = new DataView(await file.slice(0,12).arrayBuffer());
  const n = header.getUint32(4,true), offset = header.getUint32(8,true);
  const bytes = await file.slice(offset,offset+n*16).arrayBuffer();
  if (wad !== file) return;
  const dir = new DataView(bytes), names = new Map(), decoder = new TextDecoder();
  for (let i=0; i<bytes.byteLength; i+=16) {
    const name=decoder.decode(new Uint8Array(bytes,i+8,8)).replace(/\0.*$/,"");
    const start=dir.getUint32(i,true), size=dir.getUint32(i+4,true);
    if (!size || start + size > file.size) continue;
    if (name === "GENMIDI") genmidi = file.slice(start,start+size);
    if (name.startsWith("D_")) names.set(name, file.slice(start,start+size));
  }
  const found = await Promise.all([...names].map(async ([name,blob]) => {
    const magic=decoder.decode(await blob.slice(0,4).arrayBuffer());
    return magic==="MThd" || magic==="MUS\x1a" ? {name,blob} : null;
  }));
  if (wad !== file) return;
  tracks=found.filter(Boolean).map(track => ({...track, title:trackTitle(track.name)}));
  tracks.sort((a,b) => a.title.localeCompare(b.title, "en", {numeric:true}));
  const styled = CSS.supports("appearance: base-select");
  list.replaceChildren(...tracks.map(({title}, i) => {
    const number = String(i + 1);
    const option = new Option(styled ? title : number.padStart(2, " ") + "  " + title, String(i));
    option.dataset.number = number;
    return option;
  }));
  if ("HTMLSelectedContentElement" in window) {
    const button = document.createElement("button");
    button.type = "button";
    button.append(document.createElement("selectedcontent"));
    list.prepend(button);
  }
  const savedTrack = preference("track-" + file.name.toUpperCase(), null);
  list.selectedIndex = Math.max(0, tracks.findIndex(track => track.name === savedTrack));
  el("jukebox").hidden=!tracks.length; el("openMusic").disabled=!tracks.length;
}
function saveWav() {
  const link = document.createElement("a");
  link.href = source;
  const title = tracks[list.selectedIndex].title.replace(/[\\/:*?"<>|]/g, "");
  link.download = title + " (" + synth.mode() + ").wav";
  link.click();
}

async function prepareTrack(action = "play") {
  stop();
  const request = playRequest;
  const track = tracks[list.selectedIndex];
  if (!track) return;
  remember("track-" + wad.name.toUpperCase(), track.name);
  await romsReady;
  if (request !== playRequest) return;
  const mode = synth.mode();
  if (mode === "fm" && !genmidi) return showError("This WAD has no GENMIDI instruments.");
  const files = mode === "fm" ? [genmidi] : mode === "generaluser" ? [] : selectedRoms;
  if (mode !== "generaluser" && !files.length) return showError("Add the ROMs in Firmware → Synthesizer.");
  busy = action;
  renderBar.removeAttribute("value");
  time.textContent = "0%";
  updateTransport();
  async function listen(wav) {
    busy = false;
    source = URL.createObjectURL(wav);
    audio.src = source;
    updateTransport();
    if (action === "download") return saveWav();
    try { await audio.play(); }
    catch { if (request === playRequest) updateTransport(); }
  }
  const key = await trackCacheKey(track.blob, mode, files).catch(() => null);
  const wav = key && await cachedTrack(key).catch(() => null);
  if (request !== playRequest) return;
  if (wav) return listen(wav);

  const active = worker ||= new Worker(workerUrl("jukebox"));
  active.onmessage = ({data}) => {
    if (request !== playRequest) return;
    if (data.progress !== undefined) {
      renderBar.value = data.progress;
      time.textContent = data.progress + "%";
      return;
    }
    if (data.error) { busy = false; updateTransport(); showError(data.error); return; }
    if (key) saveTrack(key, data.wav).catch(() => {});
    listen(data.wav);
  };
  active.onerror = event => {
    if (request === playRequest) { stop(); showError(event.message); }
  };
  active.postMessage({track:track.blob, synth:mode, files});
}
function changeVoice() {
  const resume = busy === "play" || !audio.paused;
  stop();
  worker?.terminate();
  worker = null;
  if (resume) prepareTrack();
}
download.onclick = () => source ? saveWav() : prepareTrack("download");
list.onchange = () => prepareTrack();
transport.onclick = async () => {
  if (!source) return prepareTrack();
  if (!audio.paused) return audio.pause();
  try { await audio.play(); }
  catch { showError("Could not play this track."); }
};
seek.oninput = () => {
  if (!seek.disabled) audio.currentTime = Number(seek.value);
  updateTransport();
};
volume.oninput = () => {
  audio.volume = Number(volume.value) / 100;
  remember("playerVolume", audio.volume);
  remember("playerMuted", false);
  audio.muted = false;
};
mute.onclick = () => { audio.muted = !audio.muted; remember("playerMuted", audio.muted); };
function updateVolume() {
  volume.value = audio.muted ? 0 : Math.round(audio.volume * 100);
  volume.style.setProperty("--filled", volume.value + "%");
  mute.setAttribute("aria-label", audio.muted ? "Unmute" : "Mute");
  mute.querySelector("use").setAttribute("href", audio.muted || !audio.volume ? "#m-mute" : "#m-sound");
}
updateTransport();
audio.onvolumechange = updateVolume;
updateVolume();
for (const event of ["play", "pause", "durationchange", "timeupdate", "ended"]) {
  audio.addEventListener(event, updateTransport);
}
audio.onended=()=>{if(autoNext.getAttribute("aria-pressed") === "true" && list.selectedIndex+1<tracks.length){list.selectedIndex++;prepareTrack();}};
