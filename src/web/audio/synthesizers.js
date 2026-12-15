import {preferencesStore} from "../builder/history.js";
import {model} from "./rom-catalog.js";

const key = "synth:" + model.id;
const legacy = ["musicRoms", "playerRoms"];
const panel = document.getElementById("synthLibrary");
panel.innerHTML = `
  <div class="synth-heading">
    <button id="toggleRoms" type="button" aria-expanded="false" aria-controls="romFiles">
      <svg class="synth-icon" aria-hidden="true" viewBox="0 0 18 18"><use href="#m-synth"/></svg>
      <strong>${model.name}</strong><span class="history-version">${model.version}</span>
      <span class="synth-state" id="synthCount" role="status"></span>
    </button>
    <div class="history-actions">
      <button id="addRoms" class="icon" type="button" disabled aria-label="Add ROMs" data-tip="Add ROMs">
        <svg viewBox="0 0 18 18" aria-hidden="true"><path fill="currentColor" d="M8 2h2v6h6v2h-6v6H8v-6H2V8h6z"/></svg>
      </button>
      <button id="removeRoms" class="icon" type="button" hidden aria-label="Remove ROMs" data-tip="Remove ROMs">
        <svg viewBox="0 0 18 18" aria-hidden="true"><use href="#m-trash"/></svg>
      </button>
    </div>
  </div>
  <input hidden type="file" id="synthRoms" multiple aria-label="Music ROMs">
  <div class="drawer" inert>
    <ul id="romFiles">${model.slots.map(({label, chip}) => `
      <li class="rom-heading">
        <strong>${chip}</strong><span>${label}</span><span class="rom-state"></span>
        <button type="button" class="icon" aria-label="Copy SHA-256 for ${chip}" data-tip="COPY SHA-256">
          <svg viewBox="0 0 18 18" aria-hidden="true"><use href="#m-copy"/></svg>
        </button>
      </li>`).join("")}</ul>
  </div>`;
const input = panel.querySelector("input"), add = panel.querySelector("#addRoms");
const remove = panel.querySelector("#removeRoms");
const count = panel.querySelector("#synthCount");
const toggle = panel.querySelector("#toggleRoms"), list = panel.querySelector("#romFiles");
function expandFiles(open) {
  toggle.setAttribute("aria-expanded", String(open));
  list.parentElement.inert = !open;
}
toggle.onclick = () => expandFiles(list.parentElement.inert);
const dialog = panel.closest("dialog");
dialog.addEventListener("close", async () => {
  await Promise.allSettled(dialog.getAnimations().map(animation => animation.finished));
  if (!dialog.open) expandFiles(false);
});
list.querySelectorAll("button").forEach((button, i) => {
  const icon = button.querySelector("use");
  let reset;
  button.onclick = async () => {
    let copied = false;
    try {
      await navigator.clipboard.writeText(model.slots[i].sha256);
      copied = true;
    } catch { /* Denied clipboard access is indicated by a cross. */ }
    clearTimeout(reset);
    button.dataset.result = copied ? "success" : "failure";
    icon.setAttribute("href", copied ? "#m-check" : "#m-close");
    reset = setTimeout(() => {
      delete button.dataset.result;
      icon.setAttribute("href", "#m-copy");
    }, 1200);
  };
});
const slots = new Map();
export let selectedRoms = [];
let busy = true;

function update(message = "", selectInstalled = false) {
  const ready = slots.size === model.slots.length;
  selectedRoms = ready ? model.slots.map((_, i) => slots.get(i)) : [];
  list.querySelectorAll("li").forEach((row, i) => {
    row.classList.toggle("present", slots.has(i));
    row.querySelector(".rom-state").textContent = slots.has(i) ? "Installed" : "Missing";
  });
  count.textContent = ready ? "Installed" : slots.size + " / " + model.slots.length + " ROMs";
  count.classList.toggle("installed", ready);
  remove.hidden = !slots.size;
  add.hidden = ready;
  add.disabled = remove.disabled = busy;
  count.classList.toggle("error", !!message);
  if (message) count.dataset.tip = message;
  else delete count.dataset.tip;
  for (const id of ["musicEngine", "playerEngine"]) {
    const picker = document.getElementById(id);
    const option = Array.from(picker.options).find(o => o.value === model.id);
    if (ready && !option) {
      picker.add(new Option(model.name, model.id));
      // A new installation takes priority over built-in voices. Cache restore respects manual choices.
      if (selectInstalled) {
        picker.value = model.id;
        picker.dispatchEvent(new Event("change"));
      }
    }
    if (!ready && option) {
      const wasSelected = option.selected;
      option.remove();
      if (wasSelected) {
        picker.value = "generaluser";
        picker.dispatchEvent(new Event("change"));
      }
    }
  }
}

async function identify(files, dropped = false) {
  const {verifyRoms} = await import("./music-module.js");
  const incoming = new Map();
  for (const file of files) {
    try {
      const [[slot, bytes]] = await verifyRoms([file], true);
      if (incoming.has(slot)) throw Error("Duplicate ROM: " + file.name);
      incoming.set(slot, new File([bytes], file.name, {type:"application/octet-stream"}));
    } catch (error) {
      if (!dropped) throw error;
    }
  }
  for (const [slot, file] of incoming) slots.set(slot, file);
  return incoming.size;
}

async function persist() {
  const files = [...slots.values()];
  await preferencesStore(store => {
    for (const old of legacy) store.delete(old);
    return files.length ? store.put(files, key) : store.delete(key);
  }, "readwrite");
}

async function restore() {
  for (const id of [key, ...legacy]) {
    const files = await preferencesStore(store => store.get(id)).catch(() => null);
    if (!files?.length) continue;
    try { await identify(files); }
    catch { continue; }
    if (id !== key) await persist().catch(() => {});
    break;
  }
  busy = false;
  update();
}
export let romsReady = restore();

function signalDrop(complete) {
  const icon = document.querySelector("#openSynth svg");
  for (const animation of icon.getAnimations()) animation.cancel();
  const reduced = matchMedia("(prefers-reduced-motion: reduce)").matches;
  if (!reduced) {
    icon.animate({transform:["none", "translateX(-2px) rotate(-8deg)", "translateX(2px) rotate(8deg)", "none"]},
      {duration:105, iterations:complete ? 7 : 4});
  }
  if (complete || reduced) {
    const color = complete ? "#69dda6" : "var(--accent)";
    icon.animate([{color}, {color, offset:0.72}, {color:getComputedStyle(icon).color}], {duration:complete ? 1350 : 500});
  }
}

async function change(files, dropped = false) {
  busy = add.disabled = remove.disabled = true;

  let message = "";
  try {
    if (files) {
      if (!await identify(files, dropped)) return;
      if (dropped) signalDrop(slots.size === model.slots.length);
    } else slots.clear();
    try { await persist(); }
    catch { message = files ? "Browser storage unavailable. Files are available for this session only." :
      "Could not delete the saved files. They may return on reload."; }
  } catch (error) { message = error.message; }
  finally {
    busy = false;
    update(message, !!files);
  }
}

export function dropRoms(files, dropped = false) {
  const batch = Array.from(files);
  if (!batch.length) return;
  // Snapshot the drop before its DataTransfer expires, then wait for any earlier batch.
  romsReady = romsReady.then(() => {
    if (!selectedRoms.length) return change(batch, dropped);
  });
}
add.onclick = () => input.click();
input.onchange = () => {
  dropRoms(input.files);
  input.value = "";
};
remove.onclick = () => {
  if (!busy && window.confirm("Remove the saved " + model.name + " ROMs from this browser?"))
    romsReady = change(null);
};
