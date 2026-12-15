import {asset} from "../runtime.js";
import {preference, remember} from "../ui/preferences.js";
import {mapTitle} from "../builder/campaign.js";
import {screenCapture} from "./capture.js";
import {createMic, inputMode} from "./tuner.js";
// Inputs are the GuitarNote values consumed by the firmware on each 10 ms tick.
const keys = new Map(Object.entries({
  Space: 1, KeyQ: 2, KeyE: 3, KeyW: 4, KeyS: 5, KeyA: 6, KeyD: 7, KeyF: 8,
}));
const arrows = {ArrowUp:"KeyW", ArrowLeft:"KeyA", ArrowDown:"KeyS", ArrowRight:"KeyD"};
const menuSteps = new Map([["KeyW", -1], ["KeyA", -1], ["KeyS", 1], ["KeyD", 1]]);
const screen = document.querySelector("#screen");
const para = document.querySelector("#paraDial");
const foot = document.querySelector("#pedalFoot");
const volumeDial = document.querySelector("#volumeDial");
let volume = Math.max(0, Math.min(100, preference("emulatorVolume", 100)));
volumeDial.setAttribute("aria-valuenow", volume);
volumeDial.style.setProperty("--angle", (volume * 2.7 - 135) + "deg");
const ctx = screen.getContext("2d");
const status = document.querySelector("#previewState");
const standby = document.querySelector("#standby");
const pixels = ctx?.createImageData(160, 80);
const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)");
let game, level, version = 0, animation = 0, idleMenu, previous = 0, elapsed = 0;
const held = new Map();
const modifiers = new Set();
const vanillaKeys = new Map(Object.entries({
  ControlLeft:1, ControlRight:1, ArrowLeft:2, ArrowRight:3, ArrowUp:4, ArrowDown:5,
  Comma:6, Period:7, Space:8,
}));
let vanilla;
function keyboardLayout(name) {
  vanilla = name === "vanilla";
  document.getElementById("modernKeys").hidden = vanilla;
  document.getElementById("vanillaKeys").hidden = !vanilla;
  for (const button of document.querySelectorAll("[data-layout]")) {
    button.setAttribute("aria-pressed", String(button.dataset.layout === name));
    button.onclick = () => {
      keyboardLayout(button.dataset.layout);
      remember("keyboardLayout", button.dataset.layout);
    };
  }
  held.clear();
  modifiers.clear();
  attacks.length = 0;
  game?.preview_action(0);
}

const heldNotes = new Map();
const detuneKeys = new Set();
const micButton = document.querySelector("#tunerMic");
const musicButton = document.querySelector("#openMusic");
const mic = createMic(micButton, status);
let micMode = "";
let noteOctave = 4, paraOwner;
const attacks = [];
keyboardLayout(preference("keyboardLayout", "modern"));

const pedalLed = document.querySelector("#pedal-led");
let audio, gain;
const capture = screenCapture(screen, () => { start(); return gain; }, status);

function enableAudio() {
  try {
    if (!audio) {
      audio = new AudioContext();
      gain = audio.createGain();
      gain.connect(audio.destination);
    }
    gain.gain.value = volume / 100;
    if (audio.state !== "running") {
      audio.resume().catch(() => {});
    }
  } catch {
    status.textContent = "Audio unavailable";
  }
}

function showMic(mode = inputMode(game)) {
  if (mode === micMode) return;
  if (micMode) {
    mic.stop();
    detuneKeys.clear();
    heldNotes.clear();
    game?.preview_pitch(0);
  }
  micMode = mode;
  micButton.hidden = !mode;
  musicButton.hidden = Boolean(mode);
  if (mode) micButton.setAttribute("aria-label", mode + " microphone");
  status.textContent = mode ? mode + " – Keyboard" : mapTitle(level) + " – Playing";
}

