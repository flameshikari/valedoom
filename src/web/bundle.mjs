import {minify} from "html-minifier-terser";
import {build, transform} from "esbuild";
import {createHash} from "node:crypto";
import {readFileSync, readdirSync, mkdirSync, writeFileSync, copyFileSync} from "node:fs";
import {resolve, basename, extname} from "node:path";

const [source, output] = process.argv.slice(2).map(p => resolve(p));
const read = name => readFileSync(resolve(source, name), "utf8");
const paths = {};
const hashes = new Map();
mkdirSync(resolve(output, "assets"), {recursive: true});
function emit(data, ext) {
  const digest = createHash("sha256").update(data).digest("hex");
  const name = "assets/" + digest.slice(0, 8) + ext;
  if (hashes.has(name) && hashes.get(name) !== digest) throw Error("Hash collision " + name);
  hashes.set(name, digest);
  writeFileSync(resolve(output, name), data);
  return name;
}
for (const file of readdirSync(source, {recursive: true, withFileTypes: true})) {
  if (!file.isFile()) continue;
  const name = resolve(file.parentPath, file.name).slice(source.length + 1).replaceAll("\\", "/");
  if (["CNAME", "index.html"].includes(name) || /\.(js|css)$/.test(name)) continue;
  paths[name] = emit(readFileSync(resolve(source, name)), extname(name));
}
function path(name) {
  if (!paths[name]) throw Error("Missing asset " + name);
  return paths[name];
}
const css = await transform(read("styles/style.css").replace(/url\("\.\.\/([^"]+)"\)/g,
  (_, name) => 'url("./' + path(name) + '")'), {loader: "css", minify: true});

// Pyodide uses classic worker globals and a hardcoded companion WASM filename.
const runtime = ["pyodide.js", "pyodide.asm.js"].map(file =>
  read("vendor/pyodide/" + file).replace(/^\/\/# sourceMappingURL=.*/gm, "")
    .replaceAll("pyodide.asm.wasm", basename(path("vendor/pyodide/pyodide.asm.wasm")))
).join("\n;\n");
const entry = `
globalThis.__VALEDOOM_ASSETS__ = ${JSON.stringify(paths, Object.keys(paths).sort())};
if (typeof document === "undefined") {
  if (new URLSearchParams(location.search).get("task") === "jukebox") import("./audio/jukebox-worker.js");
  else import("./builder/worker.js");
} else {
  const style = document.createElement("style");
  style.textContent = ${JSON.stringify(css.code)};
  document.head.append(style);
  document.body.hidden = false;
  import("./app.js");
}`;
const result = await build({
  stdin: {contents: entry, resolveDir: source}, bundle: true, write: false,
  format: "iife", minify: true, external: ["node:*", "module"],
  define: {"import.meta.url": "self.location.href"}
});
const workerRuntime = await transform('if(typeof document==="undefined"){(()=>{\n' +
  runtime + '\n})();}', {minify: true, legalComments: "inline"});
const script = emit(workerRuntime.code + result.outputFiles[0].text, ".js");
const html = read("index.html")
  .replace('<body>', '<body hidden>')
  .replace('<html lang="en">', '<html lang="en" class="booting">')
  .replace(/ {2}<script>document.documentElement.*\n/, "")
  .replace(/ {2}<link rel="stylesheet".*\n/, "")
  .replace('type="module" src="./app.js"', 'defer data-entry src="./' + script + '"')
  .replace(/href="\.\/([^"]+)"/g, (_, name) => 'href="./' + path(name) + '"')
  .replace("https://vd.hexed.pw/assets/images/valedoom-og.png", "https://vd.hexed.pw/" + path("assets/images/valedoom-og.png"));
const compact = await minify(html, {
  collapseWhitespace: true, removeComments: true, removeAttributeQuotes: true,
  collapseBooleanAttributes: true, removeRedundantAttributes: true,
  minifyCSS: true, minifyJS: true, keepClosingSlash: true
});
writeFileSync(resolve(output, "index.html"), compact);
copyFileSync(resolve(source, "CNAME"), resolve(output, "CNAME"));
