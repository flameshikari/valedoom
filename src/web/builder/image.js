import { inspect, storedCrc } from '../vendor/gp5flash.js';

export const containerBytes = 0x38 + 2 * 16;
export const defaultBootEntry = "menu";

// The last padding byte before the campaign is read by settings_load().
// FF leaves the pedal's own startup preference untouched.
const bootTags = new Map([["pedal", 0xff], ["fx", 0xa0], ["menu", 0xa1], ["tuner", 0xa2]]);

// OpenGP5 HTFW container, ordered as in gp5tool.make_image().
export function buildImage(engine, dsp, assets, assetOffset, bootEntry = defaultBootEntry) {
  if (!Number.isSafeInteger(assetOffset) || assetOffset <= engine.length ||
      assetOffset + assets.length > 0x13f000 - 0x10000) {
    throw new Error('Image exceeds the GP-5 flash limit.');
  }
  const app = new Uint8Array(assetOffset + assets.length).fill(0xff);
  app.set(engine);
  if (!bootTags.has(bootEntry)) throw Error("Invalid boot entry.");
  app[assetOffset - 1] = bootTags.get(bootEntry);
  app.set(assets, assetOffset);
  const parts = [[0x63, 0x200000, dsp], [0x62, 0, app]];
  const header = 0x38;
  const bytes = new Uint8Array(containerBytes + dsp.length + app.length);
  const view = new DataView(bytes.buffer);
  bytes.set(new TextEncoder().encode('HTFW'));
  view.setUint16(6, 1, true);
  view.setUint32(8, bytes.length, true);
  bytes.set(new TextEncoder().encode('GP-5'), 12);
  bytes[0x1c] = 0x56;
  bytes[0x22] = parts.length;
  view.setUint32(0x24, dsp.length + app.length, true);
  let offset = 0;
  parts.forEach(([type, address, data], index) => {
    const pos = header + 16 * index;
    view.setUint16(pos, storedCrc(data), true);
    bytes[pos + 3] = type;
    view.setUint32(pos + 4, address, true);
    view.setUint32(pos + 8, offset, true);
    view.setUint32(pos + 12, data.length, true);
    bytes.set(data, containerBytes + offset);
    offset += data.length;
  });
  inspect(bytes);
  return bytes;
}

// Read the campaign directory written by tools/web_assets.py. The file name
// is arbitrary. Only accept containers with the site's exact engine and DSP.
export function inspectCampaign(bytes, {manifest:{assetOffset}, sections:[engine, dsp]}) {
  const {sections} = inspect(bytes);
  const app = sections.find(([type]) => type === 0x62)?.[1];
  if (!app || app.length <= assetOffset) throw Error("Missing VALEDOOM campaign.");
  const assets = app.subarray(assetOffset);
  const bootEntry = [...bootTags].find(([, tag]) => tag === app[assetOffset - 1])?.[0];
  if (!bootEntry) throw Error("Invalid boot entry.");
  const canonical = buildImage(engine, dsp, assets, assetOffset, bootEntry);
  if (canonical.length !== bytes.length || !canonical.every((b, i) => bytes[i] === b))
    throw Error("Incompatible engine or DSP. Rebuild from WAD.");

  const data = new DataView(assets.buffer, assets.byteOffset, assets.length);
  const invalid = () => { throw Error("Invalid VALEDOOM campaign directory."); };
  const word = offset => {
    if (offset < 0 || offset % 4 || offset + 4 > data.byteLength) invalid();
    return data.getUint32(offset, true);
  };
  const pointer = offset => word(offset) - 0x10000 - assetOffset;
  const count = word(0);
  if (!count || count > 36) invalid();
  const first = pointer(4);
  const modes = new Map([[0x34445047, "fm"], [0x35445047, "module"], [0x38445047, "generaluser"], [0x39445047, "compact"]]);
  const musicMode = modes.get(word(first));
  if (!musicMode) invalid();
  const headerBytes = (musicMode === "module" ? 26 : 27) * 4;
  const fullSoundtrack = word(first + 23 * 4) !== 0;
  if (fullSoundtrack) {
    const songs = pointer(first + 23 * 4), total = word(first + 24 * 4);
    if (!total || songs < 0 || songs % 4 || songs + total * 4 > assets.length) invalid();
  }
  const maps = [];
  for (let i = 1; i <= count; i++) {
    const header = pointer(i * 4);
    if (header < (count + 2) * 4 || header + headerBytes > assets.length || word(header) !== word(first)) invalid();
    const label = pointer(header + 4);
    if (label < 0 || label % 4) invalid();
    const length = assets[label] === 69 ? 4 : 5;
    const map = new TextDecoder().decode(assets.subarray(label, label + length));
    if (assets[label + length] !== 0 || !/^(E[1-4]M[1-9]|MAP(0[1-9]|[12][0-9]|3[0-2]))$/.test(map) ||
        (maps.length && map[0] !== maps[0][0]) || maps.includes(map)) invalid();
    maps.push(map);
  }
  return {maps, wad:maps[0].startsWith("E") ? "DOOM.WAD" : "DOOM2.WAD",
    options:{maps, startMap:maps[0], musicMode, fullSoundtrack, bootEntry}};
}
