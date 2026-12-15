/* Included after the native firmware and control stubs by campaign_routes.py.
   The planner copies mutable geometry per frontier node. A switch pressed by
   one branch can never open a door for another. Only clean replays count. */
typedef struct {
    Camera camera;
    int height, speed, inventory, doors;
    unsigned lifts, presses_n, timers;
    Platform lifts_data[COUNT(platforms)];
    Press press_data[COUNT(presses)];
    TimedDoor timers_data[COUNT(timed_doors)];
    int16_t geometry[];
} World;

static World *snapshot(void)
{
    size_t size = SECTOR_COUNT * sizeof *floors;
    World *w = malloc(sizeof *w + 3 * size);
    assert(w);
    w->camera = player;
    w->height = eye_offset;
    w->speed = fall_speed;
    w->inventory = keys;
    w->doors = moving_doors;
    w->lifts = active_platforms;
    w->presses_n = press_count;
    w->timers = timed_count;
    memcpy(w->lifts_data, platforms, active_platforms * sizeof *platforms);
    memcpy(w->press_data, presses, press_count * sizeof *presses);
    memcpy(w->timers_data, timed_doors, timed_count * sizeof *timed_doors);
    memcpy(w->geometry, floors, size);
    memcpy(w->geometry + SECTOR_COUNT, ceilings, size);
    memcpy(w->geometry + 2 * SECTOR_COUNT, door_top, size);
    return w;
}

static void restore_world(const World *w)
{
    size_t size = SECTOR_COUNT * sizeof *floors;
    player = w->camera;
    eye_offset = w->height;
    fall_speed = w->speed;
    keys = w->inventory;
    moving_doors = w->doors;
    active_platforms = w->lifts;
    press_count = w->presses_n;
    timed_count = w->timers;
    memcpy(platforms, w->lifts_data, active_platforms * sizeof *platforms);
    memcpy(presses, w->press_data, press_count * sizeof *presses);
    memcpy(timed_doors, w->timers_data, timed_count * sizeof *timed_doors);
    memcpy(floors, w->geometry, size);
    memcpy(ceilings, w->geometry + SECTOR_COUNT, size);
    memcpy(door_top, w->geometry + 2 * SECTOR_COUNT, size);
    finished = secret_exit = warp_ticks = 0;
}

enum { LIMIT = 1300000 };
typedef struct { int parent, angle, wait; World *state; int fired; } Step;
static Step history[LIMIT];
static int best[1024][1024], key_items[16], key_count;
static int rank[LIMIT], lift_seen[SECTOR_CAPACITY];
static unsigned char visited_sector[SECTOR_CAPACITY], used[65536];

static int fast;
static int waiting_to_reopen(void)
{
    for (unsigned j = 0; j < timed_count; j++)
        if (timed_doors[j].wait >= REOPEN) return 1;
    return 0;
}

static void advance_world(int ticks, int walk)
{
    for (int t = 0; t < ticks && !finished; t++) {
        tick_doors();
        tick_timed_doors();
        tick_platforms();
        tick_presses();
        if (warp_ticks) warp_ticks--;
        if (walk) {
            float speed = fast ? 5.0f : 2.5f;
            move(player.dx * speed, 0);
            if (!finished && warp_ticks != 18) move(0, player.dy * speed);
        }
        if (eye_offset <= 0 || !on_ledge()) settle_camera();
        for (int i = 0; i < key_count; i++) {
            const Spawn *item = spawns + key_items[i];
            float dx = player.x - item->x, dy = player.y - item->y;
            if ((item->sector & 4095) == player.sector && dx*dx + dy*dy <= 24*24)
                keys |= pickup_key(item->imp);
        }
    }
}

/* The first three episodes end in combat. Use line of sight to the spawn
   as a search goal, but follow moving targets during the actual replay. */
static int boss_kind;

static int boss_in_sight(void)
{
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (spawns[i].imp != boss_kind || alive[i] != 1) continue;
        float dx = positions[i].x - player.x, dy = positions[i].y - player.y;
        if (target_visible(i, dx, dy)) return i;
    }
    return -1;
}

static void fight_bosses(void)
{
    for (int turns = 0; !finished && turns < 80; turns++) {
        int i = boss_in_sight();
        if (i < 0) {
            play(QUIET, 40);
            continue;
        }
        look_at(bearing(positions[i].x - player.x, positions[i].y - player.y));
        play(FIRE, 1);
        if (!finished) play(QUIET, 39);
    }
}

static int replay_path(int last, int pace)
{
    static int path[LIMIT];
    int length = 0;
    for (int i = last; i; i = history[i].parent) path[length++] = i;
    restart();
    for (int i = length - 1; i >= 0 && !finished; i--) {
        Step s = history[path[i]];
        angle = s.angle;
        face();
        int before = keys;
        play(s.fired ? FIRE : s.wait == 400 ? QUIET : USE, 1);
        if (!finished && s.wait) play(QUIET, s.wait);
        if (!finished) play(fast ? RUN : FORWARD, pace);
        if (!finished && before != keys && waiting_to_reopen()) play(QUIET, 3150);
    }
    if (boss_kind) fight_bosses();
    return finished ? length : -length;
}

