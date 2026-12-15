// Adapted from device.js and fwmeta.js in OpenGP5 Launchpad. See licenses/OpenGP5-MIT.txt.
// The caller opens a Web MIDI link in application mode and closes it after the transfer.
import {buildSysex, CLASS_CMD, parseSysex} from "../vendor/gp5flash.js";
import {parseMeta} from "../vendor/catalog.js";
const le32 = v => [v & 255, (v >>> 8) & 255, (v >>> 16) & 255, v >>> 24];
const u32 = (b, i) => new DataView(b.buffer, b.byteOffset, b.length).getUint32(i, true);
const firmwareError = "Connect a GP-5 running the current VALEDOOM firmware.";

export async function command(link, op, args = [], timeout = 1000) {
  link.flush();
  await link.send(buildSysex(CLASS_CMD, 0, [0x7e, op, ...args]));
  const end = performance.now() + timeout;
  while (performance.now() < end) {
    const raw = await link.recv(Math.max(0, end - performance.now()));
    if (!raw) break;
    const msg = parseSysex(raw);
    if (!msg?.ok || msg.cls !== CLASS_CMD || msg.index !== 0 || msg.len !== msg.payload.length) continue;
    const reply = msg.payload;
    if (reply[0] !== 0x7e || reply[1] !== op) continue;
    if (op === 0x10 && (reply.length !== 3 || reply[2] > 1)) throw Error("Invalid write acknowledgement.");
    if (op === 0x11) {
      if (reply.length !== 3 + reply[2] * 2) throw Error("Incomplete statistics reply.");
    } else if (reply[2] !== 1) {
      if (op === 0x10) throw Error("Write refused. Open the pedal menu and read data again.");
      throw Error(op === 0x16 ? firmwareError : "The GP-5 refused the MIDI command.");
    }
    return reply.subarray(3);
  }
  throw Error("No response from the GP-5. Check the USB connection.");
}

// 7E 0D reports the *platform* version. Only 7E 16 carries the firmware version.
export async function readPlatform(link) {
  const id = await command(link, 0x0d);
  if (id.length < 4 || id.at(-1) !== 0) throw Error(firmwareError);
  return {version:id.subarray(0, 3).join("."), name:new TextDecoder().decode(id.subarray(3, -1))};
}

export async function readValedoomVersion(link, platform) {
  if ((platform ?? await readPlatform(link)).name !== "valedoom") throw Error(firmwareError);
  let block;
  for (let offset = 0; !block || offset < block.length; offset += 48) {
    const data = await command(link, 0x16, [offset & 255, offset >> 8]);
    const total = data[0] | (data[1] << 8);
    if (total < 16 || total % 4 || data.length !== 2 + Math.min(48, total - offset)) throw Error(firmwareError);
    block ??= new Uint8Array(total);
    if (block.length !== total) throw Error(firmwareError);
    block.set(data.subarray(2), offset);
  }
  const meta = parseMeta(block);
  if (u32(block, 8) + 16 !== block.length || meta?.id !== "valedoom" || typeof meta.version !== "string")
    throw Error(firmwareError);
  if (!/^\d+\.\d+\.\d+(-[0-9A-Za-z.-]+)?$/.test(meta.version)) throw Error(firmwareError);
  return meta.version;
}

export async function read(link, addr, length) {
  const bytes = new Uint8Array(length);
  for (let i = 0; i < length; i += 64) {
    const n = Math.min(64, length - i);
    const part = await command(link, 0x05, [...le32(addr + i), n]);
    if (part.length !== n) throw Error("Incomplete data from the GP-5.");
    bytes.set(part, i);
  }
  return bytes;
}
