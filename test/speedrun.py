"""Run native speedrun demos on Linux with python3 test/speedrun.py /path/to/iwads."""
from contextlib import redirect_stdout
import ctypes
import io
from pathlib import Path
import argparse
import subprocess
import tempfile

import asset_codecs

assets = asset_codecs.assets

HARNESS = r"""
static void enter_speedrun(void)
{
    assert(menu);
    fw_para_turn(MAIN_SPEEDRUN - selected_map);
    assert(!strcmp(menu_item(selected_map), "TAS"));
    fw_para_down();
    fw_para_up();
    assert(demo.active && !menu && map_index == 0);
    assert(demo.rate == 2 && game_skill() == NORMAL && !god_mode());
    assert(!keys && health == 100 && !armor);
}

static void render_demo(void)
{
    int more = fw_draw(1);
    while (more) more = fw_draw(0);
}

int test_speedrun(void)
{
    fw_init();
    if (fx_menu || tuner_active()) toggle_menu();
    difficulty = EXPERT;
    options = BOOT_MENU | GOD;
    /* Enter from an existing game with a checkpoint and nonzero stats. */
    fw_para_turn(MAIN_LEVELS - selected_map);
    fw_para_down();
    fw_para_up();
    fw_para_turn(MAP_COUNT - 1);
    fw_para_down();
    fw_para_up();
    play(FORWARD, 9);
    stats[ST_PICKUPS] = 123;
    toggle_menu();
    assert(map_index == MAP_COUNT - 1 && checkpoint_size > SAVE_HEADER);
    Progress saved = progress;
    uint32_t previous[ST_COUNT];
    memcpy(previous, stats, sizeof previous);
    unsigned saves = checkpoint_writes, updates = writes, config = settings_writes;
    enter_speedrun();
    fw_para_turn(-3);
    play(QUIET, 1);
    assert(demo.rate == 1 && demo.ticks == 1);
    fw_para_turn(5);
    play(QUIET, 1);
    assert(demo.rate == 3 && demo.ticks == 4);
    hurt_player(10);
    assert(health == 90);
    /* Foot and PARA remain responsive and injected notes cannot steer. */
    fw_para_down();
    fw_para_up();
    assert(map_index == 1 % MAP_COUNT);
    fw_foot_down();
    fw_foot_up();
    assert(!demo.active && menu);
    enter_speedrun();
    fw_para_turn(-1);
    struct Finish {
        unsigned ticks;
        int hp, keys, kills;
    } results[MAP_COUNT];
    int errors = 0;
    for (int i = 0; i < MAP_COUNT; i++) {
        assert(demo.active && map_index == i && !menu && !finished);
        assert(!keys && health == 100 && !armor && !shield_ticks);
        uint32_t start = demo.ticks;
        unsigned blocked = 0, longest = 0;
        render_demo();
        while (!finished && !demo.failed && demo.ticks - start < 60000) {
            input_note = TURN_RIGHT;
            input_attack = 1;
            plucks++;
            now += 9 + demo.ticks % 3;
            float x = player.x, y = player.y;
            int z = player_height();
            fw_tick();
            if ((demo.note == RUN || demo.note == FORWARD) &&
                x == player.x && y == player.y && z == player_height()) blocked++;
            else blocked = 0;
            if (blocked > longest) longest = blocked;
            if (!(demo.ticks % 1000)) render_demo();
        }
        render_demo();
        printf("%s %s %.2fs hp=%d keys=%d blocked=%u at %.0f %.0f sector %d\n",
               MAP_LABEL(i), finished ? "EXIT" : "FAILED", (demo.ticks-start)/100.,
               health, keys, longest, player.x, player.y, player.sector);
        fflush(stdout);
        assert(longest <= 1);
        results[i] = (struct Finish){demo.ticks, health, keys, kills};
        if (!finished || demo.failed || health <= 0) {
            errors++;
            demo_next(); /* Report all divergences even if one route breaks. */
        } else play(QUIET, i+1 == MAP_COUNT ? 200 : 60);
    }
    assert(demo.active && !demo.ticks && map_index == 0);
    /* Faster playback must reach the same exits on the same ticks, even
       when the physical clock advances at a different rate. */
    for (int rate = 2; !errors && rate <= 3; rate++) {
        fw_para_turn(1);
        assert(demo.rate == rate);
        unsigned calls = 0;
        for (int i = 0; i < MAP_COUNT; i++) {
            assert(map_index == i && !finished);
            while (!finished && !demo.failed && demo.ticks < results[i].ticks) {
                play(QUIET, 1);
                calls++;
            }
            assert(finished && !demo.failed && demo.ticks == results[i].ticks);
            assert(health == results[i].hp && keys == results[i].keys && kills == results[i].kills);
            play(QUIET, i+1 == MAP_COUNT ? 200 : 60);
        }
        assert(demo.active && !demo.ticks && map_index == 0);
        printf("%dx verified %u levels in %u playback ticks excluding transitions\n",
               rate, (unsigned)MAP_COUNT, calls);
    }
    /* Malformed data must abort to the menu, never earn a clear. */
    demo.end = demo.cursor;
    play(QUIET, 301);
    assert(menu && !demo.active && map_index == MAP_COUNT - 1);
    sync_plucks();
    assert(!memcmp(&saved, &progress, sizeof saved));
    assert(!memcmp(previous, stats, sizeof previous));
    assert(writes == updates && settings_writes == config && saves == checkpoint_writes);
    assert(difficulty == EXPERT && options == (BOOT_MENU | GOD));
    fw_para_turn(MAIN_PLAY - selected_map);
    fw_para_down();
    fw_para_up();
    assert(!menu && !demo.active && map_index == MAP_COUNT - 1);
    assert(player.x == saved.x && player.y == saved.y && keys == (saved.keys & 7));
    return errors;
}
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folder", type=Path)
    parser.add_argument("--wasm", type=Path, help="also check a compiled preview.wasm in Node")
    args = parser.parse_args()
    asset_codecs.HARNESS += HARNESS
    failures = 0
    with tempfile.TemporaryDirectory() as tmp:
        reader = asset_codecs.build_decoder(Path(tmp))
        if not reader.reserve_flash(assets.STORAGE_START - assets.APP_START):
            raise RuntimeError("Cannot map flash on this host")
        for game, selection in (
            ("DOOM", None), ("DOOM2", None), ("DOOM", ["E1M2", "E3M9", "E4M8"])
        ):
            with redirect_stdout(io.StringIO()):
                names, payload = assets.pack_assets(
                    (args.folder / f"{game}.WAD").read_bytes(), selected_maps=selection
                )
            if selection:
                assert names == selection
            else:
                assert len(names) == (36 if game == "DOOM" else 32)
            ctypes.memmove(assets.ASSET_BASE, payload, len(payload))
            failures += reader.test_speedrun()
            if args.wasm:
                image = Path(tmp) / "campaign.dat"
                image.write_bytes(payload)
                subprocess.run([
                    "node", Path(__file__).with_suffix(".mjs"), args.wasm,
                    image, str(assets.ASSET_BASE), *names,
                ], check=True)
    if failures:
        raise SystemExit(f"{failures} replays failed")


if __name__ == "__main__":
    main()