int solve_map(int index, int pace, int flags, int order, int limit)
{
    fw_init();
    map_index = index;
    const char *map = MAP_LABEL(index);
    boss_kind = label_is(map, "E1M8") ? 3003 : label_is(map, "E2M8") ? 16 :
                label_is(map, "E3M8") ? 7 : 0;
    difficulty = NORMAL;
    options |= GOD;
    restart();
    key_count = 0;
    for (int i = 0; i < SPAWN_COUNT; i++)
        if (pickup_key(spawns[i].imp) && alive[i]) {
            assert(key_count < 16);
            key_items[key_count++] = i;
        }
    int head = 0, tail = 1, generation = 1, sectors_seen = 0;
    fast = flags & 1;
    int cross = flags & 2, prefer_keys = flags & 4, greedy = !(flags & 8);
    int directions = flags & 16 ? 8 : 4;
    int use_shots = flags & 32;
    rank[0] = 1;
    history[0] = (Step){-1, 0, 0, snapshot()};
    int stride_units = pace * 5 / (fast ? 1 : 2);
    limit = limit < LIMIT ? limit : LIMIT;
    for (; head < tail && tail + directions + 1 < limit; head++) {
        World *origin = history[head].state;
        int sector = origin->camera.sector;
        if (!visited_sector[sector]) { visited_sector[sector] = 1; sectors_seen++; }
        for (int d = 0; d <= directions; d++) {
            restore_world(origin);
            int heading = (d + order) % directions * (360 / directions);
            if (d == directions) {
                unsigned k = 0;
                while (k < active_platforms && platforms[k].sector != sector) k++;
                if (k == active_platforms) break;
            }
            angle = heading;
            face();
            int activated = d < directions && interact();
            int fired = 0;
            if (!activated && use_shots && d < directions) {
                unsigned prior = played[SWITCH];
                hit_switch(1024);
                fired = activated = played[SWITCH] != prior;
            }
            int wait = 0;
            advance_world(1, 0);
            if (activated && !finished && (moving_doors || active_platforms || fired)) {
                wait = 85;
                advance_world(wait, 0);
            }
            if (d == directions) {
                wait = 400;
                advance_world(wait, 0);
            }
            advance_world(pace, 1);
            if (keys != origin->inventory && waiting_to_reopen()) advance_world(3150, 0);
            history[tail] = (Step){head, heading, wait, NULL, fired};
            if (finished || (boss_kind && boss_in_sight() >= 0)) {
                int result = replay_path(tail, pace);
                printf("%s %s %d steps %d positions keys=%d\n", MAP_LABEL(index),
                       result > 0 ? (secret_exit ? "SECRET" : "EXIT") : "DIVERGED", abs(result), tail, keys);
                fflush(stdout);
                return result;
            }
            int x = 512 + (int)floorf((player.x - START_X) / stride_units + 0.5f);
            int y = 512 + (int)floorf((player.y - START_Y) / stride_units + 0.5f);
            if ((unsigned)x >= 1024 || (unsigned)y >= 1024) continue;
            int score = rank[head];
            if (keys != origin->inventory) score += 12;
            if (d == directions && floors[sector] > origin->geometry[sector] && !lift_seen[sector]) {
                score++;
                lift_seen[sector] = 1;
            }
            if (activated || (cross && origin->camera.sector != player.sector)) {
                for (int j = 0; j < SECTOR_COUNT; j++) {
                    if (sectors[j].tag && !used[sectors[j].tag] &&
                        (origin->geometry[2*SECTOR_COUNT+j] != door_top[j] || origin->geometry[j] != floors[j])) {
                        used[sectors[j].tag] = 1;
                        score++;
                        generation++;
                        break;
                    }
                }
            }
            if (score > rank[head] && greedy && (keys != origin->inventory || !prefer_keys)) {
                while (head + 1 < tail) free(history[--tail].state);
                history[tail] = (Step){head, heading, wait, snapshot(), fired};
                best[x][y] = rank[tail++] = score;
                break;
            }
            if (best[x][y] >= score) continue;
            best[x][y] = score;
            rank[tail] = score;
            history[tail++].state = snapshot();
        }
        free(origin);
    }
    if (getenv("VALEDOOM_TRACE_ROUTE")) {
        for (int i = 0; i < SECTOR_COUNT; i++)
            if (visited_sector[i]) fprintf(stderr, "%d ", i);
        fprintf(stderr, "\n");
    }
    printf("%s %s %d positions %d/%d sectors keys=%d stages=%d\n", MAP_LABEL(index),
           head == tail ? "UNRESOLVED" : "BUDGET", tail, sectors_seen, SECTOR_COUNT, keys, generation);
    fflush(stdout);
    return 0;
}

