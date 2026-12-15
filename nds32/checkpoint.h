/* VDP1 / VDP2 share a 28-byte level-entry record with older builds.
   A mid-level save appends the player, a removal bitmap, changed sectors
   and as many moved or wounded actors as fit in one atomic store record. */
typedef struct {
    /* Codes 0–79 fit eight groups. Reuse the two previously unused words. */
    uint16_t done[8];
    uint16_t cells;
    uint8_t rockets, arsenal;
    uint8_t next, health, armor, blue, bullets, shells, shotgun, chain;
    uint32_t layout;
    float x, y;
    uint16_t sector, angle, kills, streak;
    uint8_t keys, damaged;
    uint16_t changes;
    uint8_t data[GP5_STORE_MAX - 52];
} Progress;
enum {
    HAS_MOVERS = 0x8000, HAS_HEIGHT = 0x4000, HAS_SWITCHES = 0x2000, ENTRY_SIZE = 28, SAVE_HEADER = 52,
    HAS_EXPLORATION = 128, HAS_MAP = 64, HAS_TIMERS = 32
};
_Static_assert(sizeof(Progress) == GP5_STORE_MAX, "checkpoint size");
static Progress progress;
static int resume_map, save_failed;
static uint32_t progress_owner, saved_hash, checkpoint_time;
static unsigned progress_size;

static int map_code(int index)
{
    const char *name = MAP_LABEL(index);
    return name[0] == 'E' ? (name[1]-'0')*10 + name[3]-'0' : (name[3]-'0')*10 + name[4]-'0';
}

static uint32_t fingerprint(uint32_t hash, const void *data, unsigned size)
{
    const uint8_t *bytes = data;
    for (unsigned i = 0; i < size; i++) hash = (hash ^ bytes[i]) * 16777619u;
    return hash;
}

static uint32_t map_layout(void)
{
    /* A sprite atlas can change without altering the identity of an actor.
       Keep the geometry and actor order in the hash, excluding visual IDs. */
    uint32_t hash = 2166136261u;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        hash = fingerprint(hash, &spawns[i], 6);
        hash = fingerprint(hash, &spawns[i].imp, sizeof spawns[i].imp);
    }
    for (unsigned i = 0; i < SECTOR_COUNT; i++) {
        hash = fingerprint(hash, &sectors[i], 8);
        hash = fingerprint(hash, &sectors[i].tag, sizeof sectors[i].tag);
    }
    return hash;
}

static uint32_t legacy_layout(void)
{
    uint32_t hash = fingerprint(2166136261u, spawns, SPAWN_COUNT * sizeof(Spawn));
    return fingerprint(hash, sectors, SECTOR_COUNT * sizeof(Sector));
}

static void progress_load(void)
{
    progress_owner = MAP_LABEL(0)[0] == 'E' ? 0x56445031u : 0x56445032u;
    resume_map = -1;
    saved_hash = 0;
    progress_size = gp5_store_load(progress_owner, &progress, sizeof progress);
    if (progress_size != ENTRY_SIZE && (progress_size < SAVE_HEADER || progress_size > sizeof progress)) {
        for (unsigned i = 0; i < ENTRY_SIZE; i++) ((uint8_t *)&progress)[i] = 0;
        progress_size = 0;
        return;
    }
    saved_hash = fingerprint(progress_owner, &progress, progress_size);
    if (!progress.next || !progress.health) return;
    for (int i = 0; i < MAP_COUNT; i++)
        if (map_code(i) + 1 == progress.next) { resume_map = i; break; }
}

static void save_inventory(int index)
{
    progress.next = index < 0 ? 0 : map_code(index) + 1;
    progress.health = health;
    progress.armor = armor;
    /* Keep the 28-byte entry compatible with old saves. */
    progress.blue = blue_armor | (backpack << 1) | ((bullets >> 8) << 2);
    progress.cells = cells;
    progress.rockets = rockets;
    progress.arsenal = arsenal;
    progress.bullets = bullets;
    progress.shells = shells;
    progress.shotgun = has_shotgun;
    progress.chain = chaingun;
}

static void save_progress(unsigned size)
{
    progress_size = size;
    checkpoint_time = gp5_ms();
    uint32_t hash = fingerprint(progress_owner, &progress, size);
    save_failed = hash != saved_hash && gp5_store_save(progress_owner, &progress, size);
    if (!save_failed) saved_hash = hash;
}

static void put_word(unsigned offset, unsigned value)
{
    progress.data[offset] = value;
    progress.data[offset + 1] = value >> 8;
}

static unsigned get_word(unsigned offset)
{
    return progress.data[offset] | progress.data[offset + 1] << 8;
}

