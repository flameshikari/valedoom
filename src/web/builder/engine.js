import {asset} from "../runtime.js";
// The manifest changes at deployment. Only reuse sections named by its hashes.
async function component(path, cache) {
  const response = await fetch(asset(path), {mode: "same-origin", cache});
  if (!response.ok) throw Error("Could not load " + path.split("?")[0]);
  return response;
}

export async function engineManifest() {
  return (await component("engine.json", "no-store")).json();
}

export async function loadFirmware(names = ["engine.dat", "dsp.dat"]) {
  // A deployment may straddle the manifest and section requests. Retry the
  // whole set once so a build never combines two different releases.
  for (const cache of ["default", "reload"]) {
    const manifest = await engineManifest();
    const sections = await Promise.all(names.map(async name => {
      const expected = manifest[name];
      if (!/^[0-9a-f]{64}$/.test(expected)) throw Error("Invalid checksum for " + name);
      const response = await component(name + "?sha256=" + expected, cache);
      const bytes = new Uint8Array(await response.arrayBuffer());
      const hash = new Uint8Array(await crypto.subtle.digest("SHA-256", bytes));
      const hex = Array.from(hash, b => b.toString(16).padStart(2, "0")).join("");
      return hex === expected ? bytes : null;
    }));
    const failed = sections.indexOf(null);
    if (failed === -1) return {manifest, sections};
    if (cache === "reload") throw Error("Checksum mismatch after retry for " + names[failed] + ".");
  }
}