/* These checks exercise load, persistence and the exit graph independently of
   route finding. A synthetic exit never counts as a successful traversal. */
void check_map(int index, int normal, int secret)
{
    fw_init();
    map_index = index;
    restart();
    assert(player.sector >= 0 && player.sector < SECTOR_COUNT);
    assert(next_map() == normal);
    if (secret >= 0) {
        secret_exit = 1;
        assert(next_map() == secret);
        secret_exit = 0;
    }
    if (label_is(MAP_LABEL(index), "MAP16")) assert(player.sector == 28);
    options |= GOD;
    play(FORWARD, 22);
    assert(health && !finished);
    Camera before = player;
    unsigned ticks = level_ticks;
    save_checkpoint();
    assert(!save_failed && checkpoint_size > SAVE_HEADER);
    restart();
    progress_load();
    resume_checkpoint();
    assert(before.sector == player.sector && before.x == player.x && before.y == player.y);
    assert(level_ticks == ticks && resume_map == index);
    finished = 1;
    fw_tick();
    assert(!save_failed && exit_map == normal && checkpoint_size == ENTRY_SIZE);
    play(USE, 1);
    assert(!finished && map_index == (normal >= 0 ? normal : 0));
}

/* Fixed routes through three arenas. Set headings as in replay_path, but
   leave movement, pickups, weapon changes, enemy behaviour and switches to
   the actual game tick. Never grant keys, ammunition or sector changes. */
static void run_towards(int heading, int ticks)
{
    angle = heading;
    face();
    play(RUN, ticks);
}

static void use_facing(int heading)
{
    angle = heading;
    face();
    play(USE, 1);
    if (!finished) play(QUIET, 100);
}

static void fight_visible(void)
{
    for (int attempt = 0; attempt < 60 && !finished; attempt++) {
        unsigned i;
        for (i = 0; i < SPAWN_COUNT; i++) {
            if (spawns[i].imp <= 0 || alive[i] != 1) continue;
            float dx = positions[i].x - player.x, dy = positions[i].y - player.y;
            if (!target_visible(i, dx, dy)) continue;
            angle = bearing(dx, dy);
            face();
            play(FIRE, 1);
            play(QUIET, 40);
            break;
        }
        if (i == SPAWN_COUNT) break;
    }
}

int replay_arena(int index)
{
    fw_init();
    map_index = index;
    difficulty = NORMAL;
    options |= GOD;
    restart();
    const char *map = MAP_LABEL(index);
    if (label_is(map, "MAP07")) {
        /* Clear both waves before climbing onto the central step. */
        use_facing(180);
        run_towards(180, 45);
        fight_visible();
        run_towards(180, 72);
        fight_visible();
        assert(floors[1] == 24);
        run_towards(180, 20);
        use_facing(90);
    } else if (label_is(map, "MAP30")) {
        /* Pick up the launcher, enter the teleport, then ride both lifts. */
        run_towards(0, 26);
        run_towards(90, 13);
        run_towards(180, 26);
        run_towards(90, 45);
        assert(player.sector == 10 && owns_slot(LAUNCHER));
        run_towards(180, 174);
        run_towards(270, 28);
        use_facing(270);
        run_towards(270, 20);
        play(QUIET, 500);
        run_towards(0, 314);
        run_towards(270, 18);
        use_facing(270);
        run_towards(270, 26);
        play(QUIET, 500);
        run_towards(180, 140);
        run_towards(270, 90);
        use_facing(270);
        /* Let the central lift rise, call it back down and board it. */
        run_towards(90, 240);
        play(QUIET, 300);
        use_facing(90);
        play(QUIET, 195);
        run_towards(90, 15);
        for (int j = 0; j < 10; j++) {
            play(active_slot() == LAUNCHER ? QUIET : NEXT_WEAPON, 1);
            play(QUIET, 1);
        }
        play(QUIET, 434);
        assert(player.sector == 12 && floors[12] == 358 && active_slot() == LAUNCHER);
        play(FIRE, 1);
        play(QUIET, 100);
    } else if (label_is(map, "MAP32")) {
        run_towards(90, 110);
        use_facing(90);
        run_towards(90, 1190);
        fight_visible();
        run_towards(90, 200);
        fight_visible();
        use_facing(90);
        run_towards(90, 50);
        fight_visible();
        run_towards(0, 46);
        run_towards(90, 65);
        fight_visible();
        /* Cross the moat from the north at a running pace. */
        run_towards(90, 35);
        run_towards(180, 34);
        run_towards(270, 47);
        run_towards(180, 12);
        assert(player.sector == 15);
        use_facing(270);
    } else return 0;
    printf("%s %s arena replay\n", map, finished ? "EXIT" : "DIVERGED");
    fflush(stdout);
    return !!finished;
}