static void save_checkpoint(void)
{
    if (menu || !health || finished) return;
    save_inventory(map_index);
    progress.layout = map_layout();
    progress.x = player.x;
    progress.y = player.y;
    progress.sector = player.sector;
    progress.angle = (angle + 360) % 360;
    progress.kills = kills;
    progress.streak = streak;
    progress.keys = keys | (selected_slot << 3);
    progress.damaged = damaged | (spawn_mask << 1) | (berserk << 4);
    progress.changes = 0;
    unsigned n = (SPAWN_COUNT + 7) / 8;
    for (unsigned i = 0; i < n; i++) progress.data[i] = 0;
    for (unsigned i = 0; i < SPAWN_COUNT; i++)
        if (alive[i] != 1) progress.data[i >> 3] |= 1u << (i & 7);
    for (unsigned i = 0; i < SECTOR_COUNT; i++) {
        int floor = saved_floor(i);
        if (door_top[i] == sectors[i].ceiling && floor == sectors[i].floor) continue;
        if (n + 6 > sizeof progress.data) {
            /* Never return to a position behind an unsaved door. */
            checkpoint_time = gp5_ms();
            save_failed = 1;
            return;
        }
        put_word(n, i);
        put_word(n + 2, floor);
        put_word(n + 4, door_top[i]);
        n += 6;
        progress.changes++;
    }
    /* Geometry takes priority if a large map fills the store record. */
    unsigned bytes = (SECTOR_COUNT + 7) / 8;
    if (n + 12 + bytes <= sizeof progress.data) {
        progress.damaged |= HAS_EXPLORATION | HAS_TIMERS | (full_map ? HAS_MAP : 0);
        put_word(n, level_ticks);
        put_word(n + 2, level_ticks >> 16);
        put_word(n + 4, suit_ticks);
        put_word(n + 6, vision_ticks);
        put_word(n + 8, shield_ticks);
        put_word(n + 10, cloak_ticks);
        n += 12;
        for (unsigned i = 0; i < bytes; i++) progress.data[n++] = explored[i];
    }
    /* A player straddling a gap may be well above the floor of its sector. */
    if (eye_offset > 0 && n + 2 <= sizeof progress.data) {
        progress.changes |= HAS_HEIGHT;
        put_word(n, eye_offset);
        n += 2;
    }
    /* The base geometry always describes a safe stop. If room permits,
       append the exact in-flight state before the variable actor list. */
    unsigned movers = timed_count + active_platforms + press_count;
    if (movers && n + 1 + movers * 10 <= sizeof progress.data) {
        progress.changes |= HAS_MOVERS;
        progress.data[n++] = movers;
        for (unsigned i = 0; i < movers; i++, n += 10) {
            unsigned sector, type, top, target, flags;
            if (i < timed_count) {
                const TimedDoor *d = &timed_doors[i];
                sector = d->sector;
                type = 0;
                top = d->top;
                target = door_top[sector];
                flags = d->wait;
            } else if (i < timed_count + active_platforms) {
                const Platform *p = &platforms[i - timed_count];
                sector = p->sector;
                type = 1;
                top = p->home;
                target = p->target;
                flags = p->wait | (p->speed << 8);
            } else {
                const Press *p = &presses[i - timed_count - active_platforms];
                sector = p->sector;
                type = 2;
                top = target = p->top;
                flags = (uint8_t)p->speed | (p->repeat << 8);
            }
            put_word(n, sector | (type << 12));
            put_word(n + 2, type == 1 ? floors[sector] : ceilings[sector]);
            put_word(n + 4, top);
            put_word(n + 6, target);
            put_word(n + 8, flags);
        }
    }
    unsigned switches = 0;
    for (unsigned i = 0; i < sizeof pressed; i++) switches |= pressed[i];
    if ((switches || light_count) && n + 1 + sizeof pressed + 3 * light_count <= sizeof progress.data) {
        progress.changes |= HAS_SWITCHES;
        progress.data[n++] = light_count;
        for (unsigned i = 0; i < sizeof pressed; i++) progress.data[n++] = pressed[i];
        for (unsigned i = 0; i < light_count; i++) {
            put_word(n, lighting[i].tag);
            progress.data[n + 2] = lighting[i].level;
            n += 3;
        }
    }
    for (unsigned i = 0; i < SPAWN_COUNT && n + 9 <= sizeof progress.data; i++) {
        if (alive[i] != 1 || !(noticed[i >> 3] & (1u << (i & 7)))) continue;
        put_word(n, i);
        put_word(n + 2, positions[i].x);
        put_word(n + 4, positions[i].y);
        put_word(n + 6, positions[i].sector);
        progress.data[n + 8] = strength[i];
        n += 9;
    }
    save_progress(SAVE_HEADER + n);
}