micButton.onclick = event => {
  if (mic.active) { mic.stop(); return; }
  if (!event.isTrusted || document.hidden || !micMode || micMode !== inputMode(game)) return;
  detuneKeys.clear();
  heldNotes.clear();
  game.preview_pitch(0);
  if (animation) enableAudio();
  else start();
  mic.start(game, audio);
};

let nextSound = 0;
const scheduled = new Set();

function queueSound() {
  if (audio?.state !== "running") return;
  const length = 512;
  nextSound = Math.max(nextSound, audio.currentTime);
  while (nextSound < audio.currentTime + 0.075) {
    const pcm = new Int16Array(game.memory.buffer, game.sound_chunk(length, 1), length * 4);
    const buffer = audio.createBuffer(1, pcm.length, 48000);
    const output = buffer.getChannelData(0);
    for (let i = 0; i < pcm.length; i++) output[i] = pcm[i] / 32768;
    const source = audio.createBufferSource();
    source.buffer = buffer;
    source.connect(gain);
    source.onended = () => { source.disconnect(); scheduled.delete(source); };
    scheduled.add(source);
    source.start(nextSound);
    nextSound += buffer.duration;
  }
}

const records = [
  {owner: 0x56444331, key: "controls-VDC1"},
  {owner: 0x56445331, key: "stats-VDS1"},
  {owner: 0x56445031, key: "progress-VDP1"},
  {owner: 0x56445032, key: "progress-VDP2"},
  {owner: 0x56444631, key: "settings-VDF1"},
];

function restoreRecords() {
  for (const {owner, key} of records) {
    const bytes = preference(key, null);
    if (!Array.isArray(bytes) || !bytes.length || bytes.length > 1024 ||
        !bytes.every(n => Number.isInteger(n) && n >= 0 && n <= 255)) continue;
    const ptr = game.store_restore(owner, bytes.length);
    if (ptr) new Uint8Array(game.memory.buffer, ptr, bytes.length).set(bytes);
  }
}

function saveRecords() {
  if (!game) return;
  for (const {owner, key} of records) {
    const size = game.store_take(owner);
    if (size) remember(key, Array.from(new Uint8Array(game.memory.buffer, game.store_ptr(owner), size)));
  }
}

// GP-5 packs red in the low byte, with 0–32 per channel.
function ringTint(rgb, tuning) {
  if (!tuning) return rgb > 0 && rgb <= 32 ? "red" : "";
  if (rgb >> 16) return "listening";
  if (!(rgb & 255)) return "green";
  return rgb >> 8 ? "yellow" : "red";
}

function paint() {
  const src = new DataView(game.memory.buffer, game.frame(reducedMotion.matches, screen.hasAttribute("data-connected")), 160 * 80 * 2);
  const tuning = game.tuner_active();
  pedalLed.style.setProperty("--ring-level", tuning ? 1 : game.led_brightness() / 100);
  const tint = ringTint(game.ring_rgb(), tuning);
  if (pedalLed.dataset.tint !== tint) pedalLed.dataset.tint = tint;
  for (let i = 0; i < 160 * 80; i++) {
    const color = src.getUint16(i * 2); // Panel wire order: big-endian BGR565.
    pixels.data[i*4] = (color & 31) * 255 / 31;
    pixels.data[i*4+1] = ((color >> 5) & 63) * 255 / 63;
    pixels.data[i*4+2] = (color >> 11) * 255 / 31;
    pixels.data[i*4+3] = 255;
  }
  ctx.putImageData(pixels, 0, 0);
  capture.frame();
  saveRecords();
}

