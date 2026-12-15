import {actions, defaultNotes, packNotes, controlTransfer, describe, labels, legacyNotes, parseSettings} from "./backup.js";
import {command, read} from "./device.js";
import {status, MODE_OPEN} from "../vendor/gp5flash.js";
import {latest, STORE, STORE_SIZE} from "../vendor/gp5store.js";

// USB order matches ST_COUNT in firmware.c. Backups use named fields.
const fields = {
  plucks:"String plucks", seconds:"Time played", kills:"Kills", clears:"Levels cleared",
  deaths:"Deaths", shots:"Shots", hits:"Hits", pickups:"Pickups", barrels:"Barrels exploded",
  blastKills:"Blast kills", streak:"Best kill streak", mapBest:"Most kills in one level",
  multi:"Best multi-kill", unhurt:"Flawless clears", secret:"Secret exits",
};
const keys = Object.keys(fields);
const owner = 0x56445331, base = 0x5680;
const hash = values => values.reduce((h, v) => Math.imul(h ^ v, 16777619) >>> 0, owner);
const equal = (a,b) => a.every((v,i) => v === b[i]);

async function snapshot(link) {
  let bytes = await command(link, 0x11, [base & 255, base >> 8, 40]);
  const legacy = !bytes.length;
  if (legacy) {
    bytes = latest(await read(link, STORE, STORE_SIZE)).get(owner)?.data;
    if (bytes?.length !== keys.length * 4) throw Error("No saved statistics found on this pedal.");
  }
  const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.length);
  const word = i => view.getUint16(i, true);
  if (!legacy && (![74, 80].includes(bytes.length) || view.getUint32(0, true) !== owner))
    throw Error("Unsupported statistics format.");
  const values = keys.map((_, i) => view.getUint32(4 * i + (legacy ? 0 : 4), true));
  if (legacy) return {values, legacy};
  const protocol = bytes.length === 80 ? word(78) : 0;
  const settings = protocol >= 1 && protocol <= 5 ? view.getUint32(74, true) : null;
  let controls = [];
  const legacyControls = protocol === 2;
  if (protocol >= 2 && protocol <= 5) {
    const data = await command(link, 0x11, [0xe0, 0x56, 4]);
    if (data.length !== 8) throw Error("Incomplete controls reply.");
    const notes = new DataView(data.buffer, data.byteOffset, data.length);
    controls = legacyControls ? legacyNotes(data) : [notes.getUint32(0, true), notes.getUint32(4, true)];
  }
  return {values, settings, controls, legacyControls, hasGate:protocol === 5, resetSupported:protocol === 4 || protocol === 5, menu:Boolean(word(72))};
}

function matches(a, b) {
  return equal(a.values, b.values) && (b.settings == null ||
    (a.settings === b.settings && equal(b.controls, a.controls)));
}

async function restore(link, before, backup) {
  const bindings = backup.controls?.length && !equal(backup.controls, before.controls) ?
    controlTransfer(before, backup.controls) : [];
  if (!equal(before.values, backup.values)) {
    const words = [hash(before.values), ...backup.values, hash(backup.values)];
    for (const [i, v] of words.entries()) await sendField(link, base + i, v);
  }
  if (backup.settings != null && backup.settings !== before.settings) {
    await sendField(link, 0x56cf, before.settings);
    await sendField(link, 0x56df, backup.settings);
  }
  for (const [i, v] of bindings.entries()) await sendField(link, 0x56e0 + i, v);
  const result = await snapshot(link);
  if (!matches(result, backup)) throw Error("Could not verify the restore. Read pedal data again.");
  return result;
}

function sendField(link, id, value) {
  return command(link, 0x10, [id & 255, id >> 8, value & 255, value >>> 8 & 255, value >>> 16 & 255, value >>> 24]);
}

function noteName(note) {
  const pitch = ["C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"];
  return pitch[note % 12] + (Math.floor(note / 12) - 1);
}

function format(key, value) {
  if (key !== "seconds") return value.toLocaleString("en-US");
  return [Math.floor(value / 3600), Math.floor(value / 60) % 60, value % 60]
    .map(v => String(v).padStart(2, "0")).join(":");
}

