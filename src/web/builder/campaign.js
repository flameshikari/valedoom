import titles from "./titles.json" with {type:"json"};
const mapTitles = titles.maps;

export function trackTitle(name) {
  const entry = titles.songs[name];
  return entry ? mapTitle(entry[0]) + " — " + entry[1] : name;
}

export function mapTitle(id) {
  return mapTitles[id] ? `${id}: ${mapTitles[id]}` : id;
}

const sequelChapters = ["MAP01–11", "MAP12–20", "MAP21–30", "Secret Maps"];

export function episode(map) {
  if (map.startsWith("E")) return Number(map[1]);
  const n = Number(map.slice(3));
  return n <= 11 ? 1 : n <= 20 ? 2 : n <= 30 ? 3 : 4;
}

export function buildLabels(build, version) {
  const chapters = [...new Set(build.maps.map(episode))].sort();
  const ranges = [];
  for (const n of chapters) {
    const last = ranges.at(-1);
    if (last && last[1] + 1 === n) last[1] = n;
    else ranges.push([n, n]);
  }
  const episodes = ranges.map(([a,b]) => a === b ? "E" + a : "E" + a + "-E" + b).join("+");
  const sequel = build.wad.toUpperCase() === "DOOM2.WAD";
  const fm = build.options?.musicMode ? build.options.musicMode === "fm" : /^FM/i.test(build.music);
  const jb = Boolean(build.options?.fullSoundtrack);
  const game = sequel ? "doom2" : "doom";
  const general = build.options?.musicMode === "generaluser";
  const synth = fm ? "fm" : general ? "generaluser" : "sc55mkii";
  const filename = `valedoom_${version}_${game}_${episodes.toLowerCase()}${jb ? "+jb" : ""}_${synth}.bin`;
  const selected = new Set((build.options?.maps ?? build.maps).map(episode));
  const historyEpisodes = episodes + (jb && selected.size < 4 ? " + JB" : "");
  return {historyEpisodes, game:sequel ? "DOOM II" : "DOOM", synth:fm ? "FM" : general ? "GeneralUser GS" : "SC-55mkII", filename};
}

export async function readChapters(file) {
  const name = file.name.toUpperCase();
  if (name !== "DOOM.WAD" && name !== "DOOM2.WAD")
    throw Error("Choose DOOM.WAD or DOOM2.WAD.");
  if (file.size < 12 || file.size > 64 * 1024 * 1024)
    throw Error("Choose an IWAD up to 64 MiB.");

  const header = new DataView(await file.slice(0, 12).arrayBuffer());
  const count = header.getUint32(4, true), offset = header.getUint32(8, true);
  if (header.getUint32(0) !== 0x49574144 || count > 100000 || offset + count * 16 > file.size)
    throw Error("Invalid IWAD directory.");
  const directory = new Uint8Array(await file.slice(offset, offset + count * 16).arrayBuffer());
  const groups = new Map();
  for (let i = 8; i < directory.length; i += 16) {
    let end = i + 8;
    while (end > i && directory[end - 1] === 0) end--;
    const map = String.fromCharCode(...directory.subarray(i, end)).toUpperCase();
    let chapter;
    if (name === "DOOM.WAD" && /^E[1-4]M[1-9]$/.test(map)) {
      chapter = "Episode " + episode(map);
    } else if (name === "DOOM2.WAD" && /^MAP(0[1-9]|[12][0-9]|3[012])$/.test(map)) {
      chapter = sequelChapters[episode(map)-1];
    } else continue;
    if (!groups.has(chapter)) groups.set(chapter, new Set());
    groups.get(chapter).add(map);
  }
  if (!groups.size) throw Error("No matching campaign maps in " + name + ".");
  return [...groups].map(([label, maps]) => ({label, maps: [...maps].sort()}))
    .sort((a, b) => a.maps[0].localeCompare(b.maps[0]));
}
