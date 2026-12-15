// The production bundle shares one asset table across the page and both workers.
const paths = globalThis.__VALEDOOM_ASSETS__;
export function asset(path) {
  const base = typeof document === "undefined" ? new URL("../", self.location.href) : document.baseURI;
  const [name, query] = path.split("?");
  return new URL((paths?.[name] ?? name) + (query ? "?" + query : ""), base).href;
}

export function workerUrl(task, query = "") {
  const url = paths ? new URL(document.querySelector("script[data-entry]").src)
    : new URL(task === "builder" ? "builder/worker.js" : "audio/jukebox-worker.js", document.baseURI);
  url.search = query;
  if (paths) url.searchParams.set("task", task);
  return url;
}

export function python() {
  const file = name => asset("vendor/pyodide/" + name);
  if (!globalThis.loadPyodide) importScripts(file("pyodide.js"));
  return globalThis.loadPyodide({
    indexURL: new URL(".", file("pyodide.asm.wasm")).href,
    stdLibURL: file("python_stdlib.zip"),
    lockFileURL: file("pyodide-lock.json")
  });
}