function loop(now) {
  mic.listen(now);
  if (game.input_meter() && heldNotes.size && !mic.active) playNoteKey(Array.from(heldNotes.values()).at(-1));
  elapsed += Math.min(now - previous, 80);
  previous = now;
  while (elapsed >= 10) {
    let attack = attacks.shift();
    let buttons = vanilla ? 1 << 16 : 0;
    if (modifiers.has("ShiftLeft") || modifiers.has("ShiftRight")) buttons |= 1 << 17;
    const strafe = modifiers.has("AltLeft") || modifiers.has("AltRight");
    if (strafe && (attack === 2 || attack === 3)) attack += 4;
    for (const note of held.values())
      buttons |= 1 << (strafe && (note === 2 || note === 3) ? note + 4 : note);
    game.tick(attack ?? 0, attack !== undefined, buttons);
    elapsed -= 10;
  }
  const name = new Uint8Array(game.memory.buffer, game.active_map_name(), 6);
  const current = String.fromCharCode(...name.subarray(0, name.indexOf(0)));
  if (current !== level) {
    level = current;
    status.textContent = mapTitle(level) + " – Playing";
  }
  showMic();
  queueSound();
  paint();
  animation = requestAnimationFrame(loop);
}

function pause() {
  showMic("");
  clearInterval(idleMenu);
  pedalLed.style.removeProperty("--ring-level");
  delete pedalLed.dataset.tint;
  releaseFoot();
  releasePara();
  game?.preview_pitch(0);
  game?.preview_checkpoint();
  saveRecords();
  heldNotes.clear();
  for (const source of scheduled) {
    source.stop();
    source.disconnect();
  }
  scheduled.clear();
  nextSound = 0;
  cancelAnimationFrame(animation);
  animation = 0;
  held.clear();
  modifiers.clear();
  attacks.length = 0;
  if (game) status.textContent = mapTitle(level) + " – Paused";
}

function start() {
  if (!game) return;
  if (animation) {
    if (audio?.state === "suspended") enableAudio();
    return;
  }
  clearInterval(idleMenu);
  enableAudio();
  elapsed = 0;
  previous = performance.now();
  animation = requestAnimationFrame(loop);
  if (!micMode) status.textContent = mapTitle(level) + " – Playing";
}

const wipe = document.querySelector("#lcdWipe");
const wipeContext = wipe.getContext("2d");
let wipeFrame = 0;
let leavingStandby = false;

function finishWipe() {
  cancelAnimationFrame(wipeFrame);
  if (!wipe.hidden) wipe.hidden = true;
  if (leavingStandby) {
    standby.hidden = true;
    standby.style.removeProperty("clip-path");
    leavingStandby = false;
  }
}

// Reveal the new LCD frame in staggered four-pixel columns.
function wipeDisplay(background, enterGame = false) {
  finishWipe();
  leavingStandby = enterGame && !standby.hidden;
  if (!wipeContext || reducedMotion.matches || document.documentElement.classList.contains("booting")) {
    finishWipe();
    return;
  }
  if (background) background.after(wipe);
  else standby.after(wipe);
  wipe.hidden = leavingStandby;
  wipeContext.fillStyle = background ? getComputedStyle(standby.parentElement).backgroundColor : "#100e0d";
  wipeContext.fillRect(0, 0, wipe.width, wipe.height);
  if (background) {
    wipeContext.globalAlpha = Number(getComputedStyle(background).opacity);
    wipeContext.drawImage(background, 0, 0);
    wipeContext.globalAlpha = 1;
  } else if (standby.hidden) wipeContext.drawImage(screen, 0, 0);
  revealWipe(180);
}

function revealWipe(duration) {
  const start = performance.now();
  function reveal(now) {
    const progress = (now - start) / duration;
    if (progress >= 1) {
      finishWipe();
      return;
    }
    const edge = [];
    for (let x = 0; x < wipe.width; x += 4) {
      const delay = ((x / 4 * 13) % 17) / 64;
      const rows = Math.max(0, Math.floor((progress - delay) * 28));
      if (leavingStandby) {
        const y = Math.min(100, rows * 4 / wipe.height * 100);
        edge.push(`${x/wipe.width*100}% ${y}%`, `${(x+4)/wipe.width*100}% ${y}%`);
      } else {
        wipeContext.clearRect(x, 0, 4, rows * 4);
      }
    }
    if (leavingStandby) standby.style.clipPath = `polygon(${edge.join(",")},100% 100%,0 100%)`;
    wipeFrame = requestAnimationFrame(reveal);
  }
  wipeFrame = requestAnimationFrame(reveal);
}

