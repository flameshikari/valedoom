// Run from speedrun.py with --wasm. Exercise the same public API as preview.js.
import assert from "node:assert/strict";
import {readFileSync} from "node:fs";

const [wasm, image, base, ...maps] = process.argv.slice(2);
const {instance} = await WebAssembly.instantiate(readFileSync(wasm));
const game = instance.exports;
new Uint8Array(game.memory.buffer, Number(base)).set(readFileSync(image));
const map = () => new TextDecoder().decode(
  new Uint8Array(game.memory.buffer, game.active_map_name(), 6)
).split("\0")[0];
const profile = () => Array.from(new Uint32Array(game.memory.buffer, game.preview_profile(), 18));

game.fw_init();
if (game.guitar_tools_active()) game.preview_back();
assert.ok(game.preview_in_menu());
const original = profile();
game.preview_turn(5);
game.preview_confirm();
assert.equal(game.preview_in_menu(), 0);
for (let index = 0; index < maps.length; index++) {
  const name = maps[index];
  assert.equal(map(), name);
  // Demo input must override held keys and survive browser checkpoint events.
  for (let ticks = 0; ticks <= 60000; ticks += 20) {
    for (let t = 0; t < 20; t++) game.tick(3, t === 0, 1 << 5);
    if (ticks % 100 === 0) game.frame(1, 0);
    if (ticks % 1700 === 0) game.preview_checkpoint();
    assert.equal(game.preview_in_menu(), 0, `Replay left the game at ${name}`);
    if (map() !== name) break;
  }
  assert.equal(map(), maps[(index + 1) % maps.length]);
}
game.preview_back();
assert.ok(game.preview_in_menu());
assert.deepEqual(profile(), original);
console.log(`WebAssembly replayed ${maps.length} maps and returned to the menu`);