static void resume_checkpoint(void)
{
    unsigned n = (SPAWN_COUNT + 7) / 8;
    if (progress_size < SAVE_HEADER + n ||
        (progress.layout != map_layout() && progress.layout != legacy_layout()) ||
        progress.sector >= SECTOR_COUNT || progress.angle >= 360 ||
        !(progress.x >= -32768 && progress.x <= 32767 && progress.y >= -32768 && progress.y <= 32767)) return;
    unsigned end = progress_size - SAVE_HEADER;
    unsigned geometry_end = n + 6u * (progress.changes & ~(HAS_MOVERS | HAS_HEIGHT | HAS_SWITCHES));
    unsigned actors = geometry_end;
    if (progress.damaged & HAS_EXPLORATION) actors += 8 + (SECTOR_COUNT + 7) / 8;
    if (progress.damaged & HAS_TIMERS) {
        if (!(progress.damaged & HAS_EXPLORATION)) return;
        actors += 4;
    }
    unsigned exploration_end = actors;
    if (progress.changes & HAS_HEIGHT) actors += 2;
    unsigned mover_start = actors;
    if (progress.changes & HAS_MOVERS) {
        if (actors >= end) return;
        actors += 1 + 10 * progress.data[mover_start];
        if (actors > end) return;
        unsigned counts[3] = {0};
        const unsigned limits[3] = {COUNT(timed_doors), COUNT(platforms), COUNT(presses)};
        for (unsigned j = mover_start + 1; j < actors; j += 10) {
            unsigned id = get_word(j), type = id >> 12;
            if ((id & 4095) >= SECTOR_COUNT || type >= 3 || ++counts[type] > limits[type]) return;
        }
    }
    unsigned switches = actors;
    if (progress.changes & HAS_SWITCHES) {
        if (actors >= end || progress.data[actors] > COUNT(lighting)) return;
        actors += 1 + sizeof pressed + 3 * progress.data[actors];
    }
    if (actors > end || (end - actors) % 9) return;
    for (unsigned j = n; j < geometry_end; j += 6)
        if (get_word(j) >= SECTOR_COUNT) return;
    for (unsigned j = actors; j < end; j += 9)
        if (get_word(j) >= SPAWN_COUNT || get_word(j + 6) >= SECTOR_COUNT) return;
    player.x = progress.x;
    player.y = progress.y;
    player.sector = progress.sector;
    angle = progress.angle;
    face();
    kills = progress.kills;
    streak = progress.streak;
    keys = progress.keys & 7;
    selected_slot = progress.keys >> 3;
    damaged = progress.damaged & 1;
    berserk = !!(progress.damaged & 16);
    unsigned saved_mask = (progress.damaged >> 1) & 7;
    if (saved_mask == 1 || saved_mask == 2 || saved_mask == 4) spawn_mask = saved_mask;
    for (unsigned i = 0; i < SPAWN_COUNT; i++)
        alive[i] = spawn_enabled(&spawns[i]) && !(progress.data[i >> 3] & (1u << (i & 7)));
    for (; n < geometry_end; n += 6) {
        unsigned i = get_word(n);
        floors[i] = (int16_t)get_word(n + 2);
        ceilings[i] = door_top[i] = (int16_t)get_word(n + 4);
    }
    if (progress.damaged & HAS_EXPLORATION) {
        full_map = !!(progress.damaged & HAS_MAP);
        level_ticks = get_word(n) | (get_word(n + 2) << 16);
        suit_ticks = get_word(n + 4);
        vision_ticks = get_word(n + 6);
        n += 8;
        if (progress.damaged & HAS_TIMERS) {
            shield_ticks = get_word(n);
            cloak_ticks = get_word(n + 2);
            n += 4;
        }
        for (unsigned i = 0; n < exploration_end; i++) explored[i] = progress.data[n++];
    }
    if (progress.changes & HAS_HEIGHT) {
        eye_offset = get_word(n);
        n += 2;
    }
    if (progress.changes & HAS_MOVERS) {
        for (n++; n < switches; n += 10) {
            int id = get_word(n), i = id & 4095;
            int current = (int16_t)get_word(n + 2), home = (int16_t)get_word(n + 4);
            int target = (int16_t)get_word(n + 6), flags = get_word(n + 8);
            if ((id >> 12) == 1) {
                platforms[active_platforms++] = (Platform){i, target, home, flags & 255, flags >> 8};
                floors[i] = current;
            } else {
                ceilings[i] = current;
                door_top[i] = target;
                if ((id >> 12) == 2)
                    presses[press_count++] = (Press){i, home, (int8_t)flags, flags >> 8};
                else {
                    timed_doors[timed_count++] = (TimedDoor){i, home, flags};
                    if (target > current) moving_doors = 1;
                }
            }
        }
    }
    if (progress.changes & HAS_SWITCHES) {
        light_count = progress.data[n++];
        for (unsigned i = 0; i < sizeof pressed; i++) pressed[i] = progress.data[n++];
        for (unsigned i = 0; i < light_count; i++) {
            lighting[i].tag = get_word(n);
            lighting[i].level = progress.data[n + 2];
            n += 3;
        }
    }
    for (; n < end; n += 9) {
        unsigned i = get_word(n);
        positions[i] = (Position){(int16_t)get_word(n + 2), (int16_t)get_word(n + 4), get_word(n + 6)};
        strength[i] = progress.data[n + 8];
        noticed[i >> 3] |= 1u << (i & 7);
    }
}