export function resetPreview() {
  version++;
  pause();
  game = null;
  volumeDial.disabled = para.disabled = foot.disabled = true;
  capture.enable(false);
  status.textContent = "Standby";
}

export function transitionBackdrop(background) {
  if (!standby.hidden && !leavingStandby) wipeDisplay(background);
}

export function showStandby() {
  if (!standby.hidden && !leavingStandby) return;
  finishWipe();
  if (standby.hidden) wipeDisplay();
  ctx?.clearRect(0, 0, 160, 80);
  standby.hidden = false;
}

let previewModule;
export function preparePreview() {
  previewModule ??= fetch(asset("preview.wasm")).then(async response => {
    if (!response.ok || !ctx) throw Error("Preview unavailable");
    return WebAssembly.compile(await response.arrayBuffer());
  }).catch(error => {
    previewModule = undefined;
    throw error;
  });
  return previewModule;
}

export async function loadPreview(app, map) {
  const current = version;
  try {
    const instance = await WebAssembly.instantiate(await preparePreview());
    if (current !== version) return;
    game = instance.exports;
    new Uint8Array(game.memory.buffer, 0x10000, app.length).set(app);
    restoreRecords();
    game.fw_init();
    wipeDisplay(undefined, true);
    paint();
    // Let the startup menu and footswitch breathe before the first input.
    // Keep audio and the game loop stopped until the first input.
    clearInterval(idleMenu);
    idleMenu = setInterval(() => {
      for (let i = 0; i < 8; i++) game.tick(0, 0);
      paint();
    }, 80);
    level = map;
    status.textContent = mapTitle(level) + " – Ready";
    showMic();
    volumeDial.disabled = para.disabled = foot.disabled = false;
    capture.enable(true);
  } catch {
    if (current === version) {
      resetPreview();
      showStandby();
      status.textContent = "Preview unavailable";
    }
  }
}

function menuBack() {
  start();
  held.clear();
  modifiers.clear();
  attacks.length = 0;
  game.preview_back();
  showMic();
  screen.focus({preventScroll:true});
}
function press(id, note) {
  if (!game || held.has(id)) return;
  start();
  held.set(id, note);
  attacks.push(note);
}
const noteKeys = new Map(["KeyZ","KeyS","KeyX","KeyD","KeyC","KeyV","KeyG","KeyB","KeyH","KeyN","KeyJ","KeyM"]
  .map((code, semitone) => [code, semitone]));

function playNoteKey(note, fresh = false) {
  if (!note) { game?.preview_pitch(0); return; }
  const {key, level} = note;
  const bend = (Number(detuneKeys.has("ArrowRight")) - Number(detuneKeys.has("ArrowLeft"))) / 4;
  game.preview_pitch(key, Math.round(16*440*2**((key + bend - 69)/12)), level, !fresh);
}
const dialKeys = new Map([
  ["BracketLeft", [para, -1]], ["BracketRight", [para, 1]],
  ["Minus", [volumeDial, -1]], ["Equal", [volumeDial, 1]],
  ["NumpadSubtract", [volumeDial, -1]], ["NumpadAdd", [volumeDial, 1]],
]);

let paraPressedAt, paraReturn;
function pressPara(owner) {
  if (!game || para.disabled || paraOwner != null) return;
  paraOwner = owner;
  clearTimeout(paraReturn);
  paraPressedAt = performance.now();
  para.classList.add("pressed");
  start();
  game.fw_para_down();
  showMic();
}

function releasePara() {
  if (paraOwner == null) return;
  game?.fw_para_up();
  paraOwner = null;
  // Let a quick tap finish the downstroke without extending the game input.
  const remaining = 70 - (performance.now() - paraPressedAt);
  if (remaining > 0) paraReturn = setTimeout(() => para.classList.remove("pressed"), remaining);
  else para.classList.remove("pressed");
}

