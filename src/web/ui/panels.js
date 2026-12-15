document.addEventListener("dragstart", event => event.preventDefault());

// Synth installation and WAD changes can replace options while a panel is closed.
for (const select of document.querySelectorAll("dialog select")) {
  const syncOptions = () => { select.disabled = select.options.length < 2; };
  new MutationObserver(syncOptions).observe(select, {childList:true});
  syncOptions();
}

for (const toggle of document.querySelectorAll("#help section > button")) {
  const drawer = document.getElementById(toggle.getAttribute("aria-controls"));
  toggle.onclick = () => {
    drawer.inert = !drawer.inert;
    toggle.setAttribute("aria-expanded", String(!drawer.inert));
  };
}

const linkedPanels = new Map([
  ["#help", document.getElementById("help")],
  ["#licenses", document.getElementById("licensesDialog")],
]);

function openPanel(panel) {
  if (panel.open) return;
  panel.showModal();
  panel.dispatchEvent(new Event("panelopen"));
}

// Native close events arrive later, sometimes after a fast Back/Forward pair.
const navigationCloses = new WeakSet();
function followPanelLink() {
  const target = linkedPanels.get(location.hash);
  for (const panel of linkedPanels.values()) {
    if (panel.open && panel !== target) {
      navigationCloses.add(panel);
      panel.close();
    }
  }
  if (target) openPanel(target);
}

export function enablePanelLinks() {
  window.addEventListener("hashchange", followPanelLink);
  for (const [hash, panel] of linkedPanels) {
    panel.addEventListener("close", () => {
      if (navigationCloses.delete(panel) || panel.open || location.hash !== hash) return;
      // Only go back for entries we created. A direct link can be the first page.
      if (history.state?.panel === hash) history.back();
      else history.replaceState(history.state, "", location.pathname + location.search);
    });
  }
  followPanelLink();
}

for (const trigger of document.querySelectorAll("[data-dialog]")) {
  const panel = document.getElementById(trigger.dataset.dialog);
  trigger.setAttribute("aria-controls", panel.id);
  const hash = [...linkedPanels].find(([, target]) => target === panel)?.[0];
  trigger.onclick = () => {
    if (hash && location.hash !== hash) history.pushState({panel: hash}, "", hash);
    openPanel(panel);
  };
  panel.querySelector("[data-close]").onclick = () => panel.close();
  panel.addEventListener("click", event => {
    if (event.target !== panel) return;
    const rect = panel.getBoundingClientRect();
    if (event.clientX < rect.left || event.clientX > rect.right ||
        event.clientY < rect.top || event.clientY > rect.bottom) panel.close();
  });
}

export function setAction(button, label, icon, caption = label) {
  button.setAttribute("aria-label", label);
  button.querySelector("span").textContent = caption;
  button.querySelector("use").setAttribute("href", "#m-" + icon);
}

// Only the empty disk animates. Use its stripe loop to avoid an idle timer.
const disk = document.querySelector("#choose");
const parts = [...disk.querySelectorAll(".drop-part")];
let secretTimer, secretFrame;
let introPending = true;

// Start the clock only after the workbench and its cached files are ready.
export function scheduleDiskIntro() {
  if (disk.closest(".loaded")) {
    introPending = false;
    return;
  }
  setTimeout(function showIntro() {
    if (disk.closest(".loaded")) {
      introPending = false;
      return;
    }
    if (document.hidden || document.querySelector("dialog[open], .expanded") ||
        disk.closest(".drag, .actions-open") || disk.disabled) {
      setTimeout(showIntro, 300);
      return;
    }
    introPending = false;
    disk.classList.add("intro-secret");
    for (const part of parts) part.classList.add("secret");
    secretTimer = setTimeout(restorePrompt, 1800);
  }, 5000);
}

function clearSecret() {
  disk.classList.remove("intro-secret");
  clearTimeout(secretTimer);
  cancelAnimationFrame(secretFrame);
  for (const part of parts) part.classList.remove("secret", "returning");
}
function restorePrompt() {
  disk.classList.remove("intro-secret");
  if (!canShowSecret()) return clearSecret();
  for (const part of parts) part.classList.replace("secret", "returning");
}
disk.addEventListener("animationend", event => {
  if (event.animationName === "word-glitch") event.target.classList.remove("returning");
});
function canShowSecret() {
  return !document.hidden && !document.querySelector("dialog[open], .expanded") &&
    !disk.matches(":hover, :focus-visible, :disabled") && !disk.closest(".drag, .loaded");
}
const stripes = disk.querySelector(".disk-stripes");
stripes.addEventListener("animationcancel", clearSecret);
stripes.addEventListener("animationiteration", () => {
  if (introPending || disk.classList.contains("intro-secret") || !canShowSecret() || Math.random() >= .5) return;
  if (Math.random() < .2) {
    // Occasionally show the whole phrase for exactly one painted frame.
    secretFrame = requestAnimationFrame(() => {
      if (!canShowSecret()) return;
      for (const part of parts) part.classList.add("secret");
      secretFrame = requestAnimationFrame(clearSecret);
    });
    return;
  }

  const remaining = [...parts];
  const count = 1 + Math.floor(Math.random() * parts.length);
  function revealNext() {
    if (!canShowSecret()) return clearSecret();
    const [part] = remaining.splice(Math.floor(Math.random() * remaining.length), 1);
    part.classList.add("secret");
    if (parts.length - remaining.length < count)
      secretTimer = setTimeout(revealNext, 180 + Math.random() * 400);
    else secretTimer = setTimeout(restorePrompt, 1400 + Math.random() * 800);
  }
  revealNext();
});
disk.addEventListener("pointerenter", () => {
  if (!disk.classList.contains("intro-secret")) clearSecret();
});
disk.addEventListener("click", clearSecret);
document.addEventListener("dragenter", clearSecret);
document.addEventListener("visibilitychange", clearSecret);