export function installStats({getPorts, midiAvailable, syncControls, reportDevice}) {
  const el = name => document.getElementById("stats" + name);
  const panel = el("Dialog"), table = el("Table"), file = el("File");
  let current, incoming, busy = false, writing = false;
  const engineVersion = document.getElementById("engineVersion").textContent.trim();
  const matchesEngine = version => !!engineVersion && version === engineVersion;
  const groups = {
    Pedal:["bootEntry", "effect", "bypass", "inputGate"],
    Gameplay:["difficulty", "iddqd", "hitMarker"],
    Jukebox:["playEverywhere", "autoNext", "shuffle", "repeat"],
    Controls:actions,
  };
  // Desktop scrollbars reserve a gutter outside the tables. Paint the same
  // row colors beneath the transparent track, including wrapped comparisons.
  const list = panel.querySelector(".stats-scroll");
  function alignTrack() {
    list.style.backgroundPositionY = -list.scrollTop + "px";
  }
  const track = new ResizeObserver(() => {
    if (list.offsetWidth === list.clientWidth) {
      list.style.backgroundImage = "";
      return;
    }
    const top = list.getBoundingClientRect().top - list.scrollTop;
    const stops = [];
    for (const row of list.querySelectorAll("caption, tr")) {
      const rect = row.getBoundingClientRect();
      if (!rect.height) continue;
      stops.push(getComputedStyle(row).backgroundColor + " " +
        Math.round(rect.top - top) + "px " + Math.round(rect.bottom - top) + "px");
    }
    list.style.backgroundImage = stops.length ? "linear-gradient(" + stops.join(",") + ")" : "";
    list.style.backgroundSize = "100% " + list.scrollHeight + "px";
    alignTrack();
  });
  for (const element of [list, ...list.querySelectorAll("table")]) track.observe(element);
  list.addEventListener("scroll", alignTrack);

  function message(text, error = false) {
    el("Status").textContent = text;
    el("Status").classList.toggle("error", error);
  }
  function render() {
    el("Reset").disabled = busy || !canReset();
    el("Reset").dataset.tip = !current?.resetSupported || !matchesEngine(current.version) ?
      "Reset requires matching firmware with reset support" :
      !current.menu ? "Open the pedal menu and read data again" : "Reset pedal data";
    el("Read").disabled = busy || !midiAvailable;
    el("Import").disabled = el("Cancel").disabled = busy;
    el("Export").disabled = busy || !current;
    el("Actions").hidden = !incoming;
    el("Apply").disabled = busy || !canRestore() || matches(current, incoming);
    const local = current ? describe(current) : {};
    const other = incoming?.settings != null ? describe(incoming) : {};
    function fill(target, names, source, pedal, imported, notes = false) {
      names.forEach((key, i) => {
        let row = target.rows[i];
        if (!row) {
          row = target.insertRow();
          const title = row.appendChild(document.createElement("th"));
          title.scope = "row";
          title.textContent = source[key];
          row.insertCell();
        }
        const update = (cell, value) => {
          const text = value == null ? "—" : notes ? noteName(value) :
            typeof value === "boolean" ? (value ? "On" : "Off") : String(value);
          if (cell.textContent === text) return;
          if (notes && value != null) {
            const cap = document.createElement("kbd");
            cap.textContent = text;
            cell.replaceChildren(cap);
          } else cell.textContent = text;
        };
        update(row.cells[1], pedal[key]);
        if (key in imported) {
          row.cells[1].dataset.tip = "Pedal";
          const cell = row.cells[2] || row.insertCell();
          cell.dataset.tip = "Import";
          update(cell, imported[key]);
          const differs = imported[key] !== pedal[key];
          cell.classList.toggle("changed", differs);
        } else if (row.cells[2]) {
          delete row.cells[1].dataset.tip;
          row.cells[2].remove();
        }
      });
    }
    const counters = record => record ?
      Object.fromEntries(keys.map((key,i) => [key, format(key, record.values[i])])) : {};
    fill(table, keys, fields, counters(current), counters(incoming));
    for (const [group, names] of Object.entries(groups)) {
      const target = document.getElementById("data" + group);
      target.hidden = !names.some(key => key in local || key in other);
      if (!target.hidden) fill(target, names, labels, local, other, group === "Controls");
    }
  }
  function canRestore() {
    return current?.menu && incoming && (incoming.settings == null ||
      (matchesEngine(current.version) && current.settings != null && incoming.controls.length <= current.controls.length &&
       (current.hasGate || !(incoming.settings & 0xe0))));
  }
  function instructions() {
    if (!current) return message("Connect a GP-5 running VALEDOOM and read pedal data.");
    if (current.legacy) return message("Saved counters only. Restore requires a compatible firmware.");
    if (!incoming) return message("");
    if (!current.menu) return message("Open the pedal menu and read pedal data again to restore.");
    if (!canRestore()) return message("Settings require matching pedal firmware.");
    if (matches(current, incoming)) return message("All values match.");
    message(incoming.defaults ? "Invalid values reset to defaults. Review before replacing." :
      incoming.settings == null ? "Only counters will be replaced." : "Review the highlighted changes before replacing.");
  }
  function canReset() {
    return current?.resetSupported && current.menu && matchesEngine(current.version) && !incoming;
  }
  async function transfer(action = "read") {
    const apply = action === "restore", reset = action === "reset";
    if (busy || (apply && !canRestore()) || (reset && !canReset())) return;
    busy = true;
    writing = apply || reset;
    const previous = current;
    el("Read").setAttribute("aria-busy", String(!writing));
    render();
    syncControls();
    if (reset) message("Resetting pedal data…");
    if (apply) message("Restoring data…");
    let link;
    try {
      if (!midiAvailable) throw Error("Use a Web MIDI browser over HTTPS or localhost.");
      const ports = await getPorts(), found = await status(ports);
      if (!found[0] || found[1] !== MODE_OPEN) {
        await reportDevice(found);
        throw Error("Connect a GP-5 running VALEDOOM over USB.");
      }
      link = await ports.open(found[0]);
      const version = await reportDevice(found, link);
      if (!version) throw Error("Could not identify VALEDOOM on this pedal.");
      current = {...await snapshot(link), version, port:found[0]};
      if (writing && (!current.menu || previous.port !== current.port || previous.version !== version ||
          !matches(current, previous) || !(reset ? canReset() : canRestore())))
        throw Error("Pedal or data changed. Read pedal data again.");
      if (reset) {
        await sendField(link, 0x56f0, hash(current.values));
        current = {...await snapshot(link), version, port:found[0]};
        // Boot entry comes from the installed image.
        if (current.values.some(Boolean) || (current.settings & ~0xa00000) !== 1 ||
            !equal(packNotes(defaultNotes), current.controls))
          throw Error("Could not verify reset. Read pedal data again.");
        message("Pedal data reset.");
      } else if (apply) {
        current = {...await restore(link, current, incoming), version, port:found[0]};
        message(incoming.settings == null ? "Stats restored and verified." : "Data verified. Leave the pedal in a menu for five seconds.");
        incoming = null;
      } else instructions();
    } catch (error) {
      current = null;
      message(error.message, true);
    } finally {
      try { await link?.close(); } finally {
        el("Read").setAttribute("aria-busy", "false");
        busy = writing = false;
        render();
        syncControls();
      }
    }
  }
  panel.addEventListener("panelopen", () => { incoming = null; transfer(); });
  panel.addEventListener("cancel", event => { if (writing) event.preventDefault(); });
  panel.addEventListener("click", event => {
    if (writing && (event.target === panel || event.target.closest("[data-close]"))) event.stopImmediatePropagation();
  }, true);
  el("Read").onclick = () => transfer();
  el("Apply").onclick = () => transfer("restore");
  const confirmReset = el("ResetDialog");
  el("Reset").onclick = () => {
    confirmReset.returnValue = "";
    confirmReset.showModal();
  };
  confirmReset.onclose = () => {
    if (panel.open && confirmReset.returnValue === "reset") transfer("reset");
  };
  el("Cancel").onclick = () => { incoming = null; instructions(); render(); };
  el("Import").onclick = () => file.click();
  file.onchange = async () => {
    const selected = file.files[0];
    file.value = "";
    if (!selected || busy) return;
    incoming = null;
    busy = true;
    render();
    try {
      if (selected.size > 16384) throw Error();
      const backup = JSON.parse(await selected.text());
      if (backup.format !== "valedoom-stats" || ![1, 2].includes(backup.version) ||
          !backup.stats || typeof backup.stats !== "object" || Array.isArray(backup.stats)) throw Error();
      const values = keys.map(key => backup.stats[key]);
      const valid = v => Number.isInteger(v) && v >= 0 && v <= 0xffffffff;
      if (!keys.some(key => Object.hasOwn(backup.stats, key))) throw Error();
      const config = backup.version === 2 ? parseSettings(backup.settings) : {};
      if (config.settings != null && !config.hasGate && current?.hasGate)
        config.settings |= current.settings & 0xe0;
      const defaults = !values.every(valid) ||
        Object.entries(describe(config)).some(([name, value]) => backup.settings?.[name] !== value);
      incoming = {values:values.map(v => valid(v) ? v : 0), ...config, defaults};
      instructions();
    } catch { message("Choose a valid VALEDOOM data JSON backup.", true); }
    finally { busy = false; render(); syncControls(); }
  };
  el("Export").onclick = () => {
    const backup = {format:"valedoom-stats", version:1, firmware:current.version, exportedAt:new Date().toISOString(),
      stats:Object.fromEntries(keys.map((key,i) => [key, current.values[i]]))};
    if (current.settings != null) {
      backup.version = 2;
      backup.settings = describe(current);
    }
    const a = document.createElement("a");
    a.href = URL.createObjectURL(new Blob([JSON.stringify(backup, null, 2)], {type:"application/json"}));
    a.download = "valedoom-data-" + backup.exportedAt.slice(0, 10) + ".json";
    a.click();
    setTimeout(() => URL.revokeObjectURL(a.href), 30000);
  };
  return {get active() { return busy; }, get writing() { return writing; }};
}
