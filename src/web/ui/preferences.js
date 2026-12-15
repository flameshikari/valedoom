export function preference(key, fallback) {
  try {
    const value = localStorage.getItem("valedoom-pref-" + key);
    return value === null ? fallback : JSON.parse(value);
  } catch { return fallback; }
}

export function remember(key, value) {
  try { localStorage.setItem("valedoom-pref-" + key, JSON.stringify(value)); } catch { /* Storage is optional in private browsing. */ }
}

// Keep the synth choice separate from the last SC-55 output format.
export function musicPicker(prefix, formatId, changed) {
  const engine = document.getElementById(prefix + "Engine");
  const options = document.getElementById(prefix + "Options");
  const format = formatId && document.getElementById(formatId);
  function mode() { return engine.value === "sc55" ? format?.value ?? "compact" : engine.value; }
  function restore(fallback) {
    const saved = format ? preference(formatId, fallback) : fallback;
    if (format && ["compact", "module"].includes(saved)) format.value = saved;
    const preferred = preference(engine.id, ["module", "compact"].includes(fallback) ? "sc55" : fallback);
    engine.value = Array.from(engine.options).some(option => option.value === preferred) ? preferred : "generaluser";
    if (options) options.hidden = engine.value !== "sc55";
  }
  engine.onchange = () => {
    if (options) options.hidden = engine.value !== "sc55";
    remember(engine.id, engine.value);
    if (format) remember(formatId, format.value);
    changed();
  };
  if (format) format.onchange = engine.onchange;
  return {mode, restore};
}