// Use one non-interactive surface for static controls and newly added history rows.
// A manual popover keeps the tip above modal dialogs and outside scrolling sheets.
const tip = document.createElement("div");
tip.id = "floatingTip";
tip.setAttribute("role", "tooltip");
if (tip.showPopover) tip.popover = "manual";
let owner, timer, frame, x, y;

function positionTip() {
  frame = 0;
  if (!owner?.isConnected) return hideTip();
  const gap = 14, edge = 10;
  const maxX = document.documentElement.clientWidth - tip.offsetWidth - edge;
  const maxY = document.documentElement.clientHeight - tip.offsetHeight - edge;
  const left = x + gap <= maxX ? x + gap : Math.min(maxX, x - gap - tip.offsetWidth);
  const top = y + gap <= maxY ? y + gap : Math.min(maxY, y - gap - tip.offsetHeight);
  tip.style.transform = `translate(${Math.max(edge, left)}px, ${Math.max(edge, top)}px)`;
}

function hideTip() {
  if (!owner) return;
  clearTimeout(timer);
  cancelAnimationFrame(frame);
  frame = 0;
  owner = null;
  tip.remove();
}

function requestTip(target, clientX, clientY, delay) {
  x = clientX;
  y = clientY;
  if (target === owner) {
    if (tip.isConnected && !frame) frame = requestAnimationFrame(positionTip);
    return;
  }
  hideTip();
  if (!target) return;
  owner = target;
  timer = setTimeout(() => {
    if (!target.isConnected) return hideTip();
    if (target.classList.contains("history-meter")) {
      tip.replaceChildren();
      for (const meter of target.querySelectorAll("meter")) {
        const app = meter.getAttribute("aria-label") === "APP";
        const detail = document.createElement("div");
        detail.className = "partition-tip " + (app ? "app" : "dsp");
        detail.classList.toggle("over", meter.classList.contains("over"));
        detail.innerHTML = '<svg aria-hidden="true" viewBox="0 0 18 18"><use href="#m-' +
          (app ? "build" : "fx") + '"/></svg><b></b><span></span><small></small>';
        const [usage, balance] = meter.getAttribute("aria-valuetext").split(" – ");
        detail.querySelector("b").textContent = meter.getAttribute("aria-label");
        detail.querySelector("span").textContent = usage;
        detail.querySelector("small").textContent = balance;
        tip.append(detail);
      }
    } else {
      const [label, ...lines] = target.dataset.tip.split("\n");
      const heading = document.createElement("strong");
      heading.textContent = label;
      tip.replaceChildren(heading, lines.join("\n"));
    }
    (target.closest("dialog") || document.body).append(tip);
    tip.showPopover?.();
    positionTip();
  }, delay);
}

function followPointer(event) {
  if (event.pointerType === "touch" || event.buttons) return hideTip();
  requestTip(event.target.closest("[data-tip]"), event.clientX, event.clientY, 170);
}
document.addEventListener("pointerover", followPointer);
document.addEventListener("pointermove", followPointer);
document.addEventListener("pointerout", event => {
  if (owner && event.relatedTarget?.closest?.("[data-tip]") !== owner) hideTip();
});
document.addEventListener("focusin", event => {
  if (!event.target.matches(":focus-visible")) return;
  const target = event.target.closest("[data-tip]");
  if (!target) return;
  const box = event.target.getBoundingClientRect();
  requestTip(target, box.left + box.width / 2, box.bottom, 0);
});
for (const name of ["pointerdown", "pointercancel", "keydown", "focusout", "scroll", "close", "dragenter"])
  document.addEventListener(name, hideTip, true);
window.addEventListener("blur", hideTip);
window.addEventListener("resize", hideTip);

export function droppedFiles(transfer) {
  const files = [];
  for (let i = 0; i < Math.min(transfer.files.length, 10); i++) {
    const file = transfer.files[i];
    if (file.size && file.size <= 15 * 1024 * 1024) files.push(file);
  }
  return files;
}

// Classic scrollbars clip the option backgrounds. Match the visible rows
// behind the transparent track, including wrapped labels and keyboard focus.
// Native picker scrolling doesn't dispatch a DOM scroll event.
if (CSS.supports("selector(select::picker(select))")) {
  for (const [index, select] of document.querySelectorAll("dialog select").entries()) {
    // Keep the anchor alive during the closing transition.
    select.style.setProperty("--picker-anchor", "--picker-" + index);
    let frame, lastRows;
    function alignRows() {
      frame = 0;
      if (!select.matches(":open")) return;
      const top = select.getBoundingClientRect().bottom;
      const rows = [];
      for (const option of select.options) {
        const rect = option.getBoundingClientRect();
        if (!rect.height || rect.bottom <= top) continue;
        if (rect.top >= innerHeight) break;
        const color = getComputedStyle(option).backgroundColor;
        rows.push(color + " " + Math.round(rect.top - top) + "px " + Math.round(rect.bottom - top) + "px");
      }
      const gradient = rows.length ? "linear-gradient(" + rows.join(",") + ")" : "none";
      if (gradient !== lastRows) {
        select.style.setProperty("--picker-rows", gradient);
        lastRows = gradient;
      }
      frame = requestAnimationFrame(alignRows);
    }
    function watchRows() {
      if (!frame) frame = requestAnimationFrame(alignRows);
    }
    for (const event of ["pointerdown", "keydown", "focusin", "pointerover", "toggle"])
      select.addEventListener(event, watchRows);
  }
}
