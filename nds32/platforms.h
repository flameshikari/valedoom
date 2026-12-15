/* A lift returns to its starting height. Permanent floor changes stay put. */
typedef struct {
    int16_t sector, target, home;
    uint8_t wait, speed;
} Platform;
static Platform platforms[32];
static unsigned active_platforms;
enum { OSCILLATE = 128 };

static int move_floor(int sector, int target, unsigned speed, int temporary)
{
    if (target == floors[sector] || target > ceilings[sector] ||
        active_platforms == COUNT(platforms)) return 0;
    for (unsigned i = 0; i < active_platforms; i++)
        if (platforms[i].sector == sector) return 0;
    if (temporary) audio_effect(LIFT_START);
    platforms[active_platforms++] = (Platform){
        sector, target, floors[sector], temporary ? 250 : 0, speed
    };
    return 1;
}

static int saved_floor(unsigned sector)
{
    for (unsigned i = 0; i < active_platforms; i++) {
        const Platform *p = &platforms[i];
        if (p->sector == sector) return p->wait ? p->home : p->target;
    }
    return floors[sector];
}

static void tick_platforms(void)
{
    unsigned i = 0;
    while (i < active_platforms) {
        Platform *p = &platforms[i];
        int n = p->sector;
        int delta = p->target - floors[n];
        if (!delta) {
            if (!p->wait) {
                platforms[i] = platforms[--active_platforms];
                continue;
            }
            if (!--p->wait) {
                if (p->speed & OSCILLATE) {
                    p->wait = 250;
                    p->target = p->home;
                    p->home = floors[n];
                } else p->target = p->home;
                audio_effect(LIFT_START);
            }
        } else {
            int speed = p->speed & ~OSCILLATE;
            int next = floors[n] + (delta > speed ? speed : delta < -speed ? -speed : delta);
            if (delta < 0 || player.sector != n || ceilings[n] - next >= 48) {
                floors[n] = next;
                if (next == p->target && (p->wait || p->home == p->target)) audio_effect(LIFT_STOP);
            }
        }
        i++;
    }
}

static void build_steps(int n, int step)
{
    int height = floors[n];
    while (n >= 0) {
        const Sector *s = &sectors[n];
        height += step;
        if (floors[n] != s->floor || !move_floor(n, height, step == 8 ? 1 : 2, 0)) break;
        n = -1;
        for (int j = s->first; j < s->first + s->count; j++) {
            int adj = edge_at(j)->neighbor;
            if (adj >= 0 && (edge_at(j)->flags & 2) && sectors[adj].flat == s->flat) {
                n = adj;
                break;
            }
        }
    }
}

enum FloorAction { LOWEST, LOWER, TURBO_LOWER, NEXT_HIGHER, FAST_HIGHER,
                   LIFT, FAST_LIFT, STEPS, FAST_STEPS, UP_24, UP_32, UP_512, TO_CEILING,
                   CRUSH, DONUT, TEXTURE_HEIGHT, CYCLE, STOP };

/* Find the pool around a pillar and the first adjoining outer floor. */
static void lower_pillar(int pillar)
{
    const Sector *s = &sectors[pillar];
    for (int j = s->first; j < s->first + s->count; j++) {
        int pool = edge_at(j)->neighbor;
        if (pool < 0) continue;
        const Sector *ring = &sectors[pool];
        for (int k = ring->first; k < ring->first + ring->count; k++) {
            int outer = edge_at(k)->neighbor;
            if (outer < 0 || outer == pillar) continue;
            move_floor(pool, floors[outer], 1, 0);
            move_floor(pillar, floors[outer], 1, 0);
            return;
        }
    }
}

