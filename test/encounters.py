"""Check map-specific arena triggers and traversal against local retail IWADs.

Run python3 test/encounters.py /path/to/iwads on Linux.
"""
import ctypes
from pathlib import Path
import sys
import tempfile

import asset_codecs

assets = asset_codecs.assets

HARNESS = r"""
static void defeat_group(int kind)
{
    int count = 0;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (spawns[i].imp != kind || alive[i] != 1) continue;
        assert(!finished);
        damage_actor(i, 100);
        count++;
    }
    assert(count > 0);
}

static int changed(int tag)
{
    for (unsigned i = 0; i < SECTOR_COUNT; i++)
        if (sectors[i].tag == tag && (saved_floor(i) != sectors[i].floor ||
                                     door_top[i] != sectors[i].ceiling)) return 1;
    return 0;
}

static void fire_rocket(void)
{
    now += 1000;
    unsigned ammo = rockets;
    shoot();
    Shot *rocket = &shots[ENEMY_SHOTS];
    assert(rocket->life && rocket->fireball == LAUNCHER && rockets == ammo - 1);
    while (rocket->life) advance_shot(rocket);
    projectile_impact(rocket);
}

static unsigned find_enemy(int kind)
{
    for (unsigned i = 0; i < SPAWN_COUNT; i++)
        if (spawns[i].imp == kind && alive[i] == 1) return i;
    assert(0);
    return 0;
}

static void check_pursuit(void)
{
    route_pursuers();
    assert(route_count && route_count <= COUNT(pursuit));
    assert(pursuit[0].sector == player.sector);
    for (unsigned j = 1; j < route_count; j++) {
        int n = pursuit[j].sector, connected = 0;
        for (unsigned i = 0; i < j; i++) {
            int parent = pursuit[i].sector;
            assert(n != parent);
            const Sector *s = &sectors[n];
            for (int k = s->first; k < s->first + s->count; k++) {
                const Edge *e = edge_at(k);
                if (e->neighbor == parent && can_step(n, e, floors[n])) connected = 1;
            }
        }
        assert(connected);
    }
}

static void check_infighting(void)
{
    unsigned victim = find_enemy(67), sender = find_enemy(68);
    Position p = positions[victim];
    positions[sender] = (Position){p.x + 96, p.y, p.sector};
    Shot shot = {p.x, p.y, floors[p.sector] + 36, 0, 0, 0, p.sector, 40, 1, sender + 1};
    advance_shot(&shot);
    assert(!shot.life && attacker == (int)victim && rival == (int)sender);
    launch(attacker);
    assert(shots[0].sender == attacker + 1 && shots[0].dx > 0);
}

static void check_wave(void)
{
    assert(wave_count == 13);
    int mixed = 0;
    for (unsigned i = 0; i < SPAWN_COUNT; i++)
        if (spawns[i].tile < 0 && spawns[i].imp == 66) mixed++;
    assert(mixed == 3);
    unsigned first = find_enemy(3001);
    level_ticks = 399;
    assert(waiting_actor(first));
    level_ticks++;
    arena_wave();
    assert(!waiting_actor(first));
    damage_actor(first, 100);
    alive[first] = 0;
    positions[first].x++;
    level_ticks += 400 * wave_count;
    arena_wave();
    assert(alive[first] == 1 && positions[first].x == spawns[first].x && kills == 0);
    positions[first].x++;
    level_ticks += 400 * wave_count;
    arena_wave();
    assert(positions[first].x != spawns[first].x);
}

static void check_revive(void)
{
    unsigned skull = find_enemy(3006), parent = find_enemy(71);
    Position p = positions[parent];
    player.x = p.x + 128;
    player.y = p.y;
    player.sector = p.sector;
    damage_actor(skull, 100);
    alive[skull] = 0;
    launch(parent);
    assert(alive[skull] && !kills && positions[skull].x == p.x && positions[skull].y == p.y);
    unsigned imp = find_enemy(3001);
    float u = 8;
    last_step[imp] = 0x84;
    assert(side_pose(imp, 128, 0, &u, 0) == 11);
    assert(side_pose(imp, 0, 128, &u, 1) == 12);
    assert(side_pose(imp, -128, 0, &u, 1) == 1);
}

static void check_blue_key(void)
{
    /* MAP06: approach the lift from the east and ride it back to the top. */
    options |= GOD;
    player.x = 528;
    player.y = 640;
    player.sector = 17;
    angle = 180;
    face();
    play(FORWARD, 32);
    assert(player.sector == 122 && floors[122] < 40);
    play(QUIET, 810);
    assert(floors[122] == 40 && !(keys & 1));

    /* A running start must carry the player over the pit to the key. */
    angle = 270;
    face();
    play(RUN, 83);
    assert(player.sector == 120);
    /* Other skill levels place the blue card elsewhere. */
    if (difficulty == NORMAL) assert(keys & 1);
    options &= ~GOD;
}

static void check_finale(void)
{
    const char *map = MAP_LABEL(map_index);
    result_start = 0xffffff80u;
    last_frame = result_start;
    if (!((map[0] == 'E' && map[3] == '8') || label_is(map, "MAP30"))) {
        assert(result_row() == 0);
        return;
    }
    assert(result_row() == -1);
    exit_map = next_map();
    int code = map_code(map_index);
    memset(progress.done, 0, sizeof progress.done);
    progress.done[code/10] |= 1u << (code%10);
    last_frame += 1000;
    unsigned lit = 0;
    for (column = 0; column < WIDTH; column += STRIP) {
        menu_background();
        draw_intermission();
        for (int i = 0; i < STRIP; i++)
            if (strip[54][i] == MENU_ORANGE) lit++;
    }
    column = 0;
    assert(lit == 10); /* One cleared map in each test episode or selection. */
    last_frame = result_start + SUMMARY_MS;
    for (int row = 0; row < 4; row++) {
        assert(result_row() == row);
        last_frame += RESULT_ROW_MS;
    }
    assert(result_row() == -1);
}

void check_encounter(int index, int skill, int boss)
{
    map_index = index;
    difficulty = skill;
    restart();
    if (label_is(MAP_LABEL(index), "MAP06")) {
        check_blue_key();
        return;
    }
    check_finale();
    check_pursuit();
    if (!boss) {
        assert(route_count > 1);
        check_revive();
    } else if (boss == 67) {
        check_infighting();
        restart();
        defeat_group(67);
        assert(!finished && changed(666) && !changed(667));
        defeat_group(68);
        assert(!finished && changed(667));
    } else if (boss == 88) {
        check_wave();
        restart();
        int found = 0;
        for (unsigned i = 0; i < SPAWN_COUNT; i++) {
            if (spawns[i].imp != 88) continue;
            /* The shot through the central aperture is height-sensitive. */
            player.x = 2880;
            player.y = 832;
            player.sector = 12;
            assert(!target_visible(i, 0, 816));
            angle = 90;
            face();
            selected_slot = LAUNCHER;
            arsenal = 1u;
            rockets = 5;
            fire_rocket();
            assert(!finished && strength[i] == monster_health(88));
            Edge trigger = {.action = 140, .tag = 2};
            assert(activate_floor(&trigger, 0));
            for (int j = 0; j < 600 && floors[12] < 359; j++) tick_platforms();
            assert(target_visible(i, 0, 816));
            while (!finished && rockets) fire_rocket();
            found++;
        }
        assert(found);
        assert(finished);
    } else {
        defeat_group(boss);
        if (boss == 72 || MAP_LABEL(index)[1] == '4')
            assert(!finished && changed(666));
        else
            assert(finished);
    }
}
"""


def main(folder):
    with tempfile.TemporaryDirectory() as tmp:
        original = asset_codecs.HARNESS
        try:
            asset_codecs.HARNESS += HARNESS
            library = asset_codecs.build_decoder(Path(tmp))
        finally:
            asset_codecs.HARNESS = original
        if not library.reserve_flash(assets.STORAGE_START - assets.APP_START):
            sys.exit("Unable to reserve the GP-5 flash address range on this host")
        library.check_encounter.restype = None
        for filename, groups in (
            ("DOOM.WAD", {"E1M8": 3003, "E2M8": 16, "E3M8": 7, "E4M6": 16, "E4M8": 7}),
            ("DOOM2.WAD", {"MAP06": 0, "MAP07": 67, "MAP25": 0, "MAP30": 88, "MAP32": 72}),
        ):
            names, payload = assets.pack_assets((folder / filename).read_bytes(), selected_maps=groups)
            assert names == list(groups)
            ctypes.memmove(assets.ASSET_BASE, payload, len(payload))
            for index, name in enumerate(names):
                print(name, flush=True)
                for skill in range(5):
                    library.check_encounter(index, skill, groups[name])


if __name__ == "__main__":
    main(Path(sys.argv[1]))
