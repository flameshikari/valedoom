/* One bit per sector, shared by the automap and secret counters. */
static uint8_t explored[(SECTOR_CAPACITY + 7) / 8];
static unsigned level_ticks;
static uint16_t suit_ticks, vision_ticks, shield_ticks, cloak_ticks;
static int full_map, backpack, berserk;
static unsigned bonus_ticks, warp_ticks;
static int eye_offset, fall_speed, frame_eye, frame_light;
static unsigned frame_tint;
static struct { uint16_t tag; uint8_t level; } lighting[16];
static unsigned light_count;

static void change_height(int step)
{
    eye_offset -= step;
    if (eye_offset < -24) eye_offset = -24;
}

static void settle_camera(void)
{
    if (eye_offset > 0) {
        /* Velocity in eighths of a world unit per 10 ms. At full speed
           this gives the player time to cross a gap before hitting bottom. */
        if (fall_speed < 96) fall_speed++;
        eye_offset -= (fall_speed + 4) >> 3;
        if (eye_offset <= 0) {
            if (fall_speed >= 24) audio_effect(LAND);
            eye_offset = fall_speed >= 24 ? -6 : 0;
            fall_speed = 0;
        }
    } else {
        fall_speed = 0;
        if (eye_offset < 0) eye_offset += 1 + (-eye_offset / 6);
    }
}

static int power_visible(unsigned ticks)
{
    return ticks > 300 || (ticks && (ticks / 20) % 2 == 0);
}

static int visited(unsigned sector)
{
    return explored[sector >> 3] & (1u << (sector & 7));
}

static int sector_type(const Sector *s)
{
    return s->animation >> 8;
}

static void reset_exploration(void)
{
    for (unsigned i = 0; i < sizeof explored; i++) explored[i] = 0;
    eye_offset = fall_speed = warp_ticks = 0;
    light_count = 0;
    bonus_ticks = berserk = backpack = 0;
    shield_ticks = cloak_ticks = 0;
    level_ticks = suit_ticks = vision_ticks = full_map = 0;
}

static void hurt_player(int damage);

static void visit_floor(unsigned sector, int type)
{
    if (!visited(sector)) {
        explored[sector >> 3] |= 1u << (sector & 7);
        if (type == 9) {
            pickup_label = "SECRET FOUND";
            pickup_ticks = 100;
            audio_effect(PICKUP);
        }
    }
    if (level_ticks % 92 || suit_ticks) return;
    if (type == 7) hurt_player(5);
    if (type == 5) hurt_player(10);
    if (type == 4 || type == 16) hurt_player(20);
}

static int change_lighting(const Edge *edge, int crossing)
{
    unsigned type = edge->action;
    if (!edge->tag || (crossing ? type != 13 && type != 35 && type != 81 && type != 104
                               : type != 138 && type != 139)) return 0;
    unsigned i = 0;
    while (i < light_count && lighting[i].tag != edge->tag) i++;
    if (i == COUNT(lighting)) return 0;
    if (i == light_count) light_count++;
    lighting[i].tag = edge->tag;
    lighting[i].level = type == 35 || type == 139 ? 35 : type == 104 ? 0 : 255;
    return 1;
}

/* Use the same lighting phase for every column of a frame. */
static int sector_light(const Sector *s, unsigned ms)
{
    if (power_visible(vision_ticks)) return 255;
    unsigned phase = ms / 32;
    int light = s->light;
    if (s->tag) for (unsigned i = 0; i < light_count; i++) {
        if (lighting[i].tag != s->tag) continue;
        if (lighting[i].level) return lighting[i].level;
        for (int j = s->first; j < s->first + s->count; j++) {
            int adj = edge_at(j)->neighbor;
            if (adj >= 0 && sectors[adj].light < light) light = sectors[adj].light;
        }
        break;
    }
    int type = sector_type(s);
    if (type == 8) {
        int wave = phase & 31;
        light -= (wave < 16 ? wave : 32 - wave) * 6;
    } else if (type == 1 || type == 17) {
        unsigned noise = (phase / 4 + s->first) * 2654435761u;
        if ((noise >> 29) < (type == 1 ? 1u : 4u)) light -= type == 1 ? 112 : 48;
    } else if (type == 2 || type == 3 || type == 4 || type == 12 || type == 13) {
        if (type < 12) phase += s->first;
        if (phase % (type == 3 || type == 12 ? 36 : 18) >= 5) light -= 112;
    }
    return light < 0 ? 0 : light;
}