static int activate_floor(const Edge *edge, int crossing)
{
    if (!edge->tag) return 0;
    enum FloorAction kind;
    /* Separate use switches from walk-over triggers. */
    switch (edge->action + (crossing ? 0 : 256u)) {
    case 37: case 38: case 82: case 256+23: case 256+60: kind = LOWEST; break;
    case 19: case 83: case 256+45: case 256+102: kind = LOWER; break;
    case 36: case 98: case 256+70: case 256+71: kind = TURBO_LOWER; break;
    case 22: case 119: case 128: case 256+18: case 256+20: case 256+68: case 256+69:
        kind = NEXT_HIGHER; break;
    case 129: case 130: case 256+131: case 256+132: kind = FAST_HIGHER; break;
    case 10: case 88: case 256+21: case 256+62: kind = LIFT; break;
    case 120: case 121: case 256+122: case 256+123: kind = FAST_LIFT; break;
    case 58: case 59: case 92: case 93: case 256+15: case 256+66: kind = UP_24; break;
    case 256+14: case 256+67: kind = UP_32; break;
    case 256+140: kind = UP_512; break;
    case 5: case 91: case 256+64: case 256+101: kind = TO_CEILING; break;
    case 56: case 94: case 256+55: case 256+65: kind = CRUSH; break;
    case 30: case 96: kind = TEXTURE_HEIGHT; break;
    case 87: kind = CYCLE; break;
    case 89: kind = STOP; break;
    case 256+9: kind = DONUT; break;
    case 8: case 256+7: kind = STEPS; break;
    case 100: case 256+127: kind = FAST_STEPS; break;
    default: return 0;
    }
    for (unsigned n = 0; n < SECTOR_COUNT; n++) {
        const Sector *s = &sectors[n];
        if (s->tag != edge->tag) continue;
        if (kind == DONUT) { lower_pillar(n); continue; }
        if (kind == STOP) {
            for (unsigned j = 0; j < active_platforms; j++) {
                if (platforms[j].sector == (int)n && (platforms[j].speed & OSCILLATE)) {
                    platforms[j] = platforms[--active_platforms];
                    break;
                }
            }
            continue;
        }
        if (kind == STEPS || kind == FAST_STEPS) {
            build_steps(n, kind == STEPS ? 8 : 16);
            continue;
        }
        int current = floors[n], target = current;
        if (kind >= UP_24 && kind <= UP_512) {
            target += kind == UP_24 ? 24 : kind == UP_32 ? 32 : 512;
            move_floor(n, target < ceilings[n] ? target : ceilings[n], 1, 0);
            continue;
        }
        int high = current;
        if (kind == TO_CEILING || kind == CRUSH || kind == TEXTURE_HEIGHT) target = ceilings[n];
        for (int j = s->first; j < s->first + s->count; j++) {
            const Edge *side = edge_at(j);
            int adj = side->neighbor;
            if (adj < 0) continue;
            int h = floors[adj];
            if (kind == TEXTURE_HEIGHT) {
                if (side->lower) {
                    int height = current + (wall_sizes[side->lower].height & 4095);
                    if (height < target) target = height;
                }
            } else if (kind == TO_CEILING || kind == CRUSH) {
                if (ceilings[adj] < target) target = ceilings[adj];
            } else if (kind == NEXT_HIGHER || kind == FAST_HIGHER) {
                if (h > current && (target == current || h < target)) target = h;
            } else if (kind == LOWER || kind == TURBO_LOWER) {
                if (h < current && (target == current || h > target)) target = h;
            } else if (h < target) target = h;
            if (h > high) high = h;
        }
        if (kind == CYCLE) {
            if (high != target && move_floor(n, current == target ? high : target, OSCILLATE | 1, 1))
                platforms[active_platforms - 1].home = current == target ? target : high;
            continue;
        }
        if (kind == CRUSH) target -= 8;
        /* A lower neighboring ceiling can put the stop below the floor.
           In that case the upward mover is already past its destination. */
        if (kind == TO_CEILING && target < current) floors[n] = target;
        if ((kind == CRUSH || kind == TO_CEILING) && target <= current) continue;
        if (kind == TURBO_LOWER && target + 8 < current) target += 8;
        int temporary = kind == LIFT || kind == FAST_LIFT;
        int speed = kind == FAST_LIFT ? 4 : temporary || kind == FAST_HIGHER || kind == TURBO_LOWER ? 2 : 1;
        move_floor(n, target, speed, temporary);
    }
    return 1;
}

/* A moving ceiling owns door_top while active. Checkpoints retain its
   upper stop, so a reload cannot trap the player under a lowered press. */
typedef struct {
    int16_t sector, top;
    int8_t speed;
    uint8_t repeat;
} Press;
static Press presses[16];
static unsigned press_count;

static int ceiling_action(const Edge *edge, int crossing)
{
    if (!edge->tag) return 0;
    int type = edge->action;
    if (crossing) {
        switch (type) {
        case 6: case 25: case 44: case 57: case 72: case 73: case 74: case 77: case 141:
            break;
        default: return 0;
        }
    } else if (type != 49 && type != 41 && type != 43) return 0;
    for (unsigned n = 0; n < SECTOR_COUNT; n++) {
        if (sectors[n].tag != edge->tag) continue;
        unsigned i = 0;
        while (i < press_count && presses[i].sector != (int)n) i++;
        if (type == 57 || type == 74) {
            if (i < press_count) presses[i].speed = 0;
            continue;
        }
        int speed = type == 6 || type == 77 ? -2 : -1;
        if (i < press_count) {
            if (!presses[i].speed) presses[i].speed = speed;
            continue;
        }
        if (press_count == COUNT(presses) || ceilings[n] != door_top[n]) continue;
        int repeat = type != 44 && type != 72 && type != 41 && type != 43;
        presses[press_count++] = (Press){n, ceilings[n], speed, repeat};
    }
    return 1;
}

static void hurt_player(int damage);
static void tick_presses(void)
{
    for (unsigned i = 0; i < press_count;) {
        Press *p = &presses[i];
        int n = p->sector;
        if (door_top[n] != p->top) {
            presses[i] = presses[--press_count];
            continue;
        }
        i++;
        if (!p->speed) continue;
        int next = ceilings[n] + p->speed;
        int bottom = floors[n] + (p->repeat ? 8 : 0);
        if (p->speed < 0 && player.sector == n && next < floors[n] + 48) {
            hurt_player(10);
            p->speed = -p->speed;
        } else if (p->speed < 0 && next <= bottom) {
            ceilings[n] = bottom;
            if (p->repeat) p->speed = -p->speed;
            else {
                door_top[n] = bottom;
                presses[--i] = presses[--press_count];
            }
        } else if (p->speed > 0 && next >= p->top) {
            ceilings[n] = p->top;
            p->speed = -p->speed;
        } else ceilings[n] = next;
    }
}