function editing(target) {
  return target instanceof Element &&
    (target.isContentEditable || target.closest("input, textarea, select, dialog[open]"));
}

document.addEventListener("keydown", event => {
  if (!game || event.defaultPrevented || event.isComposing || event.metaKey ||
      editing(event.target) || document.querySelector("dialog:modal")) return;
  const inMenu = game.preview_in_menu();
  if (!inMenu && (vanilla || !event.ctrlKey)) {
    const code = event.code;
    const note = vanilla ? vanillaKeys.get(code) : keys.get(arrows[code] ?? code);
    if (note) {
      event.preventDefault();
      if (!event.repeat) press(code, note);
      return;
    }
    if (/^(Shift|Alt)(Left|Right)$/.test(code)) {
      event.preventDefault();
      modifiers.add(code);
      return;
    }
    const mapKey = vanilla ? "Tab" : "KeyM";
    if (code === mapKey || /^Digit[1-9]$/.test(code)) {
      event.preventDefault();
      if (!event.repeat) {
        start();
        game.preview_action(code === mapKey ? 10 : Number(code.at(-1)));
      }
      return;
    }
  }
  if (event.ctrlKey || event.altKey) return;
  if ((vanilla ? event.code === "Escape" && !guide.open : event.code === "Tab") || event.code === "Backspace") {
    if (event.shiftKey) return;
    event.preventDefault();
    if (!event.repeat) menuBack();
    return;
  }
  if (event.code === "Enter" && event.target.closest?.("button, a[href], summary")) return;
  if (inMenu && (event.code === "Space" || (vanilla && event.code === "Enter"))) {
    event.preventDefault();
    if (!event.repeat) {
      screen.focus({preventScroll:true});
      start();
      game.preview_confirm();
      showMic();
    }
    return;
  }
  // Alias actions only. Physical keys keep independent press/release state.
  const movement = arrows[event.code] ?? event.code;
  if (inMenu && menuSteps.has(movement) && !inputMode(game)) {
    event.preventDefault();
    turnDial(para, menuSteps.get(movement));
    return;
  }
  const dialStep = dialKeys.get(event.code);
  if (dialStep) {
    event.preventDefault();
    turnDial(...dialStep);
    return;
  }
  if (event.code === "KeyP" || event.code === "Enter") {
    event.preventDefault();
    if (!event.repeat) pressPara(event.code);
    return;
  }
  if (game.guitar_tools_active()) {
    const instrument = inputMode(game);
    if (event.code === "ArrowLeft" || event.code === "ArrowRight") {
      event.preventDefault();
      // In EFFECTS an arrow must not queue a menu turn for the next tick.
      if (instrument && !event.repeat && !mic.active) {
        detuneKeys.add(event.code);
        if (heldNotes.size) playNoteKey(Array.from(heldNotes.values()).at(-1));
      }
      return;
    }
    if (event.code === "ArrowUp" || event.code === "ArrowDown") {
      event.preventDefault();
      if (!event.repeat) noteOctave = Math.max(instrument ? 1 : 2, Math.min(6,
        noteOctave + (event.code === "ArrowUp" ? 1 : -1)));
      return;
    }
    if (noteKeys.has(event.code)) {
      event.preventDefault();
      const key = (Math.max(noteOctave, instrument ? 1 : 2)+1)*12 + noteKeys.get(event.code);
      if (!event.repeat && !mic.active && key >= (instrument ? 31 : 40) && key <= 88) {
        const note = {key, level:event.shiftKey ? 40 : 88};
        heldNotes.set(event.code, note);
        playNoteKey(note, true);
        start();
      }
      return;
    }
  }
});
document.addEventListener("keyup", event => {
  modifiers.delete(event.code);
  if (event.code === paraOwner) releasePara();
  if (event.code === footOwner) releaseFoot();
  if (detuneKeys.delete(event.code) && heldNotes.size)
    playNoteKey(Array.from(heldNotes.values()).at(-1));
  const sounding = Array.from(heldNotes.keys()).at(-1);
  if (heldNotes.delete(event.code) && sounding === event.code)
    playNoteKey(Array.from(heldNotes.values()).at(-1));
  if (held.delete(event.code)) event.preventDefault();
});
document.addEventListener("focusin", event => {
  if (editing(event.target) && animation && !event.target.closest(".expanded #previewKeys")) pause();
});
window.addEventListener("blur", pause);
window.addEventListener("pagehide", pause);
document.addEventListener("visibilitychange", () => { if (document.hidden) pause(); });


