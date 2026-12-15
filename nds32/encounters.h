/* A compact spawn descriptor shares the tile word with the idle facing or
   the final arena spawn order. Teleport destinations keep an unmodified yaw. */
static int waiting_actor(unsigned i)
{
    int tile = spawns[i].tile;
    return tile < 0 && level_ticks < ((unsigned)(tile + 32768) >> 11) * 400;
}

/* Reuse the final arena's spawn slots. A living monster is never replaced,
   and a checkpoint retains the same order via the level clock. */
static void arena_wave(void)
{
    if (!wave_count || level_ticks % 400) return;
    unsigned order = 1 + (level_ticks / 400 - 1) % wave_count;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        const Spawn *s = &spawns[i];
        if (((unsigned)(s->tile + 32768) >> 11) != order) continue;
        if (level_ticks > wave_count * 400) {
            if (alive[i] || !spawn_enabled(s)) return;
            positions[i] = (Position){s->x, s->y, s->sector & 4095};
            strength[i] = monster_health(s->imp);
            alive[i] = 1;
            if (kills > 0) kills--;
        }
        if (alive[i] == 1) {
            spark(s->x, s->y, floors[positions[i].sector] + 28, 196);
            audio_effect(TELEPORT);
        }
        return;
    }
}

/* One reverse breadth-first search shared by all pursuers. Each visited
   sector stores a crossing point just beyond its portal toward the player. */
static void route_pursuers(void)
{
    route_count = 1;
    pursuit[0].sector = player.sector;
    for (unsigned i = 0; i < route_count; i++) {
        int owner = pursuit[i].sector;
        const Sector *s = &sectors[owner];
        for (int j = s->first; j < s->first + s->count; j++) {
            const Edge *e = edge_at(j);
            int next = e->neighbor;
            if (e->length < 8 || !open_portal(owner, e) ||
                floors[owner] - floors[next] > 24 || ceilings[owner] - floors[next] < 48) continue;
            unsigned n = 0;
            while (n < route_count && pursuit[n].sector != next) n++;
            if (n < route_count) continue;
            pursuit[n] = (Position){e->x + e->dx / 2 + e->dy * 4 / e->length,
                                  e->y + e->dy / 2 - e->dx * 4 / e->length, next};
            if (++route_count == COUNT(pursuit)) return;
        }
    }
}

static int target_visible(unsigned i, float dx, float dy)
{
    if (waiting_actor(i)) return 0;
    int target = positions[i].sector;
    if (spawns[i].imp != 88) return visible(dx, dy, target);

    /* A horizontal shot can clear the low aperture in MAP30 even though
       it is too narrow for the player. Follow the actual portal heights. */
    int sector = player.sector;
    int z = player_height() + 41;
    float after = 0;
    for (unsigned j = 0; j < 64; j++) {
        Hit h = boundary(&player, sector, dx, dy, after);
        if (!h.edge || h.distance >= 1) return sector == target;
        sector = h.edge->neighbor;
        if (sector < 0 || z <= floors[sector] || z >= ceilings[sector]) return 0;
        after = h.distance;
    }
    return 0;
}

static void last_boss(int kind)
{
    if (kind != 7 && kind != 16 && kind != 67 && kind != 68 && kind != 72 &&
        kind != 88 && kind != 3003) return;
    for (unsigned i = 0; i < SPAWN_COUNT; i++)
        if (spawns[i].imp == kind && alive[i] == 1) return;

    const char *map = MAP_LABEL(map_index);
    Edge trigger = {.tag = 666, .action = 38};
    if ((kind == 3003 && label_is(map, "E1M8")) ||
        (kind == 16 && label_is(map, "E2M8")) ||
        (kind == 7 && label_is(map, "E3M8")) ||
        (kind == 88 && label_is(map, "MAP30"))) {
        finished = 1;
        column = 0;
    } else if (kind == 72 || (kind == 16 && label_is(map, "E4M6"))) {
        open_tagged_doors(&trigger);
    } else if ((kind == 67 && label_is(map, "MAP07")) ||
               (kind == 7 && label_is(map, "E4M8"))) {
        activate_floor(&trigger, 1);
    } else if (kind == 68 && label_is(map, "MAP07")) {
        /* Raise the central step far enough to reach the exit switch. */
        for (unsigned i = 0; i < SECTOR_COUNT; i++)
            if (sectors[i].tag == 667) move_floor(i, floors[i] + 16, 1, 0);
    }
}

static int extra_poses(const Spawn *s)
{
    int kind = s->imp;
    return s->tile >= 2048 && (kind == 3001 || kind == 3004 || kind == 9 ||
                              kind == 3002 || kind == 58 || kind == 65);
}

static int side_pose(unsigned i, float x, float y, float *u, int pose)
{
    /* Axes of the eight WAD start angles. Side tiles mirror to face left. */
    static const int8_t axis[] = {7, 5, 0, -5, -7, -5, 0, 5, 7, 5};
    unsigned yaw = ((unsigned)spawns[i].tile >> 11) - 1;
    if (yaw >= 8) return pose;
    int dx = axis[yaw], dy = -axis[yaw + 2];
    if (last_step[i]) {
        dx = (last_step[i] >> 4) - 4;
        dy = (last_step[i] & 15) - 4;
    } else if (noticed[i >> 3] & (1u << (i & 7))) return pose;
    float dot = x * dx + y * dy, cross = x * dy - y * dx;
    if (fabsf(cross) <= fabsf(dot)) return dot < 0 ? pose : 11;
    if (cross < 0) *u = 31 - (int)*u;
    return (pose & 1) && extra_poses(&spawns[i]) ? 12 : 10;
}
