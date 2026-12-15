const screen = document.querySelector("#backdrop");
const ctx = screen.getContext("2d");
const standby = document.querySelector("#standby");
let generation = 0;

const faceStrip = document.querySelector(".standby-face canvas");
const reactionFaces = document.querySelectorAll(".reaction-face");
let buildActive = false;
let surpriseTimer;

function updateReaction() {
  const pose = surpriseTimer ? "surprise" : buildActive ? "god" : "";
  for (const canvas of reactionFaces) {
    canvas.hidden = canvas.dataset.pose !== pose || !canvas.dataset.ready;
  }
}

export function setBuildFace(active) {
  buildActive = active;
  updateReaction();
}

export function showDropFace() {
  clearTimeout(surpriseTimer);
  surpriseTimer = setTimeout(() => {
    surpriseTimer = undefined;
    updateReaction();
  }, 500);
  updateReaction();
}

function chooseGlance() {
  const first = Math.random() < .5 ? 2 : 0;
  const second = Math.random() < .33 ? 2 - first : 1;
  faceStrip.style.setProperty("--first-glance", first ? "-66.666667%" : "0%");
  faceStrip.style.setProperty("--second-glance", ["0%", "-33.333333%", "-66.666667%"][second]);
}
chooseGlance();
faceStrip.addEventListener("animationiteration", chooseGlance);

export function clearSkin() {
  generation++;
  standby.classList.remove("has-wad");
  ctx?.clearRect(0, 0, screen.width, screen.height);
}

export async function loadSkin(file, stillSelected, beforeDraw) {
  const request = ++generation;
  const current = () => request === generation && stillSelected();
  if (!await applySkin(file, current, beforeDraw) && current()) clearSkin();
}

// Doom patch graphics store transparent runs by column. All reads are bounded
// so an optional menu graphic can never prevent the firmware build.
function picture(data, palette) {
  const view = new DataView(data.buffer, data.byteOffset, data.byteLength);
  const width = view.getUint16(0,true);
  const height = view.getUint16(2,true);
  if (!width || !height || width > 1024 || height > 512) return null;
  const canvas = document.createElement("canvas");
  canvas.width = width; canvas.height = height;
  const c = canvas.getContext("2d");
  const frame = c.createImageData(width,height);
  function put(x,y,index) {
    const dest = 4*(y*width+x);
    frame.data[dest] = palette[3*index];
    frame.data[dest+1] = palette[3*index+1];
    frame.data[dest+2] = palette[3*index+2];
    frame.data[dest+3] = 255;
  }
  for (let x=0;x<width;x++) {
    let pos = view.getUint32(8+4*x,true), last = -1;
    while (pos < data.length && data[pos] !== 255) {
      let top = data[pos], count = data[pos+1];
      if (pos+4+count > data.length || count === undefined) return null;
      if (top <= last) top += last;
      last = top;
      for(let j=0;j<count && top+j<height;j++) put(x,top+j,data[pos+3+j]);
      pos += count+4;
    }
  }
  c.putImageData(frame,0,0);
  return canvas;
}

async function applySkin(file, stillSelected, beforeDraw) {
  if (!ctx) return;
  try {
    const head = new DataView(await file.slice(0,12).arrayBuffer());
    const count = head.getUint32(4,true), offset = head.getUint32(8,true);
    if (count > 100000 || offset+16*count > file.size) return;
    const directory = new DataView(await file.slice(offset,offset+16*count).arrayBuffer());
    const lumps = new Map();
    for(let i=0;i<count;i++) {
      const row = i*16;
      const name = String.fromCharCode(...new Uint8Array(directory.buffer,row+8,8)).replace(/\0+$/,"");
      const pos = directory.getUint32(row,true), size = directory.getUint32(row+4,true);
      if (pos+size <= file.size && size <= 1024*1024) lumps.set(name,[pos,size]);
    }
    async function read(name) {
      const entry = lumps.get(name);
      return entry && new Uint8Array(await file.slice(entry[0],entry[0]+entry[1]).arrayBuffer());
    }
    const [palette, scene, ...faces] = await Promise.all([read("PLAYPAL"), read(lumps.has("WIMAP0") ? "WIMAP0" : "INTERPIC"), ...["STFST00","STFST01","STFST02","STFGOD0","STFOUCH0"].map(read)]);
    if (!stillSelected() || !palette || palette.length < 768) return;
    const image = scene && picture(scene,palette);
    if (!image) return false;
    const height = Math.min(image.height,image.width*screen.height/screen.width);
    ctx.imageSmoothingEnabled = false;
    beforeDraw?.(screen);
    ctx.clearRect(0, 0, screen.width, screen.height);
    ctx.drawImage(image,0,(image.height-height)*.34,image.width,height,0,0,screen.width,screen.height);
    const holder = document.querySelector(".standby-face");
    const frames = faces.map(data => data && picture(data, palette));
    holder.hidden = !frames[0];
    if (frames[0]) {
      const strip = holder.firstElementChild;
      const {width, height} = frames[0];
      strip.width = width * 3;
      strip.height = Math.ceil(height * .62);
      const portrait = strip.getContext("2d");
      frames.slice(0, 3).forEach((frame, i) => portrait.drawImage(frame || frames[0], i * width, 0));
    }
    reactionFaces.forEach((canvas, i) => {
      const frame = frames[3+i];
      delete canvas.dataset.ready;
      if (!frame) return;
      canvas.width = frame.width;
      canvas.height = Math.ceil(frame.height * .62);
      canvas.getContext("2d").drawImage(frame, 0, 0);
      canvas.dataset.ready = "true";
    });
    updateReaction();
    standby.classList.add("has-wad");
    return true;
  } catch { /* Optional artwork: keep the base colors and interface. */ }
}