const display = screen.closest(".lcd");
const preview = screen.closest(".preview");
const stage = preview.querySelector(".stage");
const pedal = preview.querySelector(".pedal");

// Cover both the standby artwork and any restored game until the pedal settles.
export async function powerOnDisplay() {
  const entrance = stage.getAnimations().find(animation => animation.animationName === "pedal-in");
  if (!entrance || !wipeContext || reducedMotion.matches) return;
  display.classList.add("powering-on");
  try {
    await entrance.finished;
  } catch {
    return;
  } finally {
    display.classList.remove("powering-on");
  }
  if (reducedMotion.matches) return;
  finishWipe();
  standby.after(wipe);
  wipeContext.fillStyle = "#000";
  wipeContext.fillRect(0, 0, wipe.width, wipe.height);
  wipe.hidden = false;
  revealWipe(340);
}

const exitZoom = document.querySelector("#leaveZoom");
const zoomControls = document.querySelector("#zoomControls");
const guide = document.querySelector("#previewKeys");
for (const trigger of document.querySelectorAll("[data-guide]")) {
  trigger.addEventListener("click", () => {
    guide.dataset.page = trigger.dataset.guide;
    guide.scrollTop = 0;
  }, true);
}
const workflow = document.querySelector(".workflow");
const footer = document.querySelector("footer");
// Generate one static, fine-grained tile behind the lettering and controls.
const grain = pedal.querySelector("#lp-grain");
function makeGrain() {
  const tile = document.createElement("canvas");
  tile.width = tile.height = grain.width.baseVal.value;
  const ctx = tile.getContext("2d");
  const pixels = ctx.createImageData(tile.width, tile.height);
  for (let i = 0; i < pixels.data.length; i += 4) {
    const gray = Math.random() * 84;
    pixels.data[i] = pixels.data[i + 1] = pixels.data[i + 2] = gray;
    pixels.data[i + 3] = 23; // 9% opacity on both the shell and menu panels.
  }
  ctx.putImageData(pixels, 0, 0);
  const texture = tile.toDataURL();
  grain.querySelector("image").setAttribute("href", texture);
  document.documentElement.style.setProperty("--grain", `url("${texture}")`);
}
makeGrain();

function scaleGrain(width) {
  if (width > 0) grain.setAttribute("patternTransform", "scale(" + 532 / width + ")");
}

// Match the workflow height to the painted enclosure.
new ResizeObserver(([entry]) => {
  if (!expanded) scaleGrain(entry.contentRect.width);
  workflow.style.setProperty("--case-height", (entry.contentRect.height * 1148 / 1161 + 1) + "px");
}).observe(pedal);
let expanded = false;
let zoomRevision = 0;

function centerDisplay() {
  if (!expanded) return scaleGrain(pedal.offsetWidth);
  const bounds = stage.getBoundingClientRect();
  const x = bounds.left + pedal.offsetLeft + pedal.offsetWidth / 2;
  const y = bounds.top + pedal.offsetTop + pedal.offsetHeight * .4563;
  const docked = guide.open && !guide.matches(":modal");
  const top = docked ? exitZoom.offsetTop + exitZoom.offsetHeight : 0;
  const bottom = innerHeight - (docked ? guide.offsetHeight : 0);
  const fit = docked ? Math.max(1, bottom - top - 24) * 1.95 : Infinity;
  const factor = Math.min(innerWidth * .82, innerHeight * 1.25, 690, fit) / (pedal.offsetWidth * .552632);
  scaleGrain(pedal.offsetWidth * factor);
  pedal.style.setProperty("--zoom-x", (innerWidth / 2 - x) + "px");
  pedal.style.setProperty("--zoom-y", ((top + bottom) / 2 - y) + "px");
  pedal.style.setProperty("--zoom-scale", factor);
}

