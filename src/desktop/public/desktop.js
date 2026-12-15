/* global openDesktopLink */
// The native window owns the local workbench. Keep project links and the
// optional Web MIDI fallback in the system browser.
(() => {
  if (window !== window.top || location.protocol !== "http:") return;
  const external = href => {
    const url = new URL(href, location.href);
    return ["http:", "https:"].includes(url.protocol) && url.origin !== location.origin;
  };
  const follow = event => {
    const link = event.target.closest?.("a[href]");
    if (!link || link.download || link.href.startsWith("blob:")) return;
    if (external(link.href) || link.target === "_blank") {
      event.preventDefault();
      if (event.isTrusted) openDesktopLink(link.href);
    }
  };
  addEventListener("click", follow, true);
  addEventListener("auxclick", event => { if (event.button === 1) follow(event); }, true);
  addEventListener("DOMContentLoaded", () => {
    const sheet = document.querySelector("#help .sheet");
    if (!sheet) return;
    const link = document.createElement("button");
    link.textContent = "Open in browser";
    link.onclick = event => { if (event.isTrusted) openDesktopLink(location.origin + "/"); };
    const info = document.createElement("p");
    info.textContent = "For Web MIDI, open the workbench in Chrome or Edge. Keep this window open. The browser has its own file cache.";
    const notices = document.createElement("a");
    notices.href = "/desktop-notices.txt";
    notices.textContent = "Desktop licenses";
    notices.target = "_blank";
    sheet.prepend(info, link, " · ", notices);
  });
})();
