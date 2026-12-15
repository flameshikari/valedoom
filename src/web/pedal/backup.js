// VDF1 and VDC1 travel as named settings, independent of the image's boot tag.
const effects = ["E1M1 Crunch", "BFG Rhythm", "Foundry Sub", "Glass Clean", "Rip and Tear", "Hell Lead"];
const difficulty = ["Normal", "Hard", "Easy", "Relaxed", "Expert"];
const boot = ["Guitar FX", "Main Menu", "Tuner"];
export const actions = ["fire", "turnLeft", "turnRight", "forward", "backward", "strafeLeft", "strafeRight", "use", "run", "nextWeapon"];
const flags = {iddqd:1, playEverywhere:4, autoNext:8, shuffle:16};
export const labels = {
  inputGate:"Input gate", effect:"Effect", bypass:"Bypass", bootEntry:"Boot entry", difficulty:"Difficulty",
  iddqd:"IDDQD", hitMarker:"Hit marker", playEverywhere:"Play everywhere",
  autoNext:"Auto next", shuffle:"Shuffle", repeat:"Repeat",
  fire:"Fire", turnLeft:"Turn left", turnRight:"Turn right", forward:"Forward",
  backward:"Backward", strafeLeft:"Strafe left", strafeRight:"Strafe right", use:"Use", run:"Run", nextWeapon:"Next weapon",
};

export const defaultNotes = [40, 44, 46, 45, 50, 49, 51, 48, 55, 60];

export function packNotes(notes) {
  const words = [0, 0];
  notes.forEach((note, i) => { words[Math.floor(i/5)] |= (note - 40) << (6 * (i % 5)); });
  return words;
}

function unpackNotes(words) {
  return actions.map((_, i) => 40 + ((words[Math.floor(i/5)] >>> (6 * (i % 5))) & 63));
}

export function legacyNotes(bytes) {
  return packNotes([...bytes, ...defaultNotes.slice(8)]);
}

export function controlTransfer(before, after) {
  const words = [...before.controls, ...after];
  if (!before.legacyControls) return words;
  const old = [];
  for (const pair of [before.controls, after]) {
    const notes = unpackNotes(pair);
    if (notes[8] !== defaultNotes[8] || notes[9] !== defaultNotes[9])
      throw Error("Update pedal firmware for extra bindings.");
    for (let i = 0; i < 8; i += 4)
      old.push(notes[i] | notes[i+1]<<8 | notes[i+2]<<16 | notes[i+3]<<24);
  }
  return old;
}

export function describe({settings, controls, hasGate = true}) {
  if (settings == null) return {};
  const options = settings >>> 16;
  const data = {
    effect:effects[(settings & 7) - 1], bypass:Boolean(settings & 16),
    bootEntry:boot[(options & 128) ? 2 : (options & 32) ? 1 : 0],
    difficulty:difficulty[settings >>> 24], hitMarker:!(options & 2),
    repeat:options & 64 ? "Never" : options & 8 ? "All" : "Track",
  };
  if (hasGate) data.inputGate = (((settings >>> 5) & 7) ^ 2) + 1;
  for (const [name, mask] of Object.entries(flags)) data[name] = Boolean(options & mask);
  if (controls.length === 2) unpackNotes(controls).forEach((note, i) => { data[actions[i]] = note; });
  return data;
}

export function parseSettings(data) {
  if (!data || typeof data !== "object" || Array.isArray(data)) data = {};
  const index = (list, value) => Math.max(0, list.indexOf(value));
  let options = [0, 32, 128][boot.indexOf(data.bootEntry)] ?? 32;
  if (data.hitMarker === false) options |= 2;
  for (const [name, mask] of Object.entries(flags)) if (data[name] === true) options |= mask;
  if (data.repeat === "Never") options |= 64;
  else if (data.repeat !== "All") options &= ~8;
  if (!(options & 8)) options &= ~16;
  const gate = Number.isInteger(data.inputGate) && data.inputGate >= 1 && data.inputGate <= 8 ? data.inputGate - 1 : 2;
  const settings = ((gate ^ 2) << 5) | (index(effects, data.effect) + 1) | (data.bypass === true ? 16 : 0) |
    (options << 16) | (index(difficulty, data.difficulty) << 24);
  let controls = [];
  if (actions.some(name => name in data)) {
    let notes = actions.map((name, i) => data[name] ?? defaultNotes[i]);
    // Bindings are one group: a fallback for one action could duplicate another note.
    if (new Set(notes).size !== notes.length || notes.some(n => !Number.isInteger(n) || n < 40 || n > 76))
      notes = defaultNotes;
    controls = packNotes(notes);
  }
  return {settings, controls, hasGate:"inputGate" in data};
}