function setGuide(open) {
  if (open) {
    guide.dataset.page = "keys";
    guide.show();
    guide.scrollTop = 0;
  } else guide.close();
  zoomControls.setAttribute("aria-expanded", String(open));
  centerDisplay();
  (game ? screen : display).focus({preventScroll:true});
}

zoomControls.onclick = () => setGuide(!guide.open);
guide.addEventListener("click", event => {
  if (expanded && event.target.matches("input, button")) {
    (game ? screen : display).focus({preventScroll:true});
  }
});
new ResizeObserver(() => {
  if (expanded && guide.open) centerDisplay();
}).observe(guide);

function setExpanded(active) {
  const revision = ++zoomRevision;
  if (!active && guide.open) setGuide(false);
  expanded = active;
  zoomControls.hidden = exitZoom.hidden = !active;
  if (active) document.documentElement.classList.add("focus-mode");
  centerDisplay();
  preview.classList.toggle("expanded", active);
  // Keep the microphone switch reachable when zoom makes the workflow inert.
  if (active) zoomControls.before(micButton);
  else musicButton.before(micButton);
  if (!active) {
    // The transformed pedal still extends past the viewport during the return trip.
    const motion = pedal.getAnimations().filter(animation => animation.transitionProperty === "transform");
    Promise.allSettled(motion.map(animation => animation.finished)).then(() => {
      if (revision === zoomRevision) document.documentElement.classList.remove("focus-mode");
    });
  }
  workflow.inert = footer.inert = active;
  display.setAttribute("aria-pressed", String(active));
  (game ? screen : display).focus({preventScroll:true});
}

function closeZoom() {
  setExpanded(false);
}

display.onclick = () => { if (!expanded) setExpanded(true); };
display.onkeydown = event => {
  if (event.target !== display || !["Enter", "Space"].includes(event.code)) return;
  event.preventDefault();
  if (!event.repeat && !expanded) setExpanded(true);
};
exitZoom.onclick = closeZoom;
preview.querySelector(".veil").onclick = closeZoom;
document.addEventListener("keydown", event => {
  if (!event.defaultPrevented && expanded && event.key === "Escape") {
    event.preventDefault();
    if (guide.open) setGuide(false);
    else closeZoom();
  }
});
window.addEventListener("resize", centerDisplay);
window.addEventListener("scroll", centerDisplay, {passive:true});

function setVolume(value) {
  volume = Math.max(0, Math.min(100, value));
  remember("emulatorVolume", volume);
  volumeDial.setAttribute("aria-valuenow", volume);
  volumeDial.style.setProperty("--angle", (volume * 2.7 - 135) + "deg");
  if (gain) gain.gain.value = volume / 100;
}

function turnDial(dial, steps) {
  if (dial === volumeDial) {
    setVolume(volume + steps * 5);
  } else if (game) {
    start();
    game.preview_turn(steps);
    paraAngle = (paraAngle + steps * 15) % 360;
    dial.style.setProperty("--angle", paraAngle + "deg");
  }
}

volumeDial.ondblclick = () => {
  if (volumeDial.disabled || !volume) return;
  const from = volumeDial.style.getPropertyValue("--angle");
  setVolume(0);
  if (!reducedMotion.matches) {
    volumeDial.querySelector(".dial-marker").animate(
      [{transform:`rotate(${from})`}, {transform:"rotate(-135deg)"}],
      {duration:150, easing:"ease-out"}
    );
  }
};

