// Run after ./src/build.sh test has generated the native level.inc and audio.inc.
// Exercise both processors via OpenGP5's emulator.
import assert from "node:assert/strict";
import {execFileSync} from "node:child_process";
import {existsSync, mkdtempSync, readFileSync, rmSync, writeFileSync} from "node:fs";
import {tmpdir} from "node:os";
import {join, resolve} from "node:path";
import {fileURLToPath} from "node:url";
import test from "node:test";
const root = fileURLToPath(new URL("../", import.meta.url));
const simulator = resolve(root, process.env.OPENGP5 || "opengp5", "tools/simulate.py");
const built = ["audio", "level"].every(name => existsSync(join(root, "build", name + ".inc")));

test("EFFECTS switches presets, bypasses both processors and restores saved choices",
    {skip: !built && "Run ./src/build.sh test to generate local game data first"}, t => {
  const temp = mkdtempSync(join(tmpdir(), "gp5-fx-"));
  t.after(() => rmSync(temp, {recursive: true, force: true}));
  const input = join(temp, "guitar.wav"), output = join(temp, "pedal.wav");
  const controls = join(temp, "controls.txt");
  // Two seconds of a 300 Hz sine at the pedal sample rate.
  const wave = Buffer.alloc(44 + 2 * 48000 * 2);
  wave.write("RIFF");
  wave.writeUInt32LE(wave.length - 8, 4);
  wave.write("WAVEfmt ", 8);
  wave.writeUInt32LE(16, 16);
  wave.writeUInt16LE(1, 20);
  wave.writeUInt16LE(1, 22);
  wave.writeUInt32LE(48000, 24);
  wave.writeUInt32LE(96000, 28);
  wave.writeUInt16LE(2, 32);
  wave.writeUInt16LE(16, 34);
  wave.write("data", 36);
  wave.writeUInt32LE(wave.length - 44, 40);
  for (let i=0; i<96000; i++) wave.writeInt16LE(Math.round(1800 * Math.sin(i * Math.PI / 80)),44+2*i);
  writeFileSync(input, wave);

  function play(seconds, events) {
    writeFileSync(controls, `
      0.01 para turn 3
      0.02 para click
      0.03 para turn 1
      0.04 para click
    ` + events);
    execFileSync("python3", ["-B", simulator, root, "--check", "--script", controls, "--in", input,
      "--seconds", String(seconds), "--out", output, "--shots", join(temp, "shots"),
      "--store", join(temp, "settings")],
      {cwd: root, stdio: "pipe", env: {...process.env, UBSAN_OPTIONS: "halt_on_error=1:print_stacktrace=1"}});
    const wav = readFileSync(output);
    assert.equal(wav.readUInt32LE(24), 48000);
    // Compare steady-state peaks across 12 full periods of a 300 Hz tone.
    return seconds => {
      let peak = 0;
      const start = 44 + 6 * Math.round(seconds * 48000);
      for (let i = 0; i < 1920; i++) peak = Math.max(peak, Math.abs(wav.readIntLE(start + 6 * i, 3)));
      return peak;
    };
  }
  const peak = play(1.7, `
    0.20 para click
    0.25 para turn 1
    0.45 para click
    1.05 para turn -1
    1.10 para click
    1.32 para click
  `);
  const stock = peak(0.13), selected = peak(0.77);
  assert(stock > 10000 && selected > 10000 && selected !== stock);
  assert.equal(peak(1.22), 1800 * 256, "bypass should pass dry input unchanged");
  assert(Math.abs(peak(1.62) / selected - 1) < 0.005, "resume from bypass");
  const restored = play(0.8, `
    0.21 para click
    0.26 para turn -1
    0.42 para click
  `);
  assert(Math.abs(restored(0.15) / selected - 1) < 0.005, "stored preset after restart");
  assert(Math.abs(restored(0.72) / stock - 1) < 0.005, "return to original preset");
});