let paraAngle = 0;
for (const dial of [volumeDial, para]) {
  dial.addEventListener("wheel", event => {
    if (dial.disabled || !event.deltaY || event.ctrlKey || event.metaKey) return;
    event.preventDefault();
    turnDial(dial, Math.sign(event.deltaY) * (dial === volumeDial ? -1 : 1));
  }, {passive:false});
  let drag = null;
  let suppressClick = false;
  let press = null;
  dial.onpointerdown = event => {
    if (event.button !== 0 || !event.isPrimary || dial.disabled) return;
    suppressClick = false;
    press = {x:event.clientX, y:event.clientY};
    // The white marker is a rotation handle. Dragging it must not select a menu item.
    if (!event.target.closest(".dial-marker")) {
      if (dial === para) {
        dial.setPointerCapture(event.pointerId);
        pressPara(event.pointerId);
      }
      return;
    }
    const bounds = dial.getBoundingClientRect();
    const cx = bounds.left + bounds.width / 2;
    const cy = bounds.top + bounds.height / 2;
    drag = {id:event.pointerId, cx, cy, remainder:0,
      angle:Math.atan2(event.clientY - cy, event.clientX - cx)};
    dial.setPointerCapture(event.pointerId);
  };
  dial.onpointermove = event => {
    if (press && event.buttons && Math.hypot(event.clientX - press.x, event.clientY - press.y) > 4)
      suppressClick = true;
    if (event.pointerId !== drag?.id) return;
    const angle = Math.atan2(event.clientY - drag.cy, event.clientX - drag.cx);
    const delta = angle - drag.angle;
    // Use the short arc across the -π / +π boundary.
    drag.remainder += Math.atan2(Math.sin(delta), Math.cos(delta)) * 180 / Math.PI;
    drag.angle = angle;
    const detent = dial === volumeDial ? 13.5 : 15;
    const steps = Math.round(drag.remainder / detent);
    if (!steps) return;
    drag.remainder -= steps * detent;
    suppressClick = true;
    turnDial(dial, steps);
  };
  dial.onpointerup = event => {
    if (dial !== para) return;
    if (event.pointerId === paraOwner) releasePara();
    else if (drag?.id === event.pointerId && !suppressClick && paraOwner == null) {
      pressPara(event.pointerId);
      releasePara();
    }
  };
  dial.onlostpointercapture = event => {
    if (dial === para && event.pointerId === paraOwner) releasePara();
    drag = null;
    press = null;
  };
  dial.onkeydown = event => {
    if (dial === para && event.code === "Enter") {
      event.preventDefault();
      if (!event.repeat) pressPara(event.code);
      return;
    }
    if (inputMode(game) && heldNotes.size) return;
    const direction = {ArrowRight:1, ArrowLeft:-1}[event.key];
    if (!direction) return;
    event.preventDefault();
    turnDial(dial, direction);
  };
}
// Assistive technology can activate the button without pointer or key events.
para.onclick = event => {
  if (!event.detail && paraOwner == null) {
    pressPara("assistive");
    releasePara();
  }
};

let footOwner;
function pressFoot(owner) {
  if (!game || footOwner !== undefined) return;
  footOwner = owner;
  start();
  game.fw_foot_down();
  showMic();
  foot.classList.add("pressed");
}
function releaseFoot() {
  if (footOwner === undefined) return;
  game?.fw_foot_up();
  footOwner = undefined;
  foot.classList.remove("pressed");
}
foot.onpointerdown = event => {
  if (event.button !== 0 || footOwner !== undefined) return;
  foot.setPointerCapture(event.pointerId);
  pressFoot(event.pointerId);
};
foot.onlostpointercapture = releaseFoot;
foot.onkeydown = event => {
  if (event.code !== "Enter") return;
  event.preventDefault();
  if (!event.repeat) pressFoot(event.code);
};
foot.onkeyup = event => { if (footOwner === event.code) releaseFoot(); };
foot.onblur = releaseFoot;
foot.onclick = event => {
  if (!event.detail) { pressFoot("assistive"); releaseFoot(); }
};
