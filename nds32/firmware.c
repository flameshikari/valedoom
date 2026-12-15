/* Classic Doom sector renderer. World coordinates and texture coordinates are in Doom units. */
#include "game_audio.h"
#include "effects.h"
#include "fx_link.h"
#include "gp5_firmware.h"
#include "gp5_math.c"
#include "guitar.h"

typedef struct {
    int16_t x, y, dx, dy, length, neighbor;
    uint16_t action;
    uint16_t flags, middle, upper, lower, tag;
    int16_t x_offset, y_offset;
} Edge;
typedef struct {
    uint16_t first, count;
    int16_t floor, ceiling;
    uint16_t flat, ceiling_tile, sky;
    int16_t light;
    uint16_t tag, animation;
} Sector;
typedef struct {
    int16_t x, y, sector, tile, imp;
} Spawn;
typedef struct { uint16_t width, height; } WallSize;
typedef uint8_t Tile[32 * 32];
typedef uint16_t Colors[256];
#include "../build/level.inc"
#if defined(__NDS32__) && defined(CAMPAIGN)
extern const uint8_t (*const gp5_menu_font)[5];
#else
#include "font5x7.h"
#define gp5_menu_font font
#endif

/* Warm red from the web enclosure (#f3764f), converted to 0..32 linear PWM. */
#define FOOTSWITCH_IDLE GP5_LED_RGB(29, 6, 2)

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#ifndef SECTOR_CAPACITY
#define SECTOR_COUNT COUNT(sectors)
#define SPAWN_COUNT COUNT(spawns)
#define SECTOR_CAPACITY SECTOR_COUNT
#define SPAWN_CAPACITY SPAWN_COUNT
#define TILE(n) tiles[n]
typedef const uint8_t *Texture;
#define TEXTURE(n) TILE(n)
#define texel(tile, index) ((tile)[index])
#define MAP_COUNT 1
#define SONG_COUNT MAP_COUNT
#define MAP_LABEL(i) ((void)(i), LEVEL_NAME)
#else
typedef uint32_t Texture;
#define TILE(n) ((const uint8_t *)(uintptr_t)TEXTURE(n))
/* Only the lower 24 bits address flash. The upper byte is zero for raw
 * textures. Indexed textures use flat, 4x4, cropped or scanline packing. */
static inline uint8_t texel(Texture tile, unsigned index)
{
    unsigned bits = tile >> 24;
    const uint8_t *pixels = (const uint8_t *)(uintptr_t)(tile & 0xffffffu);
    const uint8_t *palette = pixels;
    if (bits & 64) {
        index = (index >> 5) | ((index & 31) << 5);
        bits &= 63;
    }
    if (bits == 34) {
        const uint8_t *row = pixels + (index >> 5) * 3;
        unsigned span = row[1] | row[2] << 8;
        index = (index & 31) - (row[0] & 31);
        if (index >= (span >> 10)) return 255;
        bits = 1 + (row[0] >> 5);
        pixels += 96 + (span & 1023);
    } else if (bits >= 32) {
        if (bits == 33) {
            /* Swap the block-column and in-block row bits for 8x4 blocks. */
            index = (index & ~120u) | ((index & 24) << 2) | ((index & 96) >> 2);
        }
        unsigned row = index >> 5;
        unsigned offset = pixels[row];
        bits = pixels[row + 1] - offset;
        if (!bits) return palette[-1];
        pixels += 33 + offset * 4;
        index &= 31;
    } else if (bits & 8) {
        unsigned block = pixels[(index >> 7) * 8 + ((index >> 2) & 7)];
        index = block * 16 + ((index >> 3) & 12) + (index & 3);
        pixels += 64;
        bits &= 7;
    } else if (bits & 16) {
        const uint8_t *row = pixels + (index >> 5) * 2;
        unsigned span = row[0] | row[1] << 8;
        unsigned start = span & 2047;
        unsigned end = (row[2] | row[3] << 8) & 2047;
        unsigned x = (index & 31) - (span >> 11);
        if (x >= end - start) return 255;
        index = start + x;
        pixels += 66;
        bits &= 7;
    }
    if (!bits) return pixels[index];
    unsigned bit = index * bits;
    const uint8_t *p = pixels + (bit >> 3);
    unsigned pair = p[0] | p[1] << 8;
    int color = (pair >> (bit & 7)) & ((1u << bits) - 1);
    return palette[-1 - color];
}
#endif
/* The first part of a large map is unpacked in RAM. Only its tail
   needs to be read from flash. Uncompressed maps have no RAM prefix. */
#ifdef CAMPAIGN
static unsigned resident_edges;
static inline const Edge *edge_at(unsigned i)
{
    if (i < resident_edges) return (const Edge *)geometry_ram + i;
    return edges + (i - resident_edges);
}
#else
#define edge_at(i) (&edges[i])
#endif
/* BGR565 in panel byte order. */
enum { MENU_GRAY = 0x34a5, MENU_RED = 0x9f4a, MENU_DARK_RED = 0x5639, MENU_ORANGE = 0x9f3c };
enum { WIDTH = 160, HEIGHT = 80, STRIP = 8, FOCUS = 88 };
typedef struct {
    float x, y, dx, dy;
    int sector;
} Camera;
typedef struct {
    const Edge *edge;
    float distance, along;
} Hit;
static Camera player, view;
static int angle, health, finished, automap, para_pending;
static uint32_t para_time;
static int16_t ceilings[SECTOR_CAPACITY], floors[SECTOR_CAPACITY], door_top[SECTOR_CAPACITY];
static unsigned moving_doors;
typedef struct { int16_t sector, top; uint16_t wait; } TimedDoor;
static TimedDoor timed_doors[16];
static unsigned timed_count, switch_wait, returning_switch;
static uint8_t pressed[16];
static uint8_t last_step[SPAWN_CAPACITY];
static int hit_ticks, hurt_ticks, pickup_ticks;
static const char *pickup_label;
#include "platforms.h"
static uint8_t alive[SPAWN_CAPACITY], strength[SPAWN_CAPACITY];
typedef struct { int16_t x, y, sector; } Position;
static Position positions[SPAWN_CAPACITY], pursuit[24];
static unsigned route_count, wave_count;
static unsigned chase_phase, noise_ticks;
static uint8_t noticed[(SPAWN_CAPACITY + 7) / 8];
typedef struct { uint8_t alert, pain, attack, death; } MonsterVoice;
static MonsterVoice monster_voice(int kind)
{
    switch (kind) {
    case 64: case 3001: return (MonsterVoice){IMP_ALERT, POS_PAIN, FIRE_LAUNCH, IMP_DOWN};
    case 3006: case 3002: case 58: return (MonsterVoice){DEMON_ALERT, DEMON_PAIN, DEMON_BITE, DEMON_DOWN};
    case 68: case 71: case 3005: return (MonsterVoice){CAC_ALERT, DEMON_PAIN, FIRE_LAUNCH, CAC_DOWN};
    case 16: case 67: case 3003: return (MonsterVoice){BARON_ALERT, DEMON_PAIN, FIRE_LAUNCH, BARON_DOWN};
    case 66: case 69: return (MonsterVoice){KNIGHT_ALERT, DEMON_PAIN, FIRE_LAUNCH, KNIGHT_DOWN};
    case 7: case 84: case 9: case 65: return (MonsterVoice){POS_ALERT, POS_PAIN, SHOTGUN, ENEMY_DOWN};
    default: return (MonsterVoice){POS_ALERT, POS_PAIN, PISTOL, ENEMY_DOWN};
    }
}

enum { BARREL = -2035 };
static int monster_radius(int kind)
{
    if (kind == 7) return 48;
    if (kind == 16 || kind == 67 || kind == 68 || kind == 88) return 32;
    return 18;
}

static unsigned monster_health(int kind)
{
    if (kind == 7 || kind == 16) return 24;
    if (kind == 3003 || kind == 67 || kind == 64) return 5;
    if (kind == 66 || kind == 68 || kind == 71 || kind == 88) return 3;
    return kind == BARREL || (kind > 0 && monster_voice(kind).attack == FIRE_LAUNCH) ? 2 : 1;
}

static float approx_range(float dx, float dy)
{
    float ax = fabsf(dx), ay = fabsf(dy);
    return ax > ay ? ax + ay * 0.375f : ay + ax * 0.375f;
}

static void actor_sound(unsigned i, enum Effect effect)
{
    const Position *p = &positions[i];
    audio_actor(effect, (unsigned)approx_range(player.x - p->x, player.y - p->y), spawns[i].imp);
}

static void notice(unsigned i)
{
    unsigned bit = 1u << (i & 7);
    if (!(noticed[i >> 3] & bit)) {
        noticed[i >> 3] |= bit;
        actor_sound(i, monster_voice(spawns[i].imp).alert);
    }
}
static uint32_t shot_time, next_damage, last_frame;
static unsigned shot_length, chain_phase, reload_pending;
enum { ENEMY_SHOTS = 4, MAX_SHOTS = 12, DEATH_TICKS = 30 };
typedef struct {
    float x, y, z, dx, dy, dz;
    int sector, life, fireball, sender;
} Shot;
static Shot shots[MAX_SHOTS];
static unsigned impact_time;
static float impact_x, impact_y, impact_z;
static int impact_color;
static void spark(float x, float y, float z, int color)
{
    impact_x = x;
    impact_y = y;
    impact_z = z;
    impact_time = gp5_ms();
    impact_color = color;
}
static int attacker, attack_ticks, rival;
static unsigned scan_from;
static int map_index, selected_map, menu, secret_exit, kills;

static struct {
    const uint8_t *cursor, *end;
    unsigned active, remaining, ticks, hold, failed, fast;
    int yaw, previous, rate;
    enum GuitarNote note;
} demo;

static uint32_t game_time(void)
{
    return demo.active ? demo.ticks * 10u : gp5_ms();
}
static char hud[3][8];
static int armor, blue_armor, fired_fist, keys;
static int shells, has_shotgun, fired_shotgun;
static int bullets, chaingun, fired_chain, last_hit, music_menu, playing_map;
static int selected_slot, fired_slot;
static unsigned arsenal, cells, rockets;
enum { LAUNCHER = 5, PLASMA_GUN, BIG_GUN, CHAINSAW, SUPER_SHOTGUN, LAST_SLOT = SUPER_SHOTGUN };

static int owns_slot(int slot)
{
    if (slot < 1 || slot > LAST_SLOT) return 0;
    if (slot == 3) return has_shotgun;
    if (slot == 4) return chaingun;
    return slot < 3 || (arsenal & (1u << (slot - LAUNCHER)));
}

static int slot_ammo(int slot)
{
    if (slot == LAUNCHER) return rockets;
    if (slot == PLASMA_GUN || slot == BIG_GUN) return cells;
    if (slot == 3 || slot == SUPER_SHOTGUN) return shells;
    return slot == 1 || slot == CHAINSAW ? 0 : bullets;
}

static int available_slot(int slot)
{
    return owns_slot(slot) && (slot == 1 || slot == CHAINSAW ||
        slot_ammo(slot) >= (slot == BIG_GUN ? 40 : slot == SUPER_SHOTGUN ? 2 : 1));
}

static int active_slot(void)
{
    if (available_slot(selected_slot)) return selected_slot;
    static const uint8_t priority[] = {4, SUPER_SHOTGUN, 3, 2, PLASMA_GUN, CHAINSAW, LAUNCHER, BIG_GUN};
    for (unsigned i = 0; i < COUNT(priority); i++)
        if (available_slot(priority[i])) return priority[i];
    return 1;
}

#ifdef __wasm__
void preview_action(int key)
{
    if (demo.active) return;
    if (!key) selected_slot = automap = 0;
    else if (key == 10) automap = !automap;
    else if (available_slot(key)) selected_slot = key;
}
#endif
enum { MUSIC_BROWSE = 1, MUSIC_PLAYING };
enum { MAIN_PLAY, MAIN_LEVELS, MAIN_MUSIC, MAIN_GUITAR, MAIN_OPTIONS, MAIN_SPEEDRUN, MAIN_ABOUT, MAIN_COUNT };
enum { GUITAR_TUNER, GUITAR_EFFECTS, GUITAR_METRONOME, GUITAR_MONITOR, GUITAR_CALIBRATION, GUITAR_COUNT };
/* Keep the parent and its selection while a guitar tool is open. The
   startup shortcut to EFFECTS has no parent and exits directly to PLAY. */
static int guitar_menu, options_menu;
enum { OPTIONS_ROOT = 1, OPTIONS_FIRST };
enum { OPT_GOD, OPT_SKILL, OPT_MARKER, OPT_MUSIC, OPT_NEXT, OPT_SHUFFLE, OPT_REPEAT, OPT_BOOT, OPTION_COUNT };
static const struct { const char *name; int first, count; } option_groups[] = {
    {"GAMEPLAY", OPT_GOD, 3}, {"JUKEBOX", OPT_MUSIC, 4}, {"PEDAL", OPT_BOOT, 1},
    {"CONTROLS", OPTION_COUNT, CONTROL_COUNT + 1}, {"RESET", OPTION_COUNT, 0}
};
/* Keep the VDF1 encoding: zero boot bits still mean GUITAR FX. */
enum { GOD = 1, NO_MARKER = 2, EVERYWHERE = 4, AUTO_NEXT = 8, SHUFFLE = 16,
       BOOT_MENU = 32, NO_REPEAT = 64, BOOT_TUNER = 128, BOOT_MASK = BOOT_MENU | BOOT_TUNER };
/* Preserve existing difficulty codes in VDF1 and USB backups. */
enum { NORMAL, HARD, EASY, RELAXED, EXPERT, SKILL_COUNT };
static unsigned spawn_mask;

static unsigned skill_mask(unsigned skill)
{
    if (skill == EASY || skill == RELAXED) return 1;
    return skill == NORMAL ? 2 : 4;
}

static int spawn_enabled(const Spawn *s)
{
    unsigned mask = (unsigned)s->sector >> 12;
    return !mask || (mask & spawn_mask);
}
static unsigned options, difficulty, last_loop;
static unsigned game_skill(void) { return demo.active ? NORMAL : difficulty; }
static int god_mode(void) { return !demo.active && (options & GOD); }
static int track_on, shuffle_left;
static uint32_t shuffle_seed;
static int global_music(void) { return track_on && (options & EVERYWHERE); }
static int levels_menu;
enum { ABOUT_BUILD = 1, ABOUT_CAMPAIGN, ABOUT_STATS, ABOUT_COMBAT, ABOUT_RECORDS,
       ABOUT_CREDITS, ABOUT_PAGES = ABOUT_CREDITS };
static int about_page;
static uint32_t selection_time;
static int menu_slide;
static unsigned stride, walk_sway;
static int column;
static uint16_t strip[HEIGHT][STRIP];
static int displayed_page, wiping;
static uint32_t wipe_start;

enum { FX_PICK, FX_BYPASS_ROW, FX_ROWS };
static int fx_menu, fx_row, fx_edit, fx_bypass, fx_dirty;
static unsigned fx_preset;
/* VDF1 byte 1 is local to the image and never part of a USB profile.
   A matching tag lets subsequent changes in Options override the build default. */
static unsigned boot_tag;
#define SETTINGS_OWNER 0x56444631u
static const uint32_t default_settings = FX_CRUNCH | (BOOT_MENU << 16);
static uint32_t saved_settings;
enum { BYPASS_FLAG = 16 };
static const uint16_t gate_levels[] = {15, 30, 60, 90, 120, 180, 240, 480};
static volatile unsigned gate_index = 2;
unsigned guitar_gate(void) { return gate_levels[gate_index]; }

static int valid_settings(uint32_t s)
{
    return (s & 7) >= FX_CRUNCH && (s & 7) < FX_COUNT &&
           ((s >> 16) & BOOT_MASK) != BOOT_MASK && (s >> 24) < SKILL_COUNT;
}

static void apply_settings(uint32_t s)
{
    unsigned old = options;
    gate_index = ((s >> 5) & 7) ^ 2; /* Existing records use the 60-unit gate. */
    fx_preset = s & 7;
    fx_bypass = !!(s & BYPASS_FLAG);
    options = (s >> 16) & 255;
    difficulty = s >> 24;
    fx_dirty = 1;
    if ((old ^ options) & (SHUFFLE | AUTO_NEXT | NO_REPEAT)) shuffle_left = 0;
    if (((old ^ options) & EVERYWHERE) && menu && !music_menu && !fx_menu) audio_pause_music(!global_music());
}

static void settings_load(void)
{
    if (gp5_store_load(SETTINGS_OWNER, &saved_settings, sizeof saved_settings) != sizeof saved_settings ||
        !valid_settings(saved_settings)) saved_settings = default_settings;
    boot_tag = 0;
#ifdef CAMPAIGN
    /* Last byte of the erased gap before the campaign. Native builds leave it at FF. */
    unsigned entry = ((const uint8_t *)CAMPAIGN)[-1];
    if (entry >= 0xa0 && entry <= 0xa2) {
        boot_tag = entry << 8;
        if ((saved_settings & 0xff00u) != boot_tag) {
            unsigned boot = entry == 0xa1 ? BOOT_MENU : entry == 0xa2 ? BOOT_TUNER : 0;
            saved_settings = (saved_settings & ~(BOOT_MASK << 16)) | (boot << 16);
        }
    }
#endif
    /* Ignore obsolete profile bits while retaining the preset and bypass. */
    saved_settings = (saved_settings & ~0xff08u) | boot_tag;
    apply_settings(saved_settings);
}

static uint32_t current_settings(void)
{
    return fx_preset | ((gate_index ^ 2) << 5) | (fx_bypass ? BYPASS_FLAG : 0) |
                 (options << 16) | (difficulty << 24);
}

static int settings_save(void)
{
    uint32_t s = current_settings() | boot_tag;
    if (s != saved_settings && !gp5_store_save(SETTINGS_OWNER, &s, sizeof s))
        saved_settings = s;
    return saved_settings == s;
}

#include "pitch.h"
#include "practice.h"

static unsigned ring_level = 100;
static uint32_t ring_colour, pulse_start;
static int pulsing;

/* VDS1 is one versioned flash record.
   The order doubles as the five rows on each statistics page. */
#define STATS_OWNER 0x56445331u
enum {
    ST_PLUCKS, ST_SECONDS, ST_KILLS, ST_CLEARS, ST_DEATHS,
    ST_SHOTS, ST_HITS, ST_PICKUPS, ST_BARRELS, ST_BLAST_KILLS,
    ST_STREAK, ST_MAP_BEST, ST_MULTI, ST_UNHURT, ST_SECRET, ST_COUNT
};
static uint32_t stats[ST_COUNT], saved_stats[ST_COUNT];
static unsigned last_plucks, play_ticks, streak, staged;
static uint32_t settings_time, expected_settings, restore_time;
static unsigned settings_pending, restore_pending;
static int damaged, result_counted;
static unsigned cleared_maps;
static int exit_map, pin_x, pin_y;
static void begin_intermission(void);

static void face(void);
#include "exploration.h"
#include "checkpoint.h"

static void stats_load(void)
{
    unsigned size = gp5_store_load(STATS_OWNER, saved_stats, sizeof saved_stats);
    for (unsigned i = 0; i < ST_COUNT; i++)
        stats[i] = saved_stats[i] = size == sizeof saved_stats ? saved_stats[i] : 0;
    last_plucks = guitar_plucks();
    play_ticks = 0;
}

static void sync_plucks(void)
{
    unsigned plucks = guitar_plucks();
    if (!demo.active) stats[ST_PLUCKS] += plucks - last_plucks;
    last_plucks = plucks;
}

static int stats_save(void)
{
    sync_plucks();
    for (unsigned i = 0; i < ST_COUNT; i++) {
        if (stats[i] == saved_stats[i]) continue;
        if (gp5_store_save(STATS_OWNER, stats, sizeof stats)) return 0;
        for (unsigned j = 0; j < ST_COUNT; j++) saved_stats[j] = stats[j];
        break;
    }
    return 1;
}

/* Resolve a whole game tick, including collateral kills from an explosion. */
static void stats_result(void)
{
    if (demo.active || result_counted || (!finished && health > 0)) return;
    result_counted = 1;
    if (!health) stats[ST_DEATHS]++;
    else {
        stats[ST_CLEARS]++;
        if (secret_exit) stats[ST_SECRET]++;
        if (!damaged) stats[ST_UNHURT]++;
        begin_intermission();
    }
    stats_save();
}

unsigned led_brightness(void) { return ring_level; }

static void set_ring(uint32_t colour)
{
    ring_colour = colour;
    unsigned red = colour & 255, green = (colour >> 8) & 255, blue = (colour >> 16) & 255;
    gp5_led(GP5_LED_RGB((red * ring_level + 50) / 100, (green * ring_level + 50) / 100,
                        (blue * ring_level + 50) / 100));
}

static void update_menu_light(void)
{
    unsigned level = 100;
    if (menu && ring_colour == FOOTSWITCH_IDLE) {
        uint32_t now = gp5_ms();
        if (!pulsing) pulse_start = now;
        pulsing = 1;
        unsigned phase = (now - pulse_start) % 3200;
        unsigned t = (phase <= 1600 ? phase : 3200 - phase) / 16;
        // Smoothstep rounds both ends of the fade. Keep the ring visible at its dimmest.
        level -= 75 * t * t * (300 - 2 * t) / 1000000;
    } else pulsing = 0;
    if (practice == GUITAR_METRONOME && running)
        level = click_age < 1000 ? (beat ? 75 : 100) : 14;
    if (level != ring_level) {
        ring_level = level;
        set_ring(ring_colour);
    }
}

int effects_active(void) { return fx_menu; }
unsigned effects_setting(void) { return fx_bypass ? FX_BYPASS : fx_preset; }
void fw_dsp_ready(void) { fx_dirty = 1; }
unsigned fw_setting_count(void) { return 1; }
int fw_take(uint32_t *id, uint32_t *value)
{
    /* UART stays available even if the SPI stream never starts. Revoke
       local processing on leaving EFFECTS. */
    static unsigned sent;
    unsigned next = effects_setting() | (fx_menu ? VD_LOCAL_AMP : 0);
    if (!fx_dirty && sent == next) return 0;
    fx_dirty = 0;
    *id = 0;
    *value = sent = next;
    return 1;
}

static void enter_effects(void)
{
    fx_menu = 1;
    fx_row = FX_PICK;
    fx_edit = 0;
    column = 0;
    audio_pause_music(1);
}

static void face(void)
{
    float radians = (float)angle * 0.01745329252f;
    player.dx = cosf(radians);
    player.dy = sinf(radians);
}

#ifdef CAMPAIGN
#include "packed.h"
static uint8_t *restore_geometry_rows(uint8_t *data, unsigned count, unsigned stride, uint8_t *scratch)
{
    _Static_assert(GEOMETRY_ROWS * sizeof(Edge) <= sizeof(positions), "geometry scratch");
    while (count) {
        unsigned rows = count < GEOMETRY_ROWS ? count : GEOMETRY_ROWS;
        const uint8_t *src = data;
        unsigned deltas = stride == sizeof(Sector) ? 2 : 0;
        for (unsigned field = 0; field < stride; field++) {
            uint8_t previous = 0;
            for (unsigned row = 0; row < rows; row++) {
                uint8_t value = *src++;
                if (field < deltas) {
                    value += previous;
                    previous = value;
                }
                scratch[row * stride + field] = value;
            }
        }
        for (unsigned i = 0; i < rows * stride; i++) *data++ = scratch[i];
        count -= rows;
    }
    return data;
}
/* For integer lengths, round(sqrt(n)) >= k exactly when n > k * (k - 1).
 * This avoids floating-point rounding differences between the host and GP-5. */
static unsigned edge_length(int dx, int dy)
{
    unsigned squared = (unsigned)(dx * dx) + (unsigned)(dy * dy);
    unsigned length = 0;
    for (unsigned bit = 16384; bit; bit >>= 1) {
        unsigned k = length | bit;
        if (k * (k - 1) < squared) length = k;
    }
    return length;
}

static int signed_delta(uint16_t word)
{
    return (word >> 1) ^ -(int)(word & 1);
}

static void restore_edges(void)
{
    Edge *rows = (Edge *)geometry_ram;
    int x = 0, y = 0;
    for (unsigned owner = 0; owner < SECTOR_COUNT; owner++) {
        const Sector *s = &sectors[owner];
        for (unsigned i = s->first; i < s->first + s->count && i < resident_edges; i++) {
            Edge *e = &rows[i];
            int delta = signed_delta(e->neighbor);
            e->neighbor = !delta ? -1 : (int)owner + (delta == -SECTOR_CAPACITY ? 0 : delta);
            e->length = signed_delta(e->length);
            if (e->length < 0) {
                const Edge *opposite = &rows[sectors[e->neighbor].first - 1 - e->length];
                e->x = opposite->x + opposite->dx;
                e->y = opposite->y + opposite->dy;
                e->dx = -opposite->dx;
                e->dy = -opposite->dy;
                e->length = opposite->length;
            } else {
                e->x = x + signed_delta(e->x);
                e->y = y + signed_delta(e->y);
                e->dx = signed_delta(e->dx);
                e->dy = signed_delta(e->dy);
                e->length = e->length ? e->length - 1 : edge_length(e->dx, e->dy);
            }
            x = e->x + e->dx;
            y = e->y + e->dy;
        }
    }
}

static void load_geometry(uint8_t *scratch)
{
    current_map = MAP_HEADER(map_index);
    tile_directory = (const uint32_t *)(uintptr_t)CAMPAIGN[MAP_COUNT + 2];
    resident_edges = GEOMETRY ? EDGE_COUNT : 0;
    map_tiles = (const uint16_t *)(uintptr_t)TILE_OFFSET;
    if (GEOMETRY) {
        uint8_t *data = (uint8_t *)geometry_ram;
        inflate_asset(data, (const uint8_t *)(uintptr_t)GEOMETRY);
        data = restore_geometry_rows(data, EDGE_COUNT, sizeof(Edge), scratch);
        data = restore_geometry_rows(data, SECTOR_COUNT, sizeof(Sector), scratch);
        restore_geometry_rows(data, SPAWN_COUNT, sizeof(Spawn), scratch);
        restore_edges();
        uint16_t *ids = (uint16_t *)((uint8_t *)geometry_ram + TILE_OFFSET);
        map_tiles = ids;
        for (unsigned i = 1; i < (WALL_OFFSET - TILE_OFFSET) / 2; i++)
            ids[i] += ids[i - 1];
    }
}
#endif

static void restart(void)
{
    selected_slot = fired_slot = arsenal = cells = rockets = 0;
#ifdef CAMPAIGN
    load_geometry((uint8_t *)positions); /* Reinitialized below before actors move. */
#endif
    bullets = chaingun = fired_chain = music_menu = stride = walk_sway = 0;
    if (gp5_tuner_shown()) gp5_tuner_hide();
    levels_menu = about_page = guitar_menu = 0;
    last_hit = -1;
    options_menu = 0;
    shells = has_shotgun = fired_shotgun = 0;
    hit_ticks = hurt_ticks = pickup_ticks = 0;
    pickup_label = "";
    moving_doors = 0;
    reset_exploration();
    kills = secret_exit = menu = column = 0;
    cleared_maps = 0;
    streak = damaged = result_counted = 0;
    if (!global_music()) {
        playing_map = -1;
        track_on = 0;
        audio_restart();
    }
    audio_pause_music(0);
    player.x = START_X;
    player.y = START_Y;
    player.sector = START_SECTOR;
    angle = START_ANGLE;
    face();
    for (unsigned i = 0; i < SECTOR_COUNT; i++) {
        door_top[i] = ceilings[i] = sectors[i].ceiling;
        floors[i] = sectors[i].floor;
    }
    active_platforms = press_count = timed_count = switch_wait = 0;
    for (unsigned i = 0; i < sizeof pressed; i++) pressed[i] = 0;
    spawn_mask = skill_mask(game_skill());
    route_count = wave_count = chase_phase = noise_ticks = 0;
    for (unsigned i = 0; i < sizeof noticed; ++i) noticed[i] = 0;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        const Spawn *s = &spawns[i];
        positions[i] = (Position){s->x, s->y, s->sector & 4095};
        strength[i] = monster_health(s->imp);
        last_step[i] = 0;
        alive[i] = spawn_enabled(s);
        if (s->imp > 0 && s->tile < 0) wave_count++;
    }
    rival = attacker = -1;
    attack_ticks = 0;
    scan_from = 0;
    for (unsigned i = 0; i < MAX_SHOTS; i++) shots[i].life = 0;
    health = 100;
    armor = blue_armor = fired_fist = keys = 0;
    bullets = 50;
    fx_menu = 0;
    para_pending = automap = finished = 0;
    shot_time = game_time();
    shot_length = chain_phase = reload_pending = impact_color = 0;
    next_damage = game_time() + 1500;
    set_ring(FOOTSWITCH_IDLE);
}

#include "speedrun.h"

static int interact(void);

static void press_switch(const Edge *e)
{
    unsigned id = (e->flags >> 7) & 127;
    if (!id) return;
    switch (e->action) {
    case 1: case 26: case 27: case 28: case 42: case 43: case 45: case 46:
    case 60: case 61: case 62: case 63: case 64: case 65: case 66: case 67:
    case 68: case 69: case 70: case 99: case 114: case 115: case 116: case 117:
    case 123: case 132: case 134: case 136: case 138: case 139:
        returning_switch = id;
        switch_wait = 100;
        break;
    default:
        pressed[id >> 3] |= 1u << (id & 7);
    }
}
#include "controls.h"

/* The workbench polls the live stats header while connected.
   Expire the indication on cable loss, page close or a stalled client. */
static uint32_t host_seen;
static int host_online;
static int host_connected(void)
{
#ifndef __wasm__
    if (gp5_ms() - host_seen >= 3000) host_online = 0;
#endif
    return host_online;
}
#ifdef __wasm__
void preview_host(int online) { host_online = online; }
#endif

static void load_data(void)
{
    demo.active = 0;
    settings_pending = restore_pending = practice = 0;
    tempo = 120;
    stats_load();
    progress_load();
    map_index = selected_map = 0;
    ring_level = 100;
    pulsing = track_on = shuffle_left = staged = 0;
    restart();
    menu = 2; /* Start menu, before a game can be resumed. */
    audio_pause_music(1);
    control_stage = 0;
    controls_load();
    settings_load();
    fx_dirty = 1;
}

static int reset_data(void)
{
    static const uint32_t empty[ST_COUNT];
    if (gp5_store_save(SETTINGS_OWNER, &default_settings, sizeof default_settings) ||
        gp5_store_save(CONTROLS_OWNER, default_notes, sizeof default_notes) ||
        gp5_store_save(STATS_OWNER, empty, sizeof empty) ||
        gp5_store_save(0x56445031u, empty, ENTRY_SIZE) ||
        gp5_store_save(0x56445032u, empty, ENTRY_SIZE)) return 0;
    load_data();
    return 1;
}

void fw_init(void)
{
    host_online = displayed_page = wiping = 0;
    load_data();
    if (options & BOOT_TUNER) {
        gp5_tuner_sound(0);
        gp5_tuner_show();
    } else if (!(options & BOOT_MENU)) enter_effects();
    guitar_start();
}

/* Each sector owns its boundary in winding order per edge. Only outward crossings
   are candidates. This also avoids hitting the reverse edge on entering a portal. */
static Hit boundary(const Camera *cam, int sector, float dx, float dy, float after)
{
    Hit hit = {0, 32768.0f, 0};
    const Sector *s = &sectors[sector];
    for (unsigned i = s->first; i < s->first + s->count; i++) {
        const Edge *e = edge_at(i);
        float den = e->dx * dy - e->dy * dx;
        if (den <= 0.0001f)
            continue;
        float x = cam->x - e->x, y = cam->y - e->y;
        float u = (x * dy - y * dx) / den;
        if (u < 0 || u > 1)
            continue;
        float t = (e->dy * x - e->dx * y) / den;
        if (t > after && t < hit.distance) {
            hit.edge = e;
            hit.distance = t;
            hit.along = u * e->length;
        }
    }
    return hit;
}

static int open_portal(int sector, const Edge *e)
{
    int n = e->neighbor;
    return n >= 0 && !(e->flags & 1) && ceilings[n] - floors[n] >= 48 &&
           ceilings[n] - floors[sector] >= 48;
}

/* Height limits apply to movement only. A ledge need not block sight. */
static int can_step(int sector, const Edge *edge, int feet)
{
    int next = edge->neighbor;
    return open_portal(sector, edge) && floors[next] - feet <= 24 &&
           ceilings[sector] - floors[next] >= 48;
}

/* A ray through a shared vertex can select either adjoining edge. Verify
   the endpoint before accepting the sector chosen at that vertex. */
static int inside(int sec, float x, float y)
{
    int crossings = 0;
    const Sector *s = &sectors[sec];
    for (unsigned i = s->first; i < s->first + s->count; i++) {
        const Edge *e = edge_at(i);
        if ((e->y > y) != (e->y + e->dy > y) && x < e->x + (y - e->y) * e->dx / e->dy)
            crossings++;
    }
    return crossings & 1;
}

static void raise_door(unsigned sector, int height)
{
    if (height <= door_top[sector]) return;
    moving_doors = 1;
    door_top[sector] = height;
}

/* The top bit encodes a delay at the bottom, so closing doors share the
   same six-byte checkpoint record as ordinary timed doors. */
enum { REOPEN = 0x8000 };

static void open_door(int n, int height, unsigned action)
{
    unsigned i = 0;
    while (i < timed_count && timed_doors[i].sector != n) i++;
    int closing = action == 3 || action == 16 || action == 42 || action == 75 ||
                  action == 76 || action == 107 || action == 110 || action == 113 || action == 116;
    if (!closing) {
        raise_door(n, height);
        if (action != 1 && action != 4 && action != 26 && action != 27 && action != 28 &&
            action != 29 && action != 63 && action != 90 && action != 105 && action != 108 &&
            action != 111 && action != 114 && action != 117) {
            if (i < timed_count) timed_doors[i] = timed_doors[--timed_count];
            return;
        }
    } else if (ceilings[n] <= floors[n]) return;
    if (i == COUNT(timed_doors)) return;
    if (i == timed_count) timed_count++;
    int wait = closing ? (action == 16 || action == 76 ? REOPEN : 0) : 400;
    timed_doors[i] = (TimedDoor){n, door_top[n], wait};
}

/* The timer starts at full height. Reverse before trapping an occupant. */
static void tick_timed_doors(void)
{
    for (unsigned i = 0; i < timed_count;) {
        TimedDoor *door = &timed_doors[i];
        int n = door->sector;
        if (door->wait > REOPEN) {
            if (--door->wait == REOPEN) {
                raise_door(n, door->top);
                audio_effect(DOOR);
                timed_doors[i] = timed_doors[--timed_count];
                continue;
            }
        } else if (door->wait && door->wait < REOPEN) {
            if (ceilings[n] == door->top && !--door->wait) audio_effect(DOOR_CLOSE);
        } else {
            int occupied = player.sector == n;
            if (ceilings[n] - floors[n] <= 50)
                for (unsigned j = 0; j < SPAWN_COUNT && !occupied; j++)
                    occupied = alive[j] == 1 && spawns[j].imp >= 0 && positions[j].sector == n;
            if (occupied) {
                raise_door(n, door->top);
                door->wait = 400;
                audio_effect(DOOR);
            } else {
                int h = ceilings[n] - 2;
                if (h <= floors[n]) {
                    ceilings[n] = door_top[n] = floors[n];
                    if (door->wait == REOPEN) {
                        door->wait += 3000;
                        i++;
                        continue;
                    }
                    timed_doors[i] = timed_doors[--timed_count];
                    continue;
                }
                ceilings[n] = door_top[n] = h;
            }
        }
        i++;
    }
}

static void tick_doors(void)
{
    if (!moving_doors) return;
    moving_doors = 0;
    for (unsigned i = 0; i < SECTOR_COUNT; i++) {
        int left = door_top[i] - ceilings[i];
        if (left <= 0) continue;
        unsigned j = 0;
        while (j < press_count && presses[j].sector != (int)i) j++;
        if (j < press_count && presses[j].top == door_top[i]) continue;
        ceilings[i] += left < 2 ? left : 2;
        if (ceilings[i] != door_top[i]) moving_doors = 1;
    }
}

/* Tagged switches can control sectors on the other side of the map. */
static void open_tagged_doors(const Edge *edge)
{
    if (!edge->tag) return;
    for (unsigned n = 0; n < SECTOR_COUNT; n++) {
        const Sector *s = &sectors[n];
        if (s->tag != edge->tag) continue;
        int height = floors[n];
        int found = 0;
        for (int j = s->first; j < s->first + s->count; j++) {
            int adj = edge_at(j)->neighbor;
            if (adj < 0) continue;
            if (!found || (edge->action == 40 ? ceilings[adj] > height : ceilings[adj] < height))
                height = ceilings[adj];
            found = 1;
        }
        if (!found) continue;
        open_door(n, height, edge->action);
    }
}

static float edge_distance2(const Edge *e, float x, float y)
{
    float px = x - e->x, py = y - e->y;
    float ex = e->dx, ey = e->dy;
    float length2 = ex * ex + ey * ey;
    float dot = px * ex + py * ey;
    if (dot >= length2) { px -= ex; py -= ey; }
    else if (dot > 0) {
        float t = dot / length2;
        px -= t * ex;
        py -= t * ey;
    }
    return px * px + py * py;
}

/* The player can straddle narrow gaps. Keep the current height while
   part of the footprint is still over the ledge, even when standing still. */
static int player_height(void)
{
    return floors[player.sector] + (eye_offset > 0 ? eye_offset : 0);
}

static int on_ledge(void)
{
    const Sector *s = &sectors[player.sector];
    int feet = player_height();
    for (unsigned i = s->first; i < s->first + s->count; i++) {
        const Edge *e = edge_at(i);
        /* The leading edge of the footprint can land on an upward step
           before the camera reaches it (the moat around MAP32's exit). */
        if (e->neighbor >= 0 && floors[e->neighbor] >= feet &&
            floors[e->neighbor] - feet <= 24 && edge_distance2(e, player.x, player.y) < 16 * 16 &&
            open_portal(player.sector, e))
            return 1;
    }
    return 0;
}

/* Keep the camera off solid edges, including the endpoints at door jambs. */
static int clears_walls(int sector, float x, float y)
{
    const Sector *s = &sectors[sector];
    for (unsigned i = s->first; i < s->first + s->count; i++) {
        const Edge *e = edge_at(i);
        if (can_step(sector, e, player_height())) continue;
        float d2 = edge_distance2(e, x, y);
        if (d2 < 16 && d2 <= edge_distance2(e, player.x, player.y)) return 0;
    }
    return 1;
}

static void move(float dx, float dy)
{
    int sector = player.sector;
    float after = -0.0001f;
    for (int i = 0; i < 8; i++) {
        Hit h = boundary(&player, sector, dx, dy, after);
        if (!h.edge || h.distance > 1.0001f) {
            if (!clears_walls(sector, player.x + dx, player.y + dy) ||
                !inside(sector, player.x + dx * 1.0002f, player.y + dy * 1.0002f))
                return;
            change_height(floors[sector] - floors[player.sector]);
            player.x += dx;
            player.y += dy;
            player.sector = sector;
            return;
        }
        if (!can_step(sector, h.edge, player_height()))
            return;
        sector = h.edge->neighbor;
        unsigned action = h.edge->action;
        if (action == 52 || action == 124) {
            secret_exit = action == 124;
            finished = 1;
            column = 0;
            audio_effect(SWITCH);
            return;
        }
        if (action == 2 || action == 3 || action == 4 || action == 16 || action == 40 ||
            action == 75 || action == 76 || action == 86 || action == 90 ||
            (action >= 105 && action <= 110))
            open_tagged_doors(h.edge);
        else if (action && !change_lighting(h.edge, 1) && !ceiling_action(h.edge, 1))
            activate_floor(h.edge, 1);
        if ((action == 39 || action == 97) && h.edge->tag) {
            for (unsigned j = 0; j < SPAWN_COUNT; j++) {
                const Spawn *dest = &spawns[j];
                if (dest->imp != -14 || sectors[dest->sector].tag != h.edge->tag) continue;
                player.x = dest->x;
                player.y = dest->y;
                player.sector = dest->sector;
                angle = dest->tile;
                eye_offset = fall_speed = 0;
                warp_ticks = 18;
                audio_effect(TELEPORT);
                face();
                return;
            }
        }
        after = h.distance;
    }
}

static int visible_from(const Camera *origin, float dx, float dy, int target)
{
    int sector = origin->sector;
    float after = 0;
    for (int i = 0; i < 64; i++) {
        Hit h = boundary(origin, sector, dx, dy, after);
        /* A point on a shared edge may be assigned to either sector. */
        if (!h.edge || h.distance >= 1)
            return sector == target || (h.edge && h.distance <= 1.0001f &&
                h.edge->neighbor == target && open_portal(sector, h.edge));
        if (!open_portal(sector, h.edge))
            return 0;
        sector = h.edge->neighbor;
        after = h.distance;
    }
    return 0;
}

static int visible(float dx, float dy, int target)
{
    return visible_from(&player, dx, dy, target);
}

static void toggle_menu(void)
{
    if (demo.active) { demo_stop(); return; }
    if (practice) {
        practice = column = 0;
        audio_pause_music(!global_music());
        return;
    }
    if (learning) { finish_binding(0); return; }
    if (reset_prompt) { reset_prompt = 0; column = 0; return; }
    stats_result();
    stats_save();
    if (fx_menu) settings_save();
    if (options_menu) {
        column = 0;
        if (options_menu == OPTIONS_ROOT) {
            options_menu = 0;
            selected_map = MAIN_OPTIONS;
        } else {
            selected_map = options_menu - OPTIONS_FIRST;
            options_menu = OPTIONS_ROOT;
        }
        settings_save();
        return;
    }
    if (about_page) {
        about_page = column = 0;
        return;
    }
    if (fx_menu) {
        guitar_pause(1);
        fx_menu = 0;
        if (!guitar_menu) selected_map = MAIN_PLAY;
        audio_pause_music(!global_music());
        guitar_pause(0);
        column = 0;
        return;
    }
    if (levels_menu || music_menu || gp5_tuner_shown()) {
        audio_pause_music(!global_music());
        if (!guitar_menu) selected_map = levels_menu ? MAIN_LEVELS : gp5_tuner_shown() ? MAIN_PLAY : MAIN_MUSIC;
        if (gp5_tuner_shown()) gp5_tuner_hide();
        levels_menu = music_menu = 0;
        column = 0;
        return;
    }
    if (guitar_menu) {
        selected_map = MAIN_GUITAR;
        guitar_menu = column = 0;
        return;
    }
    if (menu == 2) return;
    selected_map = MAIN_PLAY;
    music_menu = 0;
    save_checkpoint();
    para_pending = automap = 0;
    menu = !menu;
    if (!menu && playing_map >= 0 && !global_music()) {
        track_on = 0;
        playing_map = -1;
        audio_restart();
    }
    audio_pause_music(menu && !global_music());
    column = 0;
}

static int list_count(void)
{
    if (options_menu == OPTIONS_ROOT) return COUNT(option_groups);
    if (options_menu) return option_groups[options_menu - OPTIONS_FIRST].count;
    if (fx_menu) return FX_ROWS;
    return music_menu ? SONG_COUNT : levels_menu ? MAP_COUNT : guitar_menu ? GUITAR_COUNT : MAIN_COUNT;
}

static void select_map(int delta)
{
    if (practice) {
        if (practice == GUITAR_METRONOME) {
            int bpm = (int)tempo + delta;
            tempo = bpm < 30 ? 30 : bpm > 300 ? 300 : bpm;
        } else if (practice == GUITAR_CALIBRATION && cal_step == CAL_REVIEW) {
            int step = (int)proposed + delta;
            proposed = step < 0 ? 0 : step > 7 ? 7 : step;
        }
        return;
    }
    if (gp5_tuner_shown()) return;
    if (about_page) {
        about_page = 1 + (about_page - 1 + delta % ABOUT_PAGES + ABOUT_PAGES) % ABOUT_PAGES;
        column = 0;
        return;
    }
    reset_prompt = 0;
    selection_time = gp5_ms();
    if (fx_menu && fx_edit) {
        const int n = FX_COUNT - 1;
        settings_time = gp5_ms();
        settings_pending = 1;
        fx_preset = 1 + ((int)fx_preset - 1 + delta % n + n) % n;
        fx_dirty = 1;
        menu_slide = 0;
        column = 0;
        return;
    }
    const int count = list_count();
    if (!levels_menu && count > 1)
        menu_slide = delta == -1 || delta == 1 ? delta : 0;
    int *selection = fx_menu ? &fx_row : &selected_map;
    *selection = (*selection + delta % count + count) % count;
    column = 0;
}

static int label_is(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

const char *active_map_name(void) { return MAP_LABEL(map_index); }

static int next_map(void)
{
    const char *label = MAP_LABEL(map_index);
    const char *target = 0;
    char episode[] = "E1M9";
    if (label[0] == 'E') {
        episode[1] = label[1];
        if (secret_exit) target = episode;
        else if (label[3] == '9') {
            const char *returns = "4673";
            if (label[1] >= '1' && label[1] <= '4') {
                episode[3] = returns[label[1]-'1'];
                target = episode;
            }
        } else if (label[3] == '8') {
            for (int i = map_index + 1; i < MAP_COUNT; i++)
                if (MAP_LABEL(i)[1] != label[1]) return i;
            return -1;
        }
    } else if (secret_exit) target = label_is(label, "MAP31") ? "MAP32" : "MAP31";
    else if (label_is(label, "MAP31") || label_is(label, "MAP32")) target = "MAP16";
    else if (label_is(label, "MAP30")) return -1;
    if (target) {
        for (int i = 0; i < MAP_COUNT; i++) if (label_is(MAP_LABEL(i), target)) return i;
        if (!secret_exit) return -1;
    }
    return map_index + 1 < MAP_COUNT ? map_index + 1 : -1;
}

/* Keep the live map separate from actor movement history. */
#define PLAN_BYTES (WIDTH * HEIGHT / 8)
static uint8_t plan[PLAN_BYTES];
static struct MapMark { uint8_t x, y, color, size; } map_marks[40];
static unsigned mark_count;

static int door_key(unsigned type)
{
    if (type == 26 || type == 32 || type == 99 || type == 133) return 1;
    if (type == 27 || type == 34 || type == 136 || type == 137) return 2;
    if (type == 28 || type == 33 || type == 134 || type == 135) return 4;
    return 0;
}

static int pickup_key(int type)
{
    if (type == -5 || type == -40) return 1;
    if (type == -6 || type == -39) return 2;
    if (type == -13 || type == -38) return 4;
    return 0;
}

static void mark_map(int x, int y, int key, unsigned size)
{
    if (mark_count == COUNT(map_marks)) return;
    unsigned color = key == 1 ? 200 : key == 2 ? 231 : key == 4 ? 176 : 112;
    map_marks[mark_count++] = (struct MapMark){x, y, color, size};
}

static void draw_plan(void)
{
    const Sector *last = sectors + SECTOR_COUNT - 1;
    int count = last->first + last->count;
    int x0 = player.x, x1 = x0, y0 = player.y, y1 = y0;
    for (int i = 0; i < count; i++) {
        const Edge *e = edge_at(i);
        if (e->x < x0) x0 = e->x;
        if (e->x > x1) x1 = e->x;
        if (e->y < y0) y0 = e->y;
        if (e->y > y1) y1 = e->y;
    }
    int span = (x1 - x0) * 50 / 146;
    if (span < y1 - y0) span = y1 - y0;
    span++;
    int cx = (x0 + x1) / 2, cy = (y0 + y1) / 2;
    pin_x = 80 + ((int)player.x - cx) * 50 / span;
    pin_y = 40 - ((int)player.y - cy) * 50 / span;
    for (unsigned i = 0; i < PLAN_BYTES; i++) plan[i] = 0;
    mark_count = 0;
    if (automap) {
        for (unsigned i = 0; i < SPAWN_COUNT; i++) {
            int key = pickup_key(spawns[i].imp);
            if (!key || !alive[i] || (!full_map && !visited(positions[i].sector))) continue;
            mark_map(80 + (positions[i].x - cx) * 50 / span,
                     40 - (positions[i].y - cy) * 50 / span, key, 2);
        }
    }
    unsigned owner = 0;
    for (int i = 0; i < count; i++) {
        while (owner + 1 < SECTOR_COUNT && sectors[owner + 1].first <= i) owner++;
        if (automap && !full_map && owner != (unsigned)player.sector && !visited(owner)) continue;
        const Edge *e = edge_at(i);
        if (e->neighbor >= 0 && !e->action) continue;
        int x = 80 + (e->x - cx) * 50 / span;
        int y = 40 - (e->y - cy) * 50 / span;
        int dx = 80 + (e->x + e->dx - cx) * 50 / span - x;
        int dy = 40 - (e->y + e->dy - cy) * 50 / span - y;
        if (automap && e->action) {
            int key = door_key(e->action);
            if (key || e->action == 11 || e->action == 51 || e->action == 52 || e->action == 124)
                mark_map(x + dx/2, y + dy/2, key, 1);
        }
        int n = dx < 0 ? -dx : dx, h = dy < 0 ? -dy : dy;
        if (n < h) n = h;
        for (int j = 0; j <= n && n; j++) {
            unsigned px = x + j*dx/n, py = y + j*dy/n;
            if (px < WIDTH && py < HEIGHT) plan[py*20 + px/8] |= 1u << (px%8);
        }
    }
    if (automap) {
        /* Mark heading on the same monochrome plane, without another buffer. */
        for (int i = 1; i <= 7; i++) {
            unsigned x = pin_x + (int)(player.dx * i);
            unsigned y = pin_y - (int)(player.dy * i);
            if (x < WIDTH && y < HEIGHT) plan[y*20 + x/8] |= 1u << (x%8);
        }
    }
}

static unsigned result_start, result_percent[3];

static unsigned percentage(unsigned found, unsigned total)
{
    return total ? found * 100 / total : 100;
}

static void begin_intermission(void)
{
    unsigned monsters = 0, items = 0, taken = 0, secrets = 0, found = 0;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (!spawn_enabled(&spawns[i])) continue;
        int kind = spawns[i].imp;
        if (kind > 0) monsters++;
        if (kind == -2023 || kind == -2022 || kind == -2024 || kind == -2014 || kind == -2015 || kind == -2013 || kind == -83 ||
            kind == -2026 || kind == -2045) {
            items++;
            if (!alive[i]) taken++;
        }
    }
    for (unsigned i = 0; i < SECTOR_COUNT; i++) {
        if (sector_type(&sectors[i]) != 9) continue;
        secrets++;
        if (visited(i)) found++;
    }
    result_start = gp5_ms();
    result_percent[0] = percentage(kills, monsters);
    result_percent[1] = percentage(taken, items);
    result_percent[2] = percentage(found, secrets);
    exit_map = next_map();
    int code = map_code(map_index);
    if (code < 80) progress.done[code/10] |= 1u << (code%10);
    save_inventory(exit_map);
    save_progress(ENTRY_SIZE);
    const uint8_t *nodes = TILE(ART + ART_ANIM);
    if (nodes[0]) {
        int n = MAP_LABEL(map_index)[3] - '1';
        cleared_maps = code < 80 ? progress.done[code/10] >> 1 : 0;
        pin_x = nodes[2*n];
        pin_y = nodes[2*n+1];
    } else draw_plan();
#ifdef INTERMISSION_HEADER
    if (global_music()) return;
    track_on = 0;
    const uint32_t *music = INTERMISSION_HEADER;
    if (music) {
        current_map = music;
        audio_restart();
        current_map = MAP_HEADER(map_index);
        playing_map = -1;
    } else audio_pause_music(1);
#endif
}

static uint32_t foot_time;
static int foot_pending;
static void check_foot_hold(void)
{
    if (foot_pending && gp5_ms() - foot_time >= 700) {
        foot_pending = 0;
        if (!menu || practice == GUITAR_METRONOME) toggle_menu();
    }
}
void fw_para_turn(int detents)
{
    if (demo.active) {
        int rate = demo.rate + detents;
        demo.rate = rate < 1 ? 1 : rate > 3 ? 3 : rate;
        return;
    }
    if (menu) { select_map(detents); return; }
    angle = (angle - 10 * (detents % 36)) % 360;
    face();
}
static void play_track(int index)
{
    if (playing_map != index) {
#ifdef CAMPAIGN
        current_map = SONG_HEADER(index);
#endif
        audio_restart();
#ifdef CAMPAIGN
        current_map = MAP_HEADER(map_index);
#endif
        playing_map = index;
    }
    last_loop = audio_loops();
    audio_stop_at_end(options & (AUTO_NEXT | NO_REPEAT));
    track_on = 1;
    if (music_menu) music_menu = MUSIC_PLAYING;
    audio_pause_music(0);
    column = 0;
}

/* A fixed seed gives every song a unique rank for one pass. This uses
   constant RAM, including on images with a full jukebox. */
static uint32_t shuffle_rank(unsigned index)
{
    uint32_t x = (index + shuffle_seed) * 0x9e3779b9u;
    x = (x ^ (x >> 16)) * 0x85ebca6bu;
    return x ^ (x >> 13);
}

static void start_shuffle(int remaining)
{
    shuffle_seed += gp5_ms() | 1u;
    shuffle_left = remaining;
}

static int shuffled_next(void)
{
    if (!shuffle_left) start_shuffle(SONG_COUNT);
    uint32_t current = shuffle_rank(playing_map), best = 0;
    int next = playing_map;
    for (int i = 0; i < SONG_COUNT; i++) {
        uint32_t distance = shuffle_rank(i) - current;
        if (distance && (!best || distance < best)) { best = distance; next = i; }
    }
    shuffle_left--;
    return next;
}

static void stop_track(void)
{
    track_on = 0;
    if (music_menu) music_menu = MUSIC_BROWSE;
    audio_pause_music(1);
    column = 0;
}

static void advance_track(void)
{
    if (practice || !track_on || audio_loops() == last_loop ||
        (menu && !music_menu && !global_music()) || fx_menu || gp5_tuner_shown()) return;
    last_loop = audio_loops();
    int end = (options & SHUFFLE) ? !shuffle_left : playing_map + 1 >= SONG_COUNT;
    if ((options & NO_REPEAT) && (!(options & AUTO_NEXT) || end)) {
        stop_track();
        return;
    }
    if (!(options & AUTO_NEXT)) return;
    int next = (options & SHUFFLE) ? shuffled_next() : (playing_map + 1) % SONG_COUNT;
    if (music_menu && selected_map == playing_map) selected_map = next;
    play_track(next);
}

/* USB stats use OpenGP5 live parameters. The 16-bit read window fits in
   one reply. The setter stages full 32-bit counters until the commit. */
enum { STATS_BASE = 0x5680, STATS_COMMIT = STATS_BASE + ST_COUNT + 1 };
static uint32_t incoming_stats[ST_COUNT], expected_stats, transfer_start;
static uint32_t game_frames;

int fw_param_get(uint32_t id, uint32_t *value)
{
    /* Read-only diagnostics, separate from the versioned DATA record. */
    if (id >= 0x56f8 && id <= 0x56fd) {
        switch (id - 0x56f8) {
        case 0: *value = game_frames & 65535; break;
        case 1: *value = game_frames >> 16; break;
        case 2: *value = !menu && health > 0 && !finished; break;
        case 3: *value = map_code(map_index); break;
        case 4: *value = progress_size; break;
        default: *value = save_failed; break;
        }
        return 1;
    }
    if (id >= CONTROL_BASE && id < CONTROL_BASE + 4) {
        *value = (control_word((id - CONTROL_BASE)/2) >> (16*(id & 1))) & 65535;
        return 1;
    }
    unsigned word = id - STATS_BASE;
    if (word == 0) {
        host_seen = gp5_ms();
        host_online = 1;
        sync_plucks();
    }
    if (word < 2) *value = STATS_OWNER >> (16 * word);
    else if (word < 2 + 2 * ST_COUNT) *value = stats[word / 2 - 1] >> (16 * (word & 1));
    else switch (word - 2 - 2 * ST_COUNT) {
    case 0: *value = MAP_LABEL(0)[0] == 'E' ? 1 : 2; break;
    case 1: *value = map_code(map_index); break;
    case 2: *value = MAP_COUNT; break;
    case 3: *value = SONG_COUNT; break;
    case 4: *value = menu; break;
    case 5: *value = current_settings(); break;
    case 6: *value = current_settings() >> 16; break;
    case 7: *value = 5; break; /* Input gate in settings bits 5..7. */
    default: return 0;
    }
    *value &= 0xffff;
    return 1;
}

static uint32_t stats_hash(const uint32_t *data)
{
    uint32_t hash = STATS_OWNER;
    for (unsigned i = 0; i < ST_COUNT; i++) hash = (hash ^ data[i]) * 16777619u;
    return hash;
}

static int restore_stat(uint32_t id, uint32_t value)
{
    if (!menu) { staged = 0; return 0; }
    if (id == STATS_BASE) {
        sync_plucks();
        staged = stats_hash(stats) == value;
        expected_stats = value;
        transfer_start = gp5_ms();
        return staged;
    }
    if (!staged || id != STATS_BASE + staged || gp5_ms() - transfer_start > 10000) {
        staged = 0;
        return 0;
    }
    if (id != STATS_COMMIT) {
        incoming_stats[staged - 1] = value;
        staged++;
        return 1;
    }
    staged = 0;
    sync_plucks();
    if (stats_hash(stats) != expected_stats || stats_hash(incoming_stats) != value ||
        gp5_store_save(STATS_OWNER, incoming_stats, sizeof incoming_stats)) return 0;
    for (unsigned i = 0; i < ST_COUNT; i++) stats[i] = saved_stats[i] = incoming_stats[i];
    play_ticks = column = 0;
    return 1;
}

enum { SETTINGS_EXPECT = 0x56cf, SETTINGS_APPLY = 0x56df, DATA_RESET = 0x56f0 };

/* OpenGP5 live setting 0x5644: select a one-based JUKEBOX entry from USB.
   A zero pauses it. No storage writes and no interruption of gameplay. */
int fw_param_set(uint32_t id, uint32_t value)
{
    if (demo.active) return 0;
    if (id >= CONTROL_BASE && id < CONTROL_BASE + 4) return control_update(id - CONTROL_BASE, value);
    if (id == DATA_RESET) {
        sync_plucks();
        return menu && !learning && value == stats_hash(stats) && reset_data();
    }
    if (id == SETTINGS_EXPECT) {
        restore_time = gp5_ms();
        expected_settings = value;
        return restore_pending = menu != 0;
    }
    if (id == SETTINGS_APPLY) {
        int ok = restore_pending && menu && gp5_ms() - restore_time < 1500;
        restore_pending = 0;
        if (!ok || current_settings() != expected_settings || !valid_settings(value)) return 0;
        apply_settings(value);
        if (settings_save()) return 1;
        apply_settings(expected_settings);
        return 0;
    }
    if (id >= STATS_BASE && id <= STATS_COMMIT) return restore_stat(id, value);
    if (id != 0x5644 || practice || !menu || options_menu || levels_menu || gp5_tuner_shown() || about_page ||
        value > (unsigned)SONG_COUNT) return 0;
    if (!value) {
        if (!music_menu) return 0;
        stop_track();
        return 1;
    }
    if (fx_menu) toggle_menu();
    guitar_menu = 0;
    music_menu = MUSIC_BROWSE;
    playing_map = -1;
    selected_map = value - 1;
    return interact();
}
void fw_para_down(void)
{
    if (demo.active) { demo_next(); return; }
    if (menu) interact();
    else if (automap) automap = 0;
    else if (health && !finished) {
        para_pending = 1;
        para_time = gp5_ms();
    }
}
void fw_para_up(void)
{
    if (para_pending && gp5_ms() - para_time < 160) automap = 1;
    para_pending = 0;
}

static int interact(void)
{
    if (practice) { practice_press(); return 1; }
    if (options_menu == OPTIONS_ROOT) {
        if (!option_groups[selected_map].count) {
            if (reset_prompt != 1) reset_prompt = 1;
            else if (!reset_data()) reset_prompt = 2;
            return 1;
        }
        options_menu = OPTIONS_FIRST + selected_map;
        selected_map = column = 0;
        return 1;
    }
    if (options_menu) {
        int item = option_groups[options_menu - OPTIONS_FIRST].first + selected_map;
        if (item >= OPTION_COUNT) {
            if (selected_map == CONTROL_COUNT) {
                if (!reset_prompt) reset_prompt = 1;
                else if (controls_save(default_notes)) reset_prompt = 0;
            } else if (learning) finish_binding(1);
            else {
                gp5_tuner_sound(0);
                learning = gp5_tuner_show();
                candidate_key = learned_key = 0;
            }
            column = 0;
            return 1;
        }
        switch (item) {
        case OPT_GOD: options ^= GOD; break;
        case OPT_SKILL: difficulty = (difficulty + 1) % SKILL_COUNT; break;
        case OPT_MARKER: options ^= NO_MARKER; break;
        case OPT_MUSIC:
            options ^= EVERYWHERE;
            audio_pause_music(!global_music());
            break;
        case OPT_NEXT:
            options ^= AUTO_NEXT;
            if (!(options & AUTO_NEXT)) options &= ~SHUFFLE;
            break;
        case OPT_SHUFFLE:
            options ^= SHUFFLE;
            if (options & SHUFFLE) options |= AUTO_NEXT;
            break;
        case OPT_REPEAT:
            /* TRACK -> ALL -> NEVER -> TRACK. NEVER also supports a single song. */
            if (options & NO_REPEAT) options &= ~(NO_REPEAT | AUTO_NEXT | SHUFFLE);
            else if (options & AUTO_NEXT) options |= NO_REPEAT;
            else options |= AUTO_NEXT;
            break;
        case OPT_BOOT:
            options = (options & ~BOOT_MASK) | (options & BOOT_MENU ? BOOT_TUNER :
                      options & BOOT_TUNER ? 0 : BOOT_MENU);
            break;
        }
        settings_save();
        if (item == OPT_NEXT || item == OPT_SHUFFLE || item == OPT_REPEAT) {
            start_shuffle(SONG_COUNT - 1);
            if (track_on) audio_stop_at_end(options & (AUTO_NEXT | NO_REPEAT));
        }
        column = 0;
        return 1;
    }
    if (fx_menu) {
        if (fx_row == FX_PICK) fx_edit = !fx_edit;
        else if (fx_row == FX_BYPASS_ROW) { fx_bypass = !fx_bypass; fx_dirty = 1; }
        if (!fx_edit) settings_save();
        column = 0;
        return 1;
    }
    if (menu && (gp5_tuner_shown() || about_page)) {
        toggle_menu();
        return 1;
    }
    if (guitar_menu) {
        column = 0;
        switch (selected_map) {
        case GUITAR_EFFECTS: enter_effects(); break;
        default: practice_enter(selected_map); break;
        case GUITAR_TUNER:
            gp5_tuner_sound(0);
            gp5_tuner_show();
            break;
        }
        return 1;
    }
    if (menu && !levels_menu && !music_menu) {
        column = 0;
        switch (selected_map) {
        case MAIN_LEVELS: levels_menu = 1; selected_map = map_index; return 1;
        case MAIN_OPTIONS: options_menu = OPTIONS_ROOT; selected_map = 0; return 1;
        case MAIN_MUSIC: music_menu = global_music() ? MUSIC_PLAYING : MUSIC_BROWSE; selected_map = playing_map < 0 ? 0 : playing_map; return 1;
        case MAIN_GUITAR: guitar_menu = 1; selected_map = GUITAR_TUNER; return 1;
        case MAIN_SPEEDRUN: demo_start(); return 1;
        case MAIN_ABOUT: stats_save(); about_page = ABOUT_BUILD; return 1;
        default:
            if (menu == 1) { toggle_menu(); return 1; }
            selected_map = resume_map >= 0 ? resume_map : map_index;
        }
    }
    if (menu && music_menu) {
        if (music_menu == MUSIC_PLAYING && selected_map == playing_map) {
            stop_track();
        } else {
            start_shuffle(SONG_COUNT - 1);
            play_track(selected_map);
        }
        return 1;
    }
    if (menu || finished || health <= 0) {
        stats_result();
        int carry = menu ? menu == 2 && !levels_menu && resume_map >= 0
                         : finished && health > 0 && exit_map >= 0;
        if (menu) map_index = selected_map;
        else if (finished && health > 0) map_index = carry ? exit_map : 0;
        restart();
        if (carry) {
            arsenal = progress.arsenal & 31;
            cells = progress.cells;
            rockets = progress.rockets;
            backpack = !!(progress.blue & 2);
            bullets = progress.bullets + ((progress.blue & 4) << 6);
            chaingun = progress.chain;
            health = progress.health;
            armor = progress.armor; blue_armor = progress.blue & 1;
            shells = progress.shells;
            has_shotgun = progress.shotgun;
            resume_checkpoint();
            checkpoint_time = gp5_ms();
        } else {
            save_inventory(map_index);
            save_progress(ENTRY_SIZE);
        }
        return 1;
    }
    /* A recessed switch can sit behind several open sector boundaries. */
    int sector = player.sector;
    float after = 0;
    for (unsigned i = 0; i < 16; i++) {
        Hit h = boundary(&player, sector, player.dx, player.dy, after);
        if (!h.edge || h.distance >= 64) break;
        /* A hand can reach a recessed switch through a low opening
           even when the player cannot fit through it (MAP22). */
        int n = h.edge->neighbor;
        if (!h.edge->action && (open_portal(sector, h.edge) ||
                (n >= 0 && !(h.edge->flags & 1) && ceilings[n] > floors[n] &&
                 floors[n] <= player_height() + 48 && ceilings[n] >= player_height() + 32))) {
            sector = h.edge->neighbor;
            after = h.distance;
            continue;
        }
        if (h.edge->action == 11 || h.edge->action == 51 || h.edge->action == 52 || h.edge->action == 124) {
            audio_effect(SWITCH);
            secret_exit = h.edge->action == 51 || h.edge->action == 124;
            finished = 1;
            column = 0;
            set_ring(GP5_LED_RGB(0, 32, 0));
            return 1;
        }
        unsigned type = h.edge->action;
        int key = door_key(type);
        if (key && !(keys & key)) {
            pickup_label = key == 1 ? "NEED BLUE KEY" : key == 2 ? "NEED YELLOW KEY" : "NEED RED KEY";
            pickup_ticks = 75;
            audio_effect(LAND);
            return 1;
        }
        if (key && type >= 99 && h.edge->tag) {
            press_switch(h.edge);
            open_tagged_doors(h.edge);
            audio_effect(SWITCH);
            return 1;
        }
        if (change_lighting(h.edge, 0) || ceiling_action(h.edge, 0) || activate_floor(h.edge, 0)) {
            press_switch(h.edge);
            audio_effect(SWITCH);
            return 1;
        }
        if (h.edge->tag && (type == 29 || type == 42 || type == 63 || type == 103 || type == 61 ||
                            (type >= 111 && type <= 116))) {
            press_switch(h.edge);
            open_tagged_doors(h.edge);
            audio_effect(DOOR);
            return 1;
        }
        /* Door specials are also present on the inner edge. Never schedule
           the room beyond an already-open door for automatic closure. */
        if (n >= 0 && (type == 1 || type == 31 || type == 117 || type == 118 || key) &&
            sectors[n].ceiling - sectors[n].floor < 48) {
            press_switch(h.edge);
            audio_effect(DOOR);
            open_door(n, ceilings[sector], type);
            return 1;
        }
        if (!open_portal(sector, h.edge)) break;
        sector = n;
        after = h.distance;
    }
    return 0;
}

static void interpolate_step(unsigned i, float *x, float *y)
{
    if (last_step[i]) {
        // Chase updates one group every tick. Interpolate the most recent
        // step over the following 16 ticks without changing collision state.
        float remaining = ((i - chase_phase) & 15u) / 16.0f;
        *x -= ((last_step[i] >> 4) - 4) * remaining;
        *y -= ((last_step[i] & 15) - 4) * remaining;
    }
}

// Distance to the first point inside the enemy's circular footprint.
// Near-surface ordering also works when the muzzle is already inside it.
static float hit_distance(float forward, float side, float radius)
{
    float square = radius * radius - side * side;
    if (square < 0) return -1;
    float low = 0, high = radius;
    for (int i = 0; i < 10; i++) {
        float mid = (low + high) * 0.5f;
        if (mid * mid <= square) low = mid;
        else high = mid;
    }
    if (forward < -high) return -1;
    return forward > high ? forward - high : 0;
}

#include "encounters.h"

static void damage_actor(int target, unsigned damage)
{
    if (waiting_actor(target)) return;
    if (strength[target] > damage) {
        strength[target] -= damage;
        if (spawns[target].imp >= 0) actor_sound(target, monster_voice(spawns[target].imp).pain);
        return;
    }
    alive[target] = DEATH_TICKS + 1;
    if (spawns[target].imp == BARREL) return;
    kills++;
    if (!demo.active) {
        stats[ST_KILLS]++;
        if (++streak > stats[ST_STREAK]) stats[ST_STREAK] = streak;
        if ((unsigned)kills > stats[ST_MAP_BEST]) stats[ST_MAP_BEST] = kills;
    }
    last_boss(spawns[target].imp);
    actor_sound(target, monster_voice(spawns[target].imp).death);
}

static void hurt_player(int damage)
{
    if (god_mode() || shield_ticks) return;
    unsigned skill = game_skill();
    if (skill == RELAXED) damage = (damage + 3) / 4;
    if (skill == EASY) damage = (damage + 1) / 2;
    if (skill == HARD || skill == EXPERT) damage += (damage + 1) / 2;
    int saved = blue_armor ? damage / 2 : damage / 3;
    if (saved > armor) saved = armor;
    armor -= saved;
    damage -= saved;
    damaged = 1;
    streak = 0;
    hurt_ticks = 18;
    health = health > damage ? health - damage : 0;
    audio_effect(health ? HURT : DEATH);
    set_ring(GP5_LED_RGB(32, 0, 0));
    if (!health) column = 0;
}

static int blast_damage(const Camera *origin, float x, float y, int sector)
{
    float dx = x - origin->x, dy = y - origin->y;
    int distance = (int)(fabsf(dx) > fabsf(dy) ? fabsf(dx) : fabsf(dy));
    if (distance >= 128 || !visible_from(origin, dx, dy, sector)) return 0;
    return 128 - distance;
}

static void explode_barrel(unsigned index)
{
    int before = kills;
    if (!demo.active) stats[ST_BARRELS]++;
    const Position *p = &positions[index];
    Camera origin = {.x=p->x, .y=p->y, .sector=p->sector};
    spark(p->x, p->y, floors[p->sector] + 28, 228);
    audio_effect(EXPLOSION);
    int damage = blast_damage(&origin, player.x, player.y, player.sector);
    if (damage) hurt_player(damage);
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (alive[i] != 1 || (spawns[i].imp < 0 && spawns[i].imp != BARREL)) continue;
        damage = blast_damage(&origin, positions[i].x, positions[i].y, positions[i].sector);
        if (damage) damage_actor(i, (damage + 9) / 10);
    }
    unsigned victims = kills - before;
    if (!demo.active) {
        stats[ST_BLAST_KILLS] += victims;
        if (victims > stats[ST_MULTI]) stats[ST_MULTI] = victims;
    }
}

/* Bound sound propagation independently of map size. */
static uint8_t heard[(SECTOR_CAPACITY + 7) / 8];
static void player_noise(void)
{
    if (noise_ticks > 120) return;
    noise_ticks = 150;
    unsigned short rooms[32];
    unsigned count = 1;
    rooms[0] = player.sector;
    for (unsigned i = 0; i < sizeof heard; i++) heard[i] = 0;
    heard[player.sector >> 3] |= 1u << (player.sector & 7);
    for (unsigned i = 0; i < count; i++) {
        const Sector *s = &sectors[rooms[i]];
        for (int j = s->first; j < s->first + s->count; j++) {
            const Edge *edge = edge_at(j);
            int n = edge->neighbor;
            if (n < 0 || (edge->flags & 64) || (heard[n >> 3] & (1u << (n & 7)))) continue;
            if (ceilings[n] <= floors[rooms[i]] || ceilings[rooms[i]] <= floors[n] ||
                ceilings[n] <= floors[n]) continue;
            heard[n >> 3] |= 1u << (n & 7);
            rooms[count++] = n;
            if (count == COUNT(rooms)) return;
        }
    }
}

/* A hit switch can be on the far side of several open sectors. */
static void hit_switch(float until)
{
    int sector = player.sector;
    int z = player_height() + 41;
    float after = 0;
    for (unsigned i = 0; i < 64; i++) {
        Hit hit = boundary(&player, sector, player.dx, player.dy, after);
        if (!hit.edge || hit.distance > until) return;
        const Edge *e = hit.edge;
        if (e->action == 24 || e->action == 46 || e->action == 47) {
            press_switch(e);
            if (e->action == 46) open_tagged_doors(e);
            else {
                Edge trigger = {.tag = e->tag, .action = e->action == 24 ? 5 : 22};
                activate_floor(&trigger, 1);
            }
            audio_effect(SWITCH);
            return;
        }
        sector = e->neighbor;
        if (sector < 0 || floors[sector] >= z || ceilings[sector] <= z) return;
        after = hit.distance;
    }
}

static void shoot(void)
{
    if (game_time() - shot_time < shot_length) return;
    int slot = active_slot();
    static const uint16_t duration[] = {0, 400, 400, 850, 115, 800, 115, 1100, 120, 1100};
    static const uint8_t cue[] = {0, PUNCH, PISTOL, SHOTGUN, PISTOL, ROCKET, PLASMA, BFG, SAW, DOUBLE_SHOT};
    Shot *projectile = 0;
    if (slot >= LAUNCHER && slot <= BIG_GUN) {
        for (int i = ENEMY_SHOTS; i < MAX_SHOTS; i++)
            if (!shots[i].life) { projectile = &shots[i]; break; }
        if (!projectile) return;
        if (slot == LAUNCHER) rockets--;
        else cells -= slot == BIG_GUN ? 40 : 1;
    } else if (slot == 3 || slot == SUPER_SHOTGUN) shells -= slot == 3 ? 1 : 2;
    else if (slot == 2 || slot == 4) bullets--;
    fired_slot = slot;
    reload_pending = slot == SUPER_SHOTGUN;
    fired_chain = slot == 4;
    fired_shotgun = slot == 3 || slot == SUPER_SHOTGUN;
    fired_fist = slot == 1 || slot == CHAINSAW;
    audio_effect(cue[slot]);
    if (slot != 1) player_noise();
    shot_time = game_time();
    shot_length = duration[slot];
    if (fired_chain) chain_phase ^= 1;
    int target = -1;
    float nearest = fired_fist ? 64.0f : 32768.0f;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (alive[i] != 1 || (spawns[i].imp < 0 && spawns[i].imp != BARREL))
            continue;
        float dx = positions[i].x - player.x, dy = positions[i].y - player.y;
        interpolate_step(i, &dx, &dy);
        float d = dx * player.dx + dy * player.dy;
        float cross = dx * player.dy - dy * player.dx;
        float radius = monster_radius(spawns[i].imp) + (fired_shotgun && d > 0 ? d * 0.06f : 0);
        float entry = hit_distance(d, cross, radius);
        if (entry >= 0 && entry < nearest && target_visible(i, dx, dy)) {
            nearest = entry;
            target = (int)i;
        }
    }
    if (projectile) {
        float speed = slot == PLASMA_GUN ? 14 : 10;
        float z = player_height() + 41;
        float slope = 0;
        if (target >= 0 && nearest > 1 && spawns[target].imp != 88)
            slope = (floors[positions[target].sector] - player_height()) / nearest;
        *projectile = (Shot){player.x, player.y, z, speed * player.dx, speed * player.dy,
                             speed * slope, player.sector, 200, slot, 0};
        if (!demo.active) stats[ST_SHOTS]++;
        return;
    }
    if (!fired_fist) {
        hit_switch(nearest);
        if (!demo.active) stats[ST_SHOTS]++;
        if (!demo.active && target >= 0) stats[ST_HITS]++;
    }
    if (target >= 0) {
        last_hit = target;
        hit_ticks = 14;
        spark(positions[target].x, positions[target].y, floors[positions[target].sector] + 36, 176);
        unsigned damage = slot == 1 && berserk ? 10 : slot == SUPER_SHOTGUN ? 7 : fired_shotgun ? 3 : 1;
        damage_actor(target, damage);
    }
}

void fw_foot_down(void)
{
    if (demo.active) { foot_pending = 0; demo_stop(); return; }
    if (menu && practice != GUITAR_METRONOME) {
        foot_pending = 0;
        toggle_menu();
        return;
    }
    foot_pending = 1;
    foot_time = gp5_ms();
}

void fw_foot_up(void)
{
    check_foot_hold();
    if (!foot_pending) return;
    foot_pending = 0;
    if (practice == GUITAR_METRONOME) practice_tap(foot_time);
    else if (!menu && !interact()) shoot();
}

static void launch(int actor)
{
    const Position *s = &positions[actor];
    int kind = spawns[actor].imp;
    enum Effect sound = monster_voice(kind).attack;
    int fireball = sound == FIRE_LAUNCH;
    float dx = player.x - s->x, dy = player.y - s->y;
    int target_z = player_height();
    if (rival >= 0) {
        if (alive[rival] != 1) return;
        dx = positions[rival].x - s->x;
        dy = positions[rival].y - s->y;
        target_z = floors[positions[rival].sector];
    }
    float distance = approx_range(dx, dy);
    if (sound == DEMON_BITE || (fireball && kind != 3005 && distance < 64)) {
        audio_actor(sound == DEMON_BITE ? DEMON_BITE : IMP_CLAW, (unsigned)distance, kind);
        if (distance < 64) {
            if (rival < 0) {
                if (visible(-dx, -dy, s->sector)) hurt_player(10);
            } else if (positions[rival].sector == s->sector) damage_actor(rival, 1);
        }
        return;
    }
    if ((kind == 64 || kind == 71) && rival < 0) {
        /* Both abilities reuse a fallen actor slot, respecting difficulty. */
        for (unsigned j = 0; j < SPAWN_COUNT; j++) {
            int victim = spawns[j].imp;
            if (alive[j] || victim < 0 || !spawn_enabled(&spawns[j])) continue;
            if (kind == 71) {
                if (victim != 3006) continue;
                positions[j] = *s;
            } else if (victim == 64 || victim == 7 || victim == 16 || victim == 88 || victim == 72 ||
                       victim == 3006 || positions[j].sector != s->sector ||
                       approx_range(positions[j].x - s->x, positions[j].y - s->y) > 80) continue;
            strength[j] = monster_health(victim);
            alive[j] = 1;
            if (kills > 0) kills--;
            actor_sound(j, monster_voice(victim).alert);
            return;
        }
    }
    float speed = kind == 16 || kind == 68 ? 5.0f : fireball ? 3.0f : 9.0f;
    unsigned volley = kind == 67 || kind == 7 || kind == 16 ? 3 : 1;
    float scale = speed / (distance < 1 ? 1 : distance);
    for (unsigned i = 0; i < ENEMY_SHOTS; i++) {
        if (shots[i].life) continue;
        float spread = volley == 3 ? 0.12f : volley == 2 ? -0.12f : 0;
        shots[i] = (Shot){s->x, s->y, floors[s->sector] + 36,
                           (dx + spread * dy) * scale, (dy - spread * dx) * scale,
                           (target_z - floors[s->sector]) * scale,
                           s->sector, 160, fireball && rival >= 0 ? 2 : fireball, actor + 1};
        if (!--volley) break;
    }
    audio_actor(sound, (unsigned)distance, kind);
}

static void projectile_impact(const Shot *s)
{
    int plasma = s->fireball == PLASMA_GUN;
    int big = s->fireball == BIG_GUN;
    spark(s->x, s->y, s->z, plasma ? 200 : big ? 112 : 228);
    audio_effect(plasma ? FIRE_IMPACT : EXPLOSION);
    if (plasma) return;
    Camera origin = {.x = s->x, .y = s->y, .sector = s->sector};
    if (!big) {
        int damage = blast_damage(&origin, player.x, player.y, player.sector);
        if (damage) hurt_player(damage);
    }
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (alive[i] != 1 || waiting_actor(i) || (spawns[i].imp < 0 && spawns[i].imp != BARREL)) continue;
        Position *p = &positions[i];
        int damage = blast_damage(&origin, p->x, p->y, p->sector);
        if (big && target_visible(i, p->x - player.x, p->y - player.y) &&
            (p->x - player.x)*s->dx + (p->y - player.y)*s->dy > 0) damage += 120;
        if (damage) damage_actor(i, (damage + 9) / 10);
    }
}

static void advance_shot(Shot *s)
{
    float after = -0.0001f;
    Camera origin = {.x = s->x, .y = s->y};
    int kind = s->sender ? spawns[s->sender - 1].imp : 0;
    if (kind == 66 && s->fireball == 1 && !(s->life & 15)) {
        float dx = player.x - s->x, dy = player.y - s->y;
        float scale = 3.0f / (1 + approx_range(dx, dy));
        s->dx = dx * scale;
        s->dy = dy * scale;
    }
    // Keep the entire step in open space, including across narrow sectors.
    for (int pass = 0; pass < 8; pass++) {
        Hit h = boundary(&origin, s->sector, s->dx, s->dy, after);
        if (!h.edge || h.distance > 1) break;
        int n = h.edge->neighbor;
        float z = s->z + s->dz * h.distance;
        if (n < 0 || (h.edge->flags & 1) || z <= floors[n] || z >= ceilings[n] || pass == 7) {
            s->life = 0;
            return;
        }
        s->sector = n;
        after = h.distance;
    }
    s->x += s->dx;
    s->y += s->dy;
    s->z += s->dz;
    s->life--;
    if (s->z <= floors[s->sector] || s->z >= ceilings[s->sector]) {
        s->life = 0;
        return;
    }
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (alive[i] != 1 || positions[i].sector != s->sector) continue;
        int other = spawns[i].imp;
        int mine = s->fireball >= LAUNCHER;
        if (other != BARREL && ((!mine && (!kind || other == kind)) || other < 0 || waiting_actor(i))) continue;
        float dx = s->x - positions[i].x, dy = s->y - positions[i].y;
        int radius = other == BARREL ? 16 : monster_radius(other);
        if (dx*dx + dy*dy < radius*radius && (other == 88 || s->z <= floors[s->sector] + (other == BARREL ? 42 : 56))) {
            if (mine) {
                hit_ticks = 14;
                last_hit = i;
                if (!demo.active) stats[ST_HITS]++;
            }
            damage_actor(i, !mine ? 1 : s->fireball == BIG_GUN ? 40 : s->fireball == LAUNCHER ? 8 : 2);
            /* A surviving enemy can spend the next attack on the aggressor. */
            if (kind && alive[i] == 1 && other > 0 && other != 72 && other != 88 &&
                alive[s->sender - 1] == 1) {
                attacker = i;
                rival = s->sender - 1;
                attack_ticks = 36;
            }
            s->life = 0;
            return;
        }
    }
    float dx = player.x - s->x, dy = player.y - s->y;
    if (s->fireball < LAUNCHER && player.sector == s->sector && dx * dx + dy * dy < 14 * 14 &&
        s->z > player_height() && s->z < player_height() + 56) {
        s->life = 0;
        hurt_player(kind == 16 ? 20 : 10);
    }
}

static int step_actor(unsigned i, int sx, int sy)
{
    Position *p = &positions[i];
    Camera at = {.x = p->x, .y = p->y};
    Hit hit = boundary(&at, p->sector, sx, sy, -0.0001f);
    int sector = p->sector;
    if (hit.edge && hit.distance <= 1) {
        int kind = spawns[i].imp;
        if (kind == 3006 || kind == 3005 || kind == 71) {
            if (!open_portal(sector, hit.edge)) return 0;
        } else if (!can_step(sector, hit.edge, floors[sector])) return 0;
        sector = hit.edge->neighbor;
    }
    if (!inside(sector, p->x + sx, p->y + sy)) return 0;
    last_step[i] = (uint8_t)(((sx + 4) << 4) | (sy + 4));
    p->x += sx;
    p->y += sy;
    p->sector = sector;
    return 1;
}

/* Stagger sight and collision work across 16 ticks. Only alerted enemies
   near the player move, and a step can cross only an open sector boundary. */
static void chase(void)
{
    arena_wave();
    if ((level_ticks & 31) == 1) route_count = 0;
    for (unsigned i = chase_phase; i < SPAWN_COUNT; i += 16) {
        last_step[i] = 0;
        Position *p = &positions[i];
        int kind = spawns[i].imp;
        if (alive[i] != 1 || kind < 0 || kind == 72 || kind == 88 ||
            waiting_actor(i) || (int)i == attacker) continue;
        float dx = player.x - p->x, dy = player.y - p->y;
        float range = fabsf(dx) + fabsf(dy);
        int heard_noise = noise_ticks && (heard[p->sector >> 3] & (1u << (p->sector & 7)));
        int alerted = heard_noise || (noticed[i >> 3] & (1u << (i & 7)));
        if (range > (alerted ? 512 : cloak_ticks ? 96 : 320)) continue;
        if ((!alerted || p->sector != player.sector) && !visible(-dx, -dy, p->sector)) {
            if (!alerted) continue;
            if (!route_count || pursuit[0].sector != player.sector) route_pursuers();
            for (unsigned n = 1; n < route_count; n++) {
                if (pursuit[n].sector != p->sector) continue;
                dx = pursuit[n].x - p->x;
                dy = pursuit[n].y - p->y;
                range = fabsf(dx) + fabsf(dy);
                break;
            }
            if (range < 1) continue;
        } else if (range < 55) continue;
        notice(i);
        int sx = (int)(dx * 4 / range), sy = (int)(dy * 4 / range);
        if (step_actor(i, sx, sy)) continue;
        /* Slide along walls, biasing left or right to separate a crowd. */
        int dir = (i & 1) ? 1 : -1;
        if (!step_actor(i, sy * dir, -sx * dir))
            step_actor(i, -sy * dir, sx * dir);
    }
    chase_phase = (chase_phase + 1) & 15;
    if (!(level_ticks & 1023)) {
        for (unsigned j = 0; j < SPAWN_COUNT; j++) {
            unsigned i = (j + scan_from) % SPAWN_COUNT;
            if (alive[i] != 1 || !(noticed[i >> 3] & (1u << (i & 7)))) continue;
            unsigned d = approx_range(player.x - positions[i].x, player.y - positions[i].y);
            if (d > 512) continue;
            int kind = spawns[i].imp;
            audio_ambient(monster_voice(kind).alert, d, kind);
            break;
        }
    }
}

#ifdef __wasm__
static uint32_t profile[ST_COUNT + 3];
uint32_t *preview_profile(void)
{
    sync_plucks();
    for (unsigned i = 0; i < ST_COUNT; ++i) profile[i] = stats[i];
    profile[ST_COUNT] = current_settings();
    profile[ST_COUNT + 1] = control_word(0);
    profile[ST_COUNT + 2] = control_word(1);
    return profile;
}

int preview_apply_profile(void)
{
    if (demo.active || !valid_settings(profile[ST_COUNT]) || !save_words(profile[ST_COUNT+1], profile[ST_COUNT+2])) return 0;
    for (unsigned i = 0; i < ST_COUNT; ++i) stats[i] = profile[i];
    if (current_settings() != profile[ST_COUNT]) apply_settings(profile[ST_COUNT]);
    stats_save();
    settings_save();
    return 1;
}

int preview_in_menu(void) { return menu != 0; }
void preview_checkpoint(void)
{
    if (demo.active) return;
    settings_save();
    if (!menu) {
        stats_result();
        save_checkpoint();
        stats_save();
    }
}
void preview_back(void) { toggle_menu(); }
#endif

int guitar_tools_active(void) { return fx_menu || gp5_tuner_shown() || input_meter(); }
int tuner_active(void) { return gp5_tuner_shown(); }

/* Track destinations, not redraw requests. Dial turns, notes, live file
   updates and the browser's forced frames must leave a wipe in progress. */
static void check_page(void)
{
    enum { MAIN = 1, LEVELS, MUSIC, GUITAR, EFFECTS, TUNER, OPTIONS,
           ABOUT_FIRST = OPTIONS + 1 + COUNT(option_groups), RESULT = ABOUT_FIRST + ABOUT_PAGES, GAME };
    int page = practice ? GAME + MAP_COUNT + practice : learning ? TUNER : options_menu ? OPTIONS + options_menu - OPTIONS_ROOT : fx_menu ? EFFECTS : gp5_tuner_shown() ? TUNER : music_menu ? MUSIC :
               levels_menu ? LEVELS : about_page ? ABOUT_FIRST + about_page - 1 : guitar_menu ? GUITAR :
               menu ? MAIN : (finished && !demo.active) || health <= 0 ? RESULT :
               GAME + map_index;
    if (displayed_page == page) return;
#ifdef __NDS32__
    wiping = 1; /* The physical display starts with the boot logo. */
#else
    wiping = displayed_page != 0; /* The site handles its own startup logo. */
#endif
    displayed_page = page;
    menu_slide = 0;
    selection_time = wipe_start = gp5_ms();
    column = 0;
}

static void game_tick(enum GuitarNote note, int attack);

void fw_tick(void)
{
    if (settings_pending && menu && gp5_ms() - settings_time >= 2000) {
        settings_pending = !settings_save();
        settings_time = gp5_ms();
    }
    if (practice) practice_tick();
    advance_track();
    stats_result();
    if (about_page == ABOUT_STATS) sync_plucks();
    check_foot_hold();
    if (displayed_page) check_page();
    if (hurt_ticks && !--hurt_ticks && health && !finished) set_ring(FOOTSWITCH_IDLE);
    update_menu_light();
    if (fx_menu || gp5_tuner_shown()) return;
    int attack;
    enum GuitarNote note = guitar_poll(&attack);
#ifdef __wasm__
    /* The preview supplies keyboard and touch commands in place of guitar notes. */
    if (menu && attack) {
        if (note == TURN_LEFT || note == TURN_RIGHT)
            select_map(note == TURN_LEFT ? -1 : 1);
        if (note == USE || note == FIRE) interact();
        return;
    }
#endif
    /* Consume plucks while paused so they cannot trigger actions on resume. */
    if (menu) return;
    if (!demo.active) {
        if (attack) gp5_log("guitar %d", (int)note);
        game_tick(note, attack);
        return;
    }
    /* A faster clock for watching, never a movement multiplier. Simulate
       every 10 ms input, enemy, cooldown, hazard and lift in order. */
    unsigned steps = demo.rate;
    demo.fast = steps > 1 && demo.remaining > 12 && (demo.note == USE || demo.note == QUIET);
    if (demo.fast) steps = demo.remaining < 16 ? demo.remaining : 16;
    uint32_t start = gp5_ms();
    for (unsigned i = 0; i < steps; i++) {
        if (!demo_input(&note, &attack)) return;
        game_tick(note, attack);
        if (!health) demo.failed = 1;
        /* Bound a burst so USB, audio and drawing still get serviced. */
        if (finished || demo.failed || gp5_ms() - start >= 4) return;
    }
}

static void game_tick(enum GuitarNote note, int attack)
{
    if (attack && note == USE)
        interact();
    staged = 0;
    if (finished || health <= 0)
        return;
    if (!demo.active && gp5_ms() - checkpoint_time >= 120000u) {
        save_checkpoint();
        stats_save();
    }
    if (attack && note == NEXT_WEAPON) {
        int slot = active_slot();
        do slot = slot % LAST_SLOT + 1; while (!available_slot(slot));
        selected_slot = slot;
    }
    level_ticks++;
    if (suit_ticks) suit_ticks--;
    if (vision_ticks) vision_ticks--;
    if (noise_ticks) noise_ticks--;
    if (bonus_ticks) bonus_ticks--;
    if (warp_ticks) warp_ticks--;
    if (shield_ticks) shield_ticks--;
    if (cloak_ticks) cloak_ticks--;
    if (!demo.active && ++play_ticks == 100) {
        stats[ST_SECONDS]++;
        play_ticks = 0;
    }
    if (pickup_ticks) pickup_ticks--;
    if (hit_ticks) hit_ticks--;
    tick_doors();
    tick_timed_doors();
    if (reload_pending && game_time() - shot_time >= 600) {
        reload_pending = 0;
        audio_effect(DOUBLE_LOAD);
    }
    if (switch_wait && !--switch_wait) audio_effect(SWITCH_OFF);
    tick_platforms();
    tick_presses();
    if (!health) return;
    chase();
#ifdef __wasm__
    /* The keyboard can hold several commands while another key is tapped. */
    extern unsigned preview_buttons;
    unsigned buttons = (demo.active ? 0 : preview_buttons) | (1u << note);
    int turning = !!(buttons & (1u << TURN_LEFT)) - !!(buttons & (1u << TURN_RIGHT));
    int forward = !!(buttons & ((1u << FORWARD) | (1u << RUN))) - !!(buttons & (1u << BACKWARD));
    int side = !!(buttons & (1u << STRAFE_RIGHT)) - !!(buttons & (1u << STRAFE_LEFT));
    int firing = buttons & (1u << FIRE);
    int classic = buttons & (1u << 16);
    int repeat_fire = classic || active_slot() == 4;
    float speed = buttons & ((1u << 17) | (1u << RUN)) ? 5.0f : classic ? 1.75f : 2.5f;
#else
    int turning = (note == TURN_LEFT) - (note == TURN_RIGHT);
    int forward = (note == FORWARD || note == RUN) - (note == BACKWARD);
    int side = (note == STRAFE_RIGHT) - (note == STRAFE_LEFT);
    int firing = note == FIRE;
    int repeat_fire = active_slot() == 4;
    const float speed = note == RUN ? 5.0f : 2.5f;
#endif
    if (active_slot() == CHAINSAW || active_slot() == PLASMA_GUN) repeat_fire = 1;
    if (para_pending && gp5_ms() - para_time >= 160) forward = 1;
    if (firing && ((attack && note == FIRE) || (repeat_fire && game_time()-shot_time >= shot_length)))
        shoot();
    if (turning) {
        angle = (angle + 2 * turning) % 360;
        face();
    }
    int moved = 0;
    if (forward || side) {
        float old_x = player.x, old_y = player.y;
        float pace = forward && side ? speed * 0.707107f : speed;
        move((forward * player.dx + side * player.dy) * pace, 0);
        if (!finished && warp_ticks != 18)
            move(0, (forward * player.dy - side * player.dx) * pace);
        moved = player.x != old_x || player.y != old_y;
        if (moved) stride++;
    }
    if (moved && walk_sway < 8) walk_sway++;
    else if (!moved && walk_sway) walk_sway--;
    if (finished) return;
    if (eye_offset <= 0 || !on_ledge()) settle_camera();
    audio_room(ceilings[player.sector] - floors[player.sector]);
    if (eye_offset <= 0) visit_floor(player.sector, sector_type(&sectors[player.sector]));
    if (!health) return;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        const Spawn *item = &spawns[i];
        if (!alive[i] || item->imp >= 0 || item->imp == BARREL || item->imp == -14 || item->imp <= -30000)
            continue;
        int sector = positions[i].sector;
        if (sector != player.sector && !pickup_key(item->imp)) continue;
        float dx = item->x - player.x, dy = item->y - player.y;
        if (dx * dx + dy * dy > 24 * 24) continue;
        /* A key can sit on a narrow pedestal, e.g. E1M7. Check full player
           height and line of sight so a nearby key behind a wall stays put. */
        if (sector != player.sector &&
            (floors[sector] > player_height() + 56 || !visible(dx, dy, sector))) continue;
        if (item->imp == -8) {
            backpack = 1;
            bullets += 10;
            shells += 4;
            rockets++;
            cells += 20;
            pickup_label = "BACKPACK";
        } else if (item->imp == -82 || (item->imp <= -2003 && item->imp >= -2006)) {
            int slot = item->imp == -82 ? SUPER_SHOTGUN : item->imp == -2005 ? CHAINSAW :
                       item->imp == -2006 ? BIG_GUN : item->imp == -2004 ? PLASMA_GUN : LAUNCHER;
            int limit = slot == CHAINSAW ? 0 : slot == SUPER_SHOTGUN || slot == LAUNCHER ? 50 : 300;
            if (owns_slot(slot) && slot_ammo(slot) >= (limit << backpack)) continue;
            if (!owns_slot(slot)) selected_slot = slot;
            arsenal |= 1u << (slot - LAUNCHER);
            if (slot == LAUNCHER) rockets += 2;
            if (slot == PLASMA_GUN || slot == BIG_GUN) cells += 40;
            if (slot == SUPER_SHOTGUN) shells += 8;
            static const char *const labels[] = {"LAUNCHER", "PLASMA", "BFG", "CHAINSAW", "DOUBLE SHOTGUN"};
            pickup_label = labels[slot - LAUNCHER];
        } else if (item->imp == -2010 || item->imp == -2046) {
            if (rockets >= (50u << backpack)) continue;
            rockets += item->imp == -2010 ? 1 : 5;
            pickup_label = "ROCKETS";
        } else if (item->imp == -2047 || item->imp == -17) {
            if (cells >= (300u << backpack)) continue;
            cells += item->imp == -2047 ? 20 : 100;
            pickup_label = "CELLS";
        } else if (item->imp == -2023) {
            berserk = 1;
            if (health < 100) health = 100;
            pickup_label = "BERSERK";
        } else if (item->imp == -2022) {
            shield_ticks = 3000;
            pickup_label = "INVULNERABILITY";
        } else if (item->imp == -2024) {
            cloak_ticks = 6000;
            pickup_label = "INVISIBILITY";
        } else if (item->imp == -2025) {
            suit_ticks = 6000;
            pickup_label = "RADIATION SUIT";
        } else if (item->imp == -2026) {
            full_map = 1;
            pickup_label = "AREA MAP";
        } else if (item->imp == -2045) {
            vision_ticks = 12000;
            pickup_label = "LIGHT GOGGLES";
        } else if (item->imp == -2002 || item->imp == -2007 || item->imp == -2048) {
            if (bullets >= (200 << backpack) && (chaingun || item->imp != -2002)) continue;
            if (item->imp == -2002) chaingun = 1;
            bullets += item->imp == -2002 ? 20 : item->imp == -2048 ? 50 : 10;
            pickup_label = item->imp == -2002 ? "CHAINGUN" : "BULLETS";
        } else if (item->imp == -2001 || item->imp == -2008 || item->imp == -2049) {
            if (shells >= (50 << backpack) && (item->imp != -2001 || has_shotgun)) continue;
            pickup_label = item->imp == -2001 ? "SHOTGUN" : "SHELLS";
            if (item->imp == -2001) has_shotgun = 1;
            shells += item->imp == -2049 ? 20 : item->imp == -2001 ? 8 : 4;
        } else if (pickup_key(item->imp)) {
            int key = pickup_key(item->imp);
            if (keys & key) continue;
            keys |= key;
            pickup_label = key == 1 ? "BLUE KEY" : key == 2 ? "YELLOW KEY" : "RED KEY";
        } else if (item->imp == -2018 || item->imp == -2019) {
            int value = item->imp == -2019 ? 200 : 100;
            if (armor >= value) continue;
            blue_armor = value == 200;
            armor = value;
            pickup_label = blue_armor ? "MEGA ARMOR" : "ARMOR";
        } else if (item->imp == -2015) {
            if (armor >= 200) continue;
            armor++;
            pickup_label = "ARMOR BONUS";
        } else if (item->imp == -83) {
            health = armor = 200;
            blue_armor = 1;
            pickup_label = "MEGASPHERE";
        } else if (item->imp == -2014 || item->imp == -2013) {
            if (health >= 200) continue;
            health += item->imp == -2013 ? 100 : 1;
            if (health > 200) health = 200;
            pickup_label = item->imp == -2013 ? "SOULSPHERE" : "HEALTH BONUS";
        } else {
            if (health >= 100) continue;
            pickup_label = item->imp == -2012 ? "MEDIKIT" : "STIMPACK";
            health += item->imp == -2012 ? 25 : 10;
            if (health > 100) health = 100;
        }
        if (rockets > (50u << backpack)) rockets = 50u << backpack;
        if (cells > (300u << backpack)) cells = 300u << backpack;
        if (bullets > (200 << backpack)) bullets = 200 << backpack;
        if (shells > (50 << backpack)) shells = 50 << backpack;
        bonus_ticks = 14;
        if (!demo.active) stats[ST_PICKUPS]++;
        int power = item->imp == -83 || item->imp == -2013 || item->imp == -2045 ||
                    (item->imp <= -2022 && item->imp >= -2026);
        audio_effect(power ? POWERUP : PICKUP);
        pickup_ticks = 75;
        alive[i] = 0;
    }
    for (unsigned i = 0; i < MAX_SHOTS && health > 0; i++)
        if (shots[i].life) {
            advance_shot(&shots[i]);
            if (shots[i].fireball && !shots[i].life) {
                if (i >= ENEMY_SHOTS) projectile_impact(&shots[i]);
                else audio_effect(FIRE_IMPACT);
            }
        }
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (alive[i] <= 1) continue;
        if (--alive[i] == DEATH_TICKS - 5 && spawns[i].imp == BARREL) explode_barrel(i);
        if (alive[i] == 1) alive[i] = 0;
    }

    if (attacker >= 0) {
        if (alive[attacker] != 1 || --attack_ticks == 0) attacker = -1;
        else if (attack_ticks == 12) launch(attacker);
        else if (attack_ticks > 12 && rival < 0 && spawns[attacker].imp == 3006) {
            /* The skull's wind-up is a short rush, still stopped by walls. */
            Position *p = &positions[attacker];
            float dx = player.x - p->x, dy = player.y - p->y;
            float distance = approx_range(dx, dy);
            if (distance > 30) step_actor(attacker, dx * 4 / distance, dy * 4 / distance);
        }
    }
    uint32_t now = game_time();
    if (attacker >= 0 || (int32_t)(now - next_damage) < 0 || health <= 0) return;
    unsigned skill = game_skill();
    next_damage = now + (skill == EXPERT ? 540 : skill == RELAXED ? 1400 : 900);
    unsigned i = scan_from;
    for (unsigned checked = 0; checked < SPAWN_COUNT; checked++, i++) {
        if (i >= SPAWN_COUNT) i = 0;
        int kind = spawns[i].imp;
        if (alive[i] != 1 || kind < 0 || kind == 72 || kind == 88 || waiting_actor(i)) continue;
        float dx = positions[i].x - player.x, dy = positions[i].y - player.y;
        if (cloak_ticks && dx * dx + dy * dy > 80 * 80) continue;
        int reach = kind == 16 || kind == 7 ? 512 : 224;
        if (dx * dx + dy * dy < reach * reach && visible(dx, dy, positions[i].sector)) {
            notice(i);
            int bite = kind == 3006 ? 128 : 64;
            if (monster_voice(kind).attack == DEMON_BITE && dx*dx + dy*dy >= bite * bite) continue;
            attacker = (int)i;
            rival = -1;
            scan_from = i + 1;
            attack_ticks = 36;
            break;
        }
    }
}

static int shade(int light, float d)
{
    int value = light / 32 + frame_light - (int)(d / 256);
    return value < 0 ? 0 : value > 7 ? 7 : value;
}

static void draw_status_column(int x, int offset);

// Frame indices follow the four patch families in the WAD packer.
enum { PISTOL_IDLE = 0, PISTOL_FLASH = 4, SHOTGUN_IDLE = 5, SHOTGUN_FLASH = 9,
       CHAIN_IDLE = 11, CHAIN_FLASH = 13, FIST_IDLE = 15, STATUS_TOP = HEIGHT - 16 };
static void weapon_column(int x, int offset, int frame, int bob)
{
    const uint8_t *rect = TILE(ART+ART_FRAMES) + frame*10;
    int left = (int16_t)(rect[0] | rect[1]<<8);
    int top = (int16_t)(rect[2] | rect[3]<<8) + bob;
    int w = rect[4] | rect[5]<<8, h = rect[6] | rect[7]<<8;
    int u = x - left;
    if (u < 0 || u >= w) return;
    int first = ART + ART_FRAMES + (rect[8] | rect[9]<<8) + u/32;
    int columns = (w+31)/32;
    for (int y = top < 0 ? 0 : top; y < STATUS_TOP && y < top+h; y++) {
        int v = y-top;
        int c = texel(TEXTURE(first + v/32*columns), (v%32)*32 + u%32);
        if (c != 255) strip[y][offset] = colors[7][c];
    }
}

static void draw_weapon(int x, int offset)
{
    unsigned t = (demo.active ? game_time() : last_frame) - shot_time;
    int bob = walk_sway ? (stride/5) & 3 : 0;
    int gun, flash = -1;
    int slot = t >= shot_length ? active_slot() : fired_slot;
    if (slot >= LAUNCHER) {
        static const uint8_t first[] = {19, 22, 25, 28, 30};
        gun = first[slot - LAUNCHER];
        if (t < shot_length) {
            if (slot == SUPER_SHOTGUN) {
                if (t < 115) flash = gun + 4;
                else if (t < 950) gun += t < 340 ? 1 : t < 720 ? 2 : 3;
            } else if (slot == CHAINSAW) gun += (t / 50) & 1;
            else {
                if (t < 105) flash = gun + 2;
                if (t < shot_length / 2) gun++;
            }
        }
        if (slot == CHAINSAW) bob = (last_frame / 40) & 1;
    } else if (t >= shot_length) {
        gun = slot == 4 ? CHAIN_IDLE : slot == 3 ? SHOTGUN_IDLE :
              slot == 2 ? PISTOL_IDLE : FIST_IDLE;
    } else if (fired_fist) {
        gun = FIST_IDLE + (t < 75 ? 1 : t < 180 ? 2 : t < 290 ? 3 : 1);
    } else if (fired_shotgun) {
        gun = SHOTGUN_IDLE + (t < 120 ? 0 : t < 255 ? 1 : t < 400 ? 2 :
                              t < 535 ? 3 : t < 680 ? 2 : t < 795 ? 1 : 0);
        if (t < 115) flash = SHOTGUN_FLASH + (t >= 55);
    } else if (fired_chain) {
        gun = CHAIN_IDLE + chain_phase;
        if (t < 85) flash = CHAIN_FLASH + chain_phase;
    } else {
        gun = PISTOL_IDLE + (t < 115 ? 1 : t < 225 ? 2 : t < 340 ? 3 : 0);
        if (t < 100) flash = PISTOL_FLASH;
    }
    weapon_column(x,offset,gun,bob == 3 ? 1 : bob);
    if (flash >= 0) weapon_column(x,offset,flash,bob == 3 ? 1 : bob);
}

/* Each atlas tile is downsampled to 32x32, but repeats at its WAD dimensions. */
static void wall_span(int first, int last, int offset, float *depth, float d, int light, const Edge *e,
                      int tex, float along, float anchor)
{
    if (first > last) return;
    const WallSize *size = &wall_sizes[tex];
    int frames = size->width >> 12;
    Texture overlay = 0;
    if (frames == 15) {
        unsigned id = (e->flags >> 7) & 127;
        if ((pressed[id >> 3] & (1u << (id & 7))) || (switch_wait && returning_switch == id))
            overlay = TEXTURE(tex + 1);
    } else if (frames) {
        int phase = size->height >> 12;
        tex += (int)((last_frame / 225 + phase) % frames) - phase;
        size = &wall_sizes[tex];
    }
    int u = ((int)(along * (8192.0f / (size->width & 4095))) >> 8) & 31;
    Texture tile = TEXTURE(tex);
    float scale = 8192.0f / (size->height & 4095);
    float step = scale * d / FOCUS;
    int v = (int)(anchor * scale + (first + .5f - HEIGHT/2) * step);
    int increment = (int)(step + .5f);
    for (int y = first; y <= last; y++, v += increment) {
        unsigned pixel = ((v >> 8) & 31)*32 + u;
        unsigned c = overlay ? texel(overlay, pixel) : 255;
        strip[y][offset] = colors[light][c == 255 ? texel(tile, pixel) : c];
        depth[y] = d;
    }
}

static void render_column(int x, int offset)
{
    float depth[HEIGHT];
    float side = ((float)x + 0.5f - WIDTH / 2) / FOCUS;
    float dx = view.dx + view.dy * side, dy = view.dy - view.dx * side;
    float eye = frame_eye;
    int top = 0, bottom = HEIGHT - 1, sec = view.sector;
    float after = -0.0001f;
    for (int y = 0; y < HEIGHT; y++) {
        strip[y][offset] = colors[2][96];
        depth[y] = 32768;
    }
    for (int pass = 0; pass < 64 && top <= bottom; pass++) {
        const Sector *s = &sectors[sec];
        Hit h = boundary(&view, sec, dx, dy, after);
        if (!h.edge)
            break;
        float d = h.distance < 0.1f ? 0.1f : h.distance;
        int ambient = sector_light(s, last_frame);
        int light = shade(ambient, d);
        float scale = FOCUS / d;
        int ceiling_y = (int)(HEIGHT / 2 - (ceilings[sec] - eye) * scale);
        int floor_y = (int)(HEIGHT / 2 - (floors[sec] - eye) * scale);
        Texture ceiling_texture = TEXTURE(s->ceiling_tile);
        while (top <= bottom && top < ceiling_y) {
            float z = (eye - ceilings[sec]) * FOCUS / ((float)top + 0.5f - HEIGHT / 2);
            int u, v;
            if (s->sky) {
                u = (x / 3 - angle / 3) & 31;
                v = top * 32 / HEIGHT;
            } else {
                u = (int)((view.x + dx * z) * 0.5f) & 31;
                v = (int)((view.y + dy * z) * 0.5f) & 31;
            }
            strip[top][offset] = colors[light][texel(ceiling_texture, v * 32 + u)];
            depth[top++] = z;
        }
        int floor_tile = s->flat;
        unsigned frames = s->animation & 255;
        if (frames > 1) floor_tile += (last_frame / 175) % frames;
        Texture floor_texture = TEXTURE(floor_tile);
        while (bottom >= top && bottom > floor_y) {
            float z = (eye - floors[sec]) * FOCUS / ((float)bottom + 0.5f - HEIGHT / 2);
            int u = (int)((view.x + dx * z) * 0.5f) & 31;
            int v = (int)((view.y + dy * z) * 0.5f) & 31;
            strip[bottom][offset] = colors[shade(ambient, z)][texel(floor_texture, v * 32 + u)];
            depth[bottom--] = z;
        }
        const Edge *e = h.edge;
        int n = e->neighbor;
        int high = bottom + 1, low = bottom + 1;
        if (n >= 0) {
            high = (int)(HEIGHT / 2 - (ceilings[n] - eye) * scale);
            low = (int)(HEIGHT / 2 - (floors[n] - eye) * scale);
        }
        float along = h.along + e->x_offset;
        if (e->action == 48) along += (level_ticks * 35 / 100) & 255;
        float origin = e->y_offset - eye;
        if (n < 0) {
            int anchor = (e->flags & 16) ? floors[sec] : ceilings[sec];
            wall_span(top, bottom, offset, depth, d, light, e, e->middle, along, origin + anchor);
        } else {
            int upper_anchor = (e->flags & 8) ? ceilings[sec] : ceilings[n];
            int lower_anchor = (e->flags & 16) ? ceilings[sec] : floors[n];
            int lower_start = ceilings[n] > floors[n] ? low+1 : high;
            wall_span(top, bottom < high ? bottom : high-1, offset, depth, d, light, e,
                      e->upper, along, origin + upper_anchor);
            wall_span(top > lower_start ? top : lower_start, bottom, offset, depth, d, light, e,
                      e->lower, along, origin + lower_anchor);
        }
        if (n < 0 || ceilings[n] <= floors[n])
            break;
        if (top < high)
            top = high;
        if (bottom > low)
            bottom = low;
        after = h.distance;
        sec = n;
    }

    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (!alive[i])
            continue;
        const Spawn *s = &spawns[i];
        if (s->imp == -14 || waiting_actor(i)) continue;
        float ax = positions[i].x - view.x, ay = positions[i].y - view.y;
        interpolate_step(i, &ax, &ay);
        float d = ax * view.dx + ay * view.dy;
        if (d < 2)
            continue;
        float lateral = ax * view.dy - ay * view.dx;
        int radius = monster_radius(s->imp);
        float u = (side * d - lateral + radius) * (16.0f / radius);
        if (u < 0 || u >= 32)
            continue;
        float base = HEIGHT / 2 + (eye - floors[positions[i].sector]) * FOCUS / d;
        static const uint8_t walk_pose[] = {0, 1, 7, 8};
        int pose = last_step[i] ? walk_pose[(last_frame / 160 + i) & 3] : 0;
        int height = radius > 18 ? 76 : 56;
        if (s->imp == 16) height = 104;
        if (s->imp == 88) {
            /* The target is visible at the top of the recess through the slit. */
            height = 32;
            base = HEIGHT / 2 + (eye - ceilings[positions[i].sector] + height) * FOCUS / d;
        }
        if (s->imp == 3006 || s->imp == 71 || s->imp == 3005) {
            height = s->imp == 3006 ? 28 : 44;
            base -= (12 + (int)((last_frame / 100 + i) & 3)) * FOCUS / d;
        }
        if (s->imp == BARREL) {
            pose = alive[i] == 1 ? (int)((last_frame / 160 + i) % 2)
                                 : 2 + (DEATH_TICKS + 1 - alive[i]) / 6;
            height = alive[i] == 1 ? 36 : 52;
        } else if (s->imp <= -30000) {
            int frames = -30000 - s->imp;
            pose = (last_frame / 160 + i) % frames;
            height = frames == 2 ? 34 : 48;
        } else if (s->imp < 0) {
            unsigned phase = (last_frame / 100 + i) & 7;
            base -= (phase <= 4 ? phase : 8 - phase) * FOCUS / d;
            pose = 0;
            height = 18;
        }
        else if (alive[i] > 1) {
            int phase = (DEATH_TICKS + 1 - alive[i]) / (extra_poses(s) ? 8 : 10);
            pose = phase == 3 ? 13 : 4 + phase;
            height -= 12 * phase;
        } else if ((int)i == last_hit && hit_ticks > 4) {
            pose = 9;
        } else if ((int)i == attacker) {
            pose = attack_ticks > 12 ? 2 : 3;
        } else {
            pose = side_pose(i, ax, ay, &u, pose);
        }
        int sprite_light = shade(sector_light(&sectors[positions[i].sector], last_frame), d);
        Texture sprite_texture = TEXTURE((s->tile & 2047) + pose);
        for (int y = 0; y < HEIGHT; y++) {
            float v = 32 + (y - base) * d * (32.0f / (height * FOCUS));
            if (v < 0 || v >= 32 || depth[y] <= d)
                continue;
            int c = texel(sprite_texture, (int)v * 32 + (int)u);
            if (c != 255) {
                /* Dither translucent actors against the already drawn scene. */
                if (s->imp == 58 && ((x + y + last_frame / 100) & 1)) continue;
                strip[y][offset] = colors[s->imp == 58 ? 0 : sprite_light][c];
                depth[y] = d;
            }
        }
    }
    for (unsigned i = 0; i < MAX_SHOTS; i++) {
        const Shot *s = &shots[i];
        if (!s->life) continue;
        float ax = s->x - view.x, ay = s->y - view.y;
        float d = ax * view.dx + ay * view.dy;
        if (d < 2) continue;
        float scale = FOCUS / d;
        int cx = WIDTH / 2 + (int)((ax * view.dy - ay * view.dx) * scale);
        int cy = HEIGHT / 2 + (int)((eye - s->z) * scale);
        int r = 1 + (int)((s->fireball ? 6 : 2) * scale);
        if (r > 12) r = 12;
        int ox = x - cx;
        if (ox < -r || ox > r) continue;
        int sprite = s->fireball == 1 ? ((s->life / 8) & 1 ? BALL_A : BALL_B) : -1;
        for (int y = cy - r; y <= cy + r; y++) {
            int oy = y - cy, dist = ox * ox + oy * oy;
            if (y < 0 || y >= HEIGHT || depth[y] <= d) continue;
            int color;
            if (sprite >= 0) {
                int u = (ox + r) * 32 / (2 * r + 1);
                int v = (oy + r) * 32 / (2 * r + 1);
                color = texel(TEXTURE(sprite), v * 32 + u);
                if (color == 255) continue;
            } else {
                if (dist > r*r) continue;
                color = dist < r*r/3 ? 4 : s->fireball == PLASMA_GUN ? 200 :
                        s->fireball == BIG_GUN ? 112 : s->fireball ? 224 + (s->life & 3) : 231;
            }
            strip[y][offset] = colors[7][color];
            depth[y] = d;
        }
    }
    unsigned age = last_frame - impact_time;
    if (impact_color && age < 180) {
        float ax = impact_x - view.x, ay = impact_y - view.y;
        float d = ax*view.dx + ay*view.dy;
        if (d > 2) {
            int dx = x - WIDTH/2 - (int)((ax*view.dy - ay*view.dx)*FOCUS/d);
            int y = HEIGHT/2 + (int)((eye - impact_z)*FOCUS/d);
            int r = 1 + age/25;
            if (dx >= -r && dx <= r) {
                for (int dy = -r; dy <= r; dy++) {
                    if ((unsigned)(y+dy) >= STATUS_TOP || depth[y+dy] + 1 < d) continue;
                    if ((dx*dx + dy*dy) / r == r && ((dx + dy) & 1))
                        strip[y+dy][offset] = colors[7][impact_color];
                }
            }
        }
    }
    draw_weapon(x, offset);
    int ox = x - WIDTH/2;
    if (ox == 0) strip[HEIGHT/2][offset] = 0xffff;
    if (!(options & NO_MARKER) && hit_ticks && ox >= -4 && ox <= 4 && (ox >= 2 || ox <= -2)) {
        strip[HEIGHT/2 + ox][offset] = colors[7][231];
        strip[HEIGHT/2 - ox][offset] = colors[7][231];
    }
    /* Blend in BGR565 before the HUD so its numbers stay readable. */
    if (frame_tint) {
        unsigned tint = frame_tint;
        for (int y = 0; y < STATUS_TOP; y++) {
            unsigned pixel = strip[y][offset];
            pixel = ((pixel & 255) << 8) | (pixel >> 8);
            unsigned half = ((pixel & 0xf7de) + (tint & 0xf7de)) >> 1;
            pixel = ((pixel & 0xf7de) + (half & 0xf7de)) >> 1;
            strip[y][offset] = (pixel << 8) | (pixel >> 8);
        }
    }
    draw_status_column(x, offset);

}

static char *number(char *p, unsigned n)
{
    if (n >= 10) p = number(p, n / 10);
    *p++ = '0' + n % 10;
    return p;
}

static char demo_clock[9], demo_progress[12];

static void update_hud(void)
{
    if (demo.active) {
        char *end = number(demo_progress, map_index + 1);
        *end++ = '/';
        *number(end, MAP_COUNT) = 0;
        unsigned s = demo.ticks / 100;
        demo_clock[0] = '0' + s / 600 % 10;
        demo_clock[1] = '0' + s / 60 % 10;
        demo_clock[2] = ':';
        demo_clock[3] = '0' + s / 10 % 6;
        demo_clock[4] = '0' + s % 10;
        demo_clock[5] = '.';
        demo_clock[6] = '0' + demo.ticks / 10 % 10;
        demo_clock[7] = '0' + demo.ticks % 10;
    }
    for (unsigned f = 0; f < COUNT(hud); f++)
        for (unsigned c = 0; c < sizeof(hud[f]); c++) hud[f][c] = 0;
    int ammo = slot_ammo(active_slot());
    *number(hud[0], ammo) = 0;
    char *p = number(hud[1], health);
    *p++ = '%'; *p = 0;
    p = number(hud[2], armor);
    *p++ = '%'; *p = 0;
}

static void menu_text_clipped(int x, int offset, int left, int top, const char *s, int scale,
                              uint16_t color, int clip_top)
{
    if (x < left) return;
    unsigned px = (unsigned)(x - left) / scale;
    unsigned cell = px / 6;
    if (px % 6 == 5) return;
    while (cell && *s) { cell--; s++; }
    if (!*s) return;
    unsigned bits = gp5_menu_font[(unsigned char)*s - 32][px % 6];
    for (int y = top < clip_top ? clip_top - top : 0; y < 7 * scale; y++)
        if ((bits >> (y / scale)) & 1) strip[top + y][offset] = color;
}

static void menu_text(int x, int offset, int left, int top, const char *s, int scale, uint16_t color)
{
    menu_text_clipped(x, offset, left, top, s, scale, color, 0);
}

// Small five-row digits remain legible on the two reserve-ammo rows.
static void small_digit(int x, int offset, int left, int y, int digit, uint16_t color)
{
    static const uint16_t glyphs[] = {075557,026227,071747,071717,055711,074717,074757,071111,075757,075717};
    int u = x-left;
    if (u < 0 || u > 2) return;
    for (int row = 0; row < 5; row++)
        if (glyphs[digit] & (1 << (14-row*3-u))) strip[y+row][offset] = color;
}

static void panel_inventory(int x, int offset)
{
    uint16_t yellow = colors[7][231];
    if (x >= 54 && x < 70) {
        int base = active_slot() > 5 ? 6 : 2;
        for (int slot = base; slot < base + 4; slot++)
            small_digit(x,offset,54+(slot-base)*4,STATUS_TOP+3,slot,
                owns_slot(slot) ? yellow : colors[3][6]);
    }
    if (x < 144) return;
    for (int row = 0; row < 2; row++) {
        int value = row ? shells : bullets;
        int left = 154;
        do {
            small_digit(x,offset,left,STATUS_TOP+2+row*7,value%10,yellow);
            value /= 10; left -= 4;
        } while (value);
    }
}

/* Last frame before the factory loader takes over. Bypass the menu wipe and
   the connection indicator. Reuse the strip buffer instead of the stack. */
void fw_loader_screen(void)
{
    for (int col = 0; col < WIDTH; col += STRIP) {
        for (int y = 0; y < HEIGHT; y++) {
            for (int i = 0; i < STRIP; i++) {
                unsigned x = col + i - (WIDTH - 60) / 2;
                unsigned v = y - (HEIGHT - 60) / 2;
                uint16_t pixel = 0;
                if (x < 60 && v < 60) {
                    Texture tile = TEXTURE(ART + ART_FACES + (v >= 30)*2 + (x >= 30));
                    unsigned c = texel(tile, (16 + v/2 % 15)*32 + 16 + x/2 % 15);
                    if (c != 255) pixel = colors[7][c];
                }
                strip[y][i] = pixel;
            }
        }
        gp5_blit(col, 0, STRIP, HEIGHT, &strip[0][0]);
    }
}

static unsigned face_offset(void)
{
    if (shield_ticks || god_mode()) return 16*32 + 16;
    unsigned phase = (last_frame >> 10) & 3;
    // Hash the cycle so every LCD column uses the same glance.
    uint32_t choice = ((last_frame >> 12) + 1u) * 2654435761u;
    unsigned offset = 16;  // STFSTx1 looks straight ahead.
    if (phase == 2 || (phase == 3 && (choice >> 30) == 0)) {
        unsigned side = ((choice >> 25) ^ phase) & 1;
        offset = side * 16*32;
    }
    return offset;
}

static void draw_status_column(int x, int offset)
{
    for (int y = 0; y < 16; y++) {
        int c = texel(TEXTURE(ART+ART_PANEL+x/32), y*32+x%32);
        strip[STATUS_TOP+y][offset] = colors[7][c];
    }
    if (x >= 72 && x < 87) {
        int damage = health >= 100 ? 0 : (100-health)/20;
        if (damage > 4) damage = 4;
        Texture face = TEXTURE(ART + ART_FACES + ((shield_ticks || god_mode()) ? 4 : damage));
        unsigned start = face_offset();
        for (int y = 1; y < 16; y++) {
            int c = texel(face, start + (y-1)*32+x-72);
            if (c != 255) strip[STATUS_TOP+y][offset] = colors[7][c];
        }
    }
    // STBAR's three main readouts are right aligned. Its captions are baked in.
    static const int right[] = {22, 45, 110};
    for (unsigned f = 0; f < 3; f++) {
        int n = 0;
        while (hud[f][n] >= '0' && hud[f][n] <= '9') n++;
        int local = x - (right[f] - 6*n);
        if (local < 0 || local >= (n + (f != 0))*6) continue;
        int glyph = local/6 == n ? 10 : hud[f][local/6]-'0';
        int u = glyph*6 + local%6;
        for (int y = 0; y < 8; y++) {
            int c = texel(TEXTURE(ART+ART_DIGITS+u/32), y*32+u%32);
            if (c != 255) strip[STATUS_TOP+2+y][offset] = colors[7][c];
        }
    }
    if (x >= 119 && x < 123) {
        for (int key = 0; key < 3; key++) if (keys & (1<<key)) {
            int color = key == 0 ? 200 : key == 1 ? 231 : 176;
            for (int y = 1; y <= 3; y++) strip[STATUS_TOP+key*5+y][offset] = colors[7][color];
        }
    }
    panel_inventory(x,offset);
    if (demo.active) {
        for (int y = 0; y < 11; y++) strip[y][offset] = (strip[y][offset] & 0xdef7u) >> 1;
        const char *label = demo.failed ? "ERROR" : finished ? (map_index + 1 == MAP_COUNT ? "FINISH" : "CLEAR") :
                            demo.fast ? "TAS >>" : demo.rate == 1 ? "TAS 1X" : demo.rate == 2 ? "TAS 2X" : "TAS 3X";
        menu_text(x,offset,3,2,label,1,MENU_ORANGE);
        menu_text(x,offset,44,2,MAP_LABEL(map_index),1,0xffff);
        menu_text(x,offset,77,2,demo_progress,1,MENU_ORANGE);
        menu_text(x,offset,111,2,demo_clock,1,0xffff);
    } else if (pickup_ticks) menu_text(x,offset,3,2,pickup_label,1,colors[7][231]);
    else if (hurt_ticks) menu_text(x,offset,3,2,"HIT",1,colors[7][176]);
}

/* The LCD retains the previous page below each moving edge. Repaint the
   visible rows as controls change, using the same four-pixel bands as the
   browser's startup wipe. One pass still sends at most one 8 x 80 strip. */
enum { TUNE_GREEN = 0x2d9f, TUNE_YELLOW = 0x1f27, TUNE_RED = 0x9f21 };

static void show_strip(void)
{
    /* A small plug on the last strip. Only the lit pixels replace the menu. */
    if (menu && column == WIDTH - STRIP && host_connected()) {
        static const uint8_t plug[] = {0x14,0x14,0x3e,0x3e,0x1c,8,8};
        for (unsigned y = 0; y < COUNT(plug); y++)
            for (int x = 0; x < STRIP; x++)
                if (plug[y] & (1u << x)) strip[71+y][x] = TUNE_GREEN;
    }
    static uint16_t pixels[4 * HEIGHT];
    uint32_t elapsed = last_frame - wipe_start;
    if (!wiping || elapsed >= 180) {
        wiping = 0;
        gp5_blit(column, 0, STRIP, HEIGHT, &strip[0][0]);
        return;
    }
    for (int i = 0; i < STRIP; i += 4) {
        unsigned band = (column + i) / 4;
        int progress = (int)elapsed * 64 - (int)(band * 13 % 17) * 180;
        int bottom = progress > 0 ? 4 * (progress * 28 / (180 * 64)) : 0;
        if (!bottom) continue;
        if (bottom > HEIGHT) bottom = HEIGHT;
        for (int y = 0; y < bottom; y++)
            for (int j = 0; j < 4; j++) pixels[4 * y + j] = strip[y][i + j];
        gp5_blit(column + i, 0, 4, bottom, pixels);
    }
}

/* The renderer consumes one row before asking for the next. */
static const char *menu_field(const char *label, const char *value, unsigned count)
{
    static char row[26];
    char *p = row;
    while (*label) *p++ = *label++;
    if (value) {
        while (*value && p < row + sizeof row - 1) *p++ = *value++;
    } else p = number(p, count);
    *p = 0;
    return row;
}

static int about_rows(void)
{
    if (about_page == ABOUT_BUILD) return 4;
    if (about_page == ABOUT_CAMPAIGN) return 3;
    return 5;
}

static const char *about_item(int index)
{
    static const char *const build[] = {
        "PROJECT:VALEDOOM", "VERSION:" VALEDOOM_VERSION, "PLATFORM:OpenGP5 " GP5_VERSION_TEXT,
        "DEVICE:Valeton GP-5"
    };
    static const char *const credits[] = {
        "IDEA:flameshikari", "DOOM:id Software", "SCORE:Bobby Prince",
        "BASE:OpenGP5", "AND MANY MORE"
    };
    if (about_page == ABOUT_BUILD) return build[index];
    if (about_page == ABOUT_CREDITS) return credits[index];
    if (about_page >= ABOUT_STATS) {
        static const char *const labels[] = {
            "PLUCKS:", "PLAYED:", "KILLS:", "CLEARS:", "DEATHS:",
            "SHOTS:", "HITS:", "PICKUPS:", "BARRELS:", "BLAST K:",
            "STREAK:", "MAP BEST:", "MULTI:", "UNHURT:", "SECRET:"
        };
        _Static_assert(COUNT(labels) == ST_COUNT, "stats labels");
        int i = (about_page - ABOUT_STATS) * 5 + index;
        if (i == ST_SECONDS) {
            unsigned seconds = stats[i];
            char time[16], *p = number(time, seconds / 3600);
            for (unsigned unit = 60; unit; unit /= 60) {
                unsigned value = seconds / unit % 60;
                *p++ = ':';
                *p++ = '0' + value / 10;
                *p++ = '0' + value % 10;
            }
            *p = 0;
            return menu_field(labels[i], time, 0);
        }
        return menu_field(labels[i], 0, stats[i]);
    }
    switch (index) {
    case 0: return menu_field("LEVELS:", 0, MAP_COUNT);
    case 1: return menu_field("FIRST:", MAP_LABEL(0), 0);
    default: return menu_field("LAST:", MAP_LABEL(MAP_COUNT - 1), 0);
    }
}

static int note_name(char out[4], int key);

static const char *menu_item(int index)
{
    static const char *main_items[] = {"RESUME", "LEVELS", "JUKEBOX", "GUITAR", "OPTIONS", "TAS", "ABOUT"};
    static const char *guitar_items[] = {"TUNER", "EFFECTS", "METRONOME", "MONITOR", "CALIBRATION"};
    _Static_assert(COUNT(main_items) == MAIN_COUNT, "main menu labels");
    _Static_assert(COUNT(guitar_items) == GUITAR_COUNT, "guitar menu labels");
    static const char *presets[] = {"E1M1 CRUNCH", "BFG RHYTHM", "FOUNDRY SUB",
                                    "GLASS CLEAN", "RIP AND TEAR", "HELL LEAD"};
    if (options_menu == OPTIONS_ROOT) {
        if (!option_groups[index].count && reset_prompt)
            return reset_prompt == 1 ? "RESET ALL?" : "RESET FAILED";
        return option_groups[index].name;
    }
    if (options_menu) {
        static const char *labels[] = {"IDDQD:", "DIFFICULTY:", "HITMARKER:", "PLAY EVERYWHERE:",
                                       "AUTO NEXT:", "SHUFFLE:", "REPEAT:", "BOOT ENTRY:"};
        static const unsigned flags[] = {GOD, 0, NO_MARKER, EVERYWHERE, AUTO_NEXT, SHUFFLE, 0, 0};
        _Static_assert(COUNT(labels) == OPTION_COUNT && COUNT(flags) == OPTION_COUNT, "options");
        static const char *skills[] = {"NORMAL", "HARD", "EASY", "RELAXED", "EXPERT"};
        int item = option_groups[options_menu - OPTIONS_FIRST].first + index;
        if (item >= OPTION_COUNT) {
            if (index == CONTROL_COUNT) return reset_prompt ? "PRESS TO RESET" : "RESET DEFAULTS";
            char note[4];
            note_name(note, guitar_notes[index]);
            return menu_field(action_labels[index], note, 0);
        }
        unsigned enabled = (options ^ NO_MARKER) & flags[item];
        const char *value = enabled ? "ON" : "OFF";
        if (item == OPT_BOOT) value = options & BOOT_TUNER ? "TUNER" : options & BOOT_MENU ? "MAIN MENU" : "GUITAR FX";
        if (item == OPT_SKILL) value = skills[difficulty];
        if (item == OPT_REPEAT) value = options & NO_REPEAT ? "NEVER" : options & AUTO_NEXT ? "ALL" : "TRACK";
        return menu_field(labels[item], value, 0);
    }
    if (about_page) return about_item(index);
    if (fx_menu) {
        if (index == FX_PICK) return menu_field("EFFECT:", presets[fx_preset - 1], 0);
        return fx_bypass ? "BYPASS: ON" : "BYPASS: OFF";
    }
    if (guitar_menu) return guitar_items[index];
    if (levels_menu) return MAP_TITLE(index);
    if (music_menu) return SONG_NAME(index);
    if (index == MAIN_SPEEDRUN && !DEMO_ROUTE_SIZE) return "NO DEMO";
    return main_items[index];
}

/* Episode and campaign endings share the normal results controls. Give
   the summary a turn before cycling through the four map statistics. */
enum { SUMMARY_MS = 4200, RESULT_ROW_MS = 1800, RESULT_CYCLE_MS = SUMMARY_MS + 4 * RESULT_ROW_MS };

static int result_row(void)
{
    unsigned elapsed = last_frame - result_start;
    const char *map = MAP_LABEL(map_index);
    if ((map[0] == 'E' && map[3] == '8') || label_is(map, "MAP30")) {
        elapsed %= RESULT_CYCLE_MS;
        if (elapsed < SUMMARY_MS) return -1;
        elapsed -= SUMMARY_MS;
    }
    return elapsed / RESULT_ROW_MS % 4;
}

static void menu_background(void)
{
    int result = !menu && finished && health > 0 && result_row() >= 0;
    const uint8_t *nodes = TILE(ART + ART_ANIM);
    for (int i = 0; i < STRIP; i++) {
        int x = column + i;
        for (int y = 0; y < HEIGHT; y++) {
            int row = y, light = 2;
            if (result) {
                if (y < 12 || y >= 68) light = 0;
                else if (nodes[0]) { row = (y-12)*10/7; light = 6; }
                else if (plan[y*20 + x/8] & (1u << (x%8))) {
                    strip[y][i] = MENU_ORANGE;
                    continue;
                }
            }
            int c = texel(TEXTURE(ART + row/32*5 + x/32), (row%32)*32+x%32);
            strip[y][i] = colors[light][c];
        }
    }
    unsigned frame = (last_frame / 314) % 3;
    for (const uint8_t *p = nodes + LIGHTS; p[0] < column + STRIP; p += 5) {
        int c = p[2 + frame];
        if (p[0] >= column && c != 255)
            strip[result && nodes[0] ? 12 + p[1]*7/10 : p[1]][p[0] - column] = colors[6][c];
    }
}

static int note_name(char out[4], int key)
{
    static const char notes[] = "C C#D D#E F F#G G#A A#B ";
    int n = (key % 12) * 2, length = 1;
    out[0] = notes[n];
    if (notes[n + 1] == '#') out[length++] = '#';
    out[length++] = '0' + key / 12 - 1;
    out[length] = 0;
    return length;
}

/* OpenGP5 supplies the chromatic note and cents. Only the octave and
   the positions of the meter and standard string markers are display data. */
static uint16_t tune_accent = MENU_GRAY;

uint32_t tuning_led(void)
{
    switch (tune_accent) {
    case TUNE_GREEN: return GP5_LED_RGB(0, 32, 0);
    case TUNE_YELLOW: return GP5_LED_RGB(32, 24, 0);
    case TUNE_RED: return GP5_LED_RGB(32, 0, 0);
    default: return GP5_LED_RGB(0, 6, 10);
    }
}

static void draw_tuner_strip(int key, int cents, int hz10)
{
    int magnitude = cents < 0 ? -cents : cents;
    enum { CENTER = WIDTH/2 };
    uint16_t accent = tune_accent;
    int locked = accent == TUNE_GREEN;
    int footer = host_connected() ? 63 : 69;
    char note[4] = "--", error[4] = "--", frequency[9] = "STRING";
    int note_len = 2, error_len = 2, freq_len = 6;
    if (key) {
        note_len = note_name(note, key);
        char *p = error;
        if (cents) *p++ = cents < 0 ? '-' : '+';
        p = number(p, magnitude);
        *p = 0;
        error_len = p - error;
        p = number(frequency, hz10 / 10);
        *p++ = '.'; *p++ = '0' + hz10 % 10;
        *p++ = 'H'; *p++ = 'z'; *p = 0;
        freq_len = p - frequency;
    }
    const char *status = !key ? "PLUCK" : locked ? "LOCK" : cents < 0 ? "FLAT" : "SHARP";
    int pointer = CENTER + (cents * 7 + (cents < 0 ? -2 : 2)) / 5;
    for (int i = 0; i < STRIP; i++) {
        int x = column + i;
        if (learning) {
            menu_text(x,i,8,5,action_labels[selected_map],1,MENU_ORANGE);
            menu_text(x,i,WIDTH-37,5,"LEARN",1,MENU_GRAY);
        } else {
        menu_text(x,i,8,5,"MUTED",1,MENU_GRAY);
        menu_text(x,i,CENTER-18,5,"A4=440",1,MENU_GRAY);
        menu_text(x,i,WIDTH-37,5,"TUNER",1,MENU_ORANGE);
        }
        menu_text(x,i,status[4] ? 12 : 15,19,status,1,accent);
        menu_text(x,i,27-3*freq_len,31,frequency,1,0xffff);
        menu_text(x,i,CENTER-9*note_len+1,17,note,3,key ? 0xffff : MENU_GRAY);
        menu_text(x,i,134-6*error_len,16,error,2,accent);
        menu_text(x,i,118,32,"CENTS",1,MENU_GRAY);

        /* Seven pixels per five cents. The green span marks +/-3 cents. */
        if (x >= 10 && x <= 150) {
            int tick = (x - 10) % 14;
            int top = x == CENTER ? 43 : !tick ? 45 : tick == 7 ? 48 : 51;
            for (int y = top; y <= 51; y++)
                strip[y][i] = x >= CENTER-4 && x <= CENTER+4 ? TUNE_GREEN : MENU_GRAY;
        }
        int d = x < pointer ? pointer - x : x - pointer;
        if (key && d <= 3) {
            for (int y = 41; y <= 44-d; y++) strip[y][i] = accent;
            if (d <= 1) for (int y = 44; y <= 52; y++) strip[y][i] = accent;
        }
        menu_text(x,i,4,55,"-50",1,MENU_GRAY);
        menu_text(x,i,CENTER-2,55,"0",1,MENU_GRAY);
        menu_text(x,i,139,55,"+50",1,MENU_GRAY);

        if (learning) {
            const char *hint = key && (key < NOTE_MIN || key > NOTE_MAX) ? "RANGE E2-E5" :
                !learned_key ? "HOLD A NOTE" : binding_owner(learned_key) >= 0 ? "PARA SWAP" : "PARA SAVE";
            menu_text(x,i,8,footer,hint,1,learned_key ? TUNE_GREEN : MENU_GRAY);
            menu_text(x,i,88,footer,"FOOT CANCEL",1,MENU_GRAY);
            continue;
        }
        static const uint8_t strings[] = {40,45,50,55,59,64};
        int string = x * 6 / WIDTH;
        char label[4];
        note_name(label, strings[string]);
        int left = 9 + string*26;
        int active = key == strings[string];
        menu_text(x,i,left,footer,label,1,active ? accent : MENU_GRAY);
        if (active && x >= left-1 && x <= left+11) strip[footer+8][i] = accent;
    }
}

int draw_tuning(float hz, int note, int cents, int first)
{
    static int key, hz10;
    if (first) {
        key = 0;
        int error = cents < 0 ? -cents : cents;
        tune_accent = note < 0 ? MENU_GRAY : error <= 3 ? TUNE_GREEN :
                      error <= 15 ? TUNE_YELLOW : TUNE_RED;
        hz10 = (int)(hz * 10 + 0.5f);
        if (note >= 0) {
            int octave = 0;
            /* Boundaries halfway between B and C, starting at C1. */
            while (hz >= 31.7722f) { hz *= 0.5f; octave++; }
            key = 12 * (octave + 1) + note;
        }
        if (learning) {
            int next = key >= NOTE_MIN && key <= NOTE_MAX && error <= 35 ? key : 0;
            learned_key = candidate_key == next ? next : 0;
            candidate_key = next;
        }
        check_page();
#ifdef __wasm__
        extern int preview_reduced_motion;
        if (preview_reduced_motion) wiping = 0;
#endif
        last_frame = gp5_ms();
        column = 0;
    }
    menu_background();
    draw_tuner_strip(key, cents, hz10);
    show_strip();
    column += STRIP;
    if (column < WIDTH) return 1;
    column = -1;
    return 0;
}

/* Leave a single space after the actual label. Clip the scrolling value
   so its pixels cannot reach the identifier or the selection arrow. */
static void menu_line(int left, int top, const char *label, int active)
{
    const char *text = label;
    const char *end = label;
    while (*end && *end != ':') end++;
    int split = left + 6 * (end - label);
    int start = left;
    if (*end) {
        text = end + 1;
        if (*text == ' ') text++;
        start = split + 6;
    }
    int origin = start;
    if (active && (levels_menu || music_menu || !menu)) {
        int length = 0;
        while (text[length]) length++;
        int overflow = start + length * 6 - (WIDTH - 2);
        if (overflow > 0) {
            int scroll = (int)(((last_frame - selection_time) / 55) % (overflow + 44)) - 22;
            if (scroll > 0) origin -= scroll < overflow ? scroll : overflow;
        }
    }
    for (int i = 0; i < STRIP; i++) {
        int x = column + i;
        /* Reserve the header and a two-pixel gap even mid-scroll. */
        if (x >= start) menu_text_clipped(x,i,origin,top,text,1,active ? 0xffff : MENU_GRAY,13);
        else if (x < split) menu_text_clipped(x,i,left,top,label,1,active ? MENU_RED : MENU_DARK_RED,13);
    }
}

static void draw_finale(void)
{
    const char *map = MAP_LABEL(map_index);
    char episode[] = "EPISODE 1";
    episode[8] = map[1];
    unsigned total = 0, cleared = 0, marks = 0;
    /* Count installed maps, including selected secret maps. The completion
       bitmap persists through level selection and checkpoint restores. */
    for (int j = 0; j < MAP_COUNT && total < 32; j++) {
        if (map[0] == 'E' && MAP_LABEL(j)[1] != map[1]) continue;
        int code = map_code(j);
        if (code < 80 && (progress.done[code/10] & (1u << (code%10)))) {
            marks |= 1u << total;
            cleared++;
        }
        total++;
    }
    char score[8];
    char *end = number(score, cleared);
    *end++ = '/';
    end = number(end, total);
    *end = 0;
    int left = WIDTH/2 - 3 * (5 + (end-score));
    int pitch = total > 12 ? 4 : 11;
    int width = total * pitch;
    unsigned reveal = (last_frame - result_start) % RESULT_CYCLE_MS;
    for (int i = 0; i < STRIP; i++) {
        int x = column + i;
        if (map[0] == 'E') menu_text(x,i,53,4,episode,1,MENU_ORANGE);
        else menu_text(x,i,59,4,"DOOM II",1,MENU_ORANGE);
        menu_text(x,i,34,19,"COMPLETE",2,MENU_DARK_RED);
        menu_text(x,i,33,17,"COMPLETE",2,0xffff);
        menu_text(x,i,left,40,"MAPS",1,MENU_RED);
        menu_text(x,i,left+30,40,score,1,0xffff);
        unsigned bar = x - (WIDTH - width)/2;
        if (bar < (unsigned)width && bar % pitch < (unsigned)pitch-1) {
            unsigned on = (marks >> (bar/pitch)) & 1;
            uint16_t color = on && reveal >= 5*bar ? MENU_ORANGE : MENU_DARK_RED;
            for (int y = 52; y < 57; y++) strip[y][i] = color;
        }
        if (save_failed) menu_text(x,i,59,67,"NO SAVE",1,MENU_RED);
        else if (exit_map < 0) menu_text(x,i,59,67,"THE END",1,MENU_ORANGE);
        else {
            menu_text(x,i,53,67,"NEXT",1,MENU_ORANGE);
            menu_text(x,i,83,67,MAP_LABEL(exit_map),1,0xffff);
        }
    }
}

static void draw_intermission(void)
{
    const uint8_t *nodes = TILE(ART + ART_ANIM);
    static const char *const labels[] = {"KILLS", "ITEMS", "SECRETS", "TIME"};
    int row = result_row();
    if (row < 0) {
        draw_finale();
        return;
    }
    char total[16], *end;
    if (row == 3) {
        unsigned seconds = level_ticks / 100;
        end = number(total, seconds / 60);
        *end++ = ':';
        *end++ = '0' + seconds / 10 % 6;
        *end++ = '0' + seconds % 10;
    } else {
        end = number(total, result_percent[row]);
        *end++ = '%';
    }
    *end = 0;
    for (int i = 0; i < STRIP; i++) {
        int x = column + i;
        menu_text(x,i,4,2,MAP_LABEL(map_index),1,MENU_RED);
        menu_text(x,i,40,2,save_failed ? "NO SAVE" : secret_exit ? "SECRET" : "CLEAR",1,0xffff);
        menu_text(x,i,85,2,labels[row],1,MENU_ORANGE);
        menu_text(x,i,157-6*(end-total),2,total,1,0xffff);
        if (exit_map < 0) menu_text(x,i,29,71,"CAMPAIGN COMPLETE",1,MENU_ORANGE);
        else menu_text(x,i,4,71,"NEXT",1,MENU_ORANGE);
        for (int n = 0; n < 9; n++) {
            if (!(cleared_maps & (1u << n))) continue;
            unsigned u = x - nodes[2*n] + SPLAT_W/2;
            if (u >= SPLAT_W) continue;
            for (int v = 0; v < SPLAT_H; v++) {
                int c = nodes[18 + v*SPLAT_W + u];
                if (c != 255) strip[nodes[2*n+1] - SPLAT_H/2 + v][i] = colors[7][c];
            }
        }
        /* A pulsing, dark-edged locator remains visible over bright lava. */
        int d = x < pin_x ? pin_x-x : x-pin_x;
        if (d <= 4) {
            int r = 4 - d;
            for (int j = -r; j <= r; j++) {
                int y = pin_y+j;
                if (y >= 12 && y < 68)
                    strip[y][i] = j == r || j == -r ? 0 : (last_frame/314 & 1) ? 0xffff : MENU_ORANGE;
            }
        }
    }
    if (exit_map >= 0) menu_line(34,71,MAP_TITLE(exit_map),1);
}

static void draw_practice(void)
{
    static const char *const prompts[] = {
        "MUTE STRINGS + PRESS", "KEEP STRINGS MUTED", "PLAY SINGLE NOTES",
        "TURN TO ADJUST", "NO CLEAR NOTE", "SAVE FAILED"
    };
    char value[8], note[4] = "--", percent[6];
    int metro = practice == GUITAR_METRONOME, monitor = practice == GUITAR_MONITOR;
    const char *heading = metro ? "METRONOME" : monitor ? "MONITOR" : "CALIBRATION";
    const char *hint = metro ? "TAP TEMPO   HOLD TO EXIT" : monitor ? "INPUT" :
        cal_step == CAL_REVIEW ? "PRESS TO SAVE" :
        cal_step == CAL_RETRY || cal_step == CAL_ERROR ? "PRESS TO RETRY" : "";
    unsigned level = input_peak * 100 / 65535;
    char *end = number(percent, level);
    *end++ = '%';
    *end = 0;
    unsigned bar = level;
    if (cal_step == CAL_PLAY || cal_step == CAL_QUIET) {
        bar = (gp5_ms() - cal_time) * 100 / (cal_step == CAL_PLAY ? 3000 : 1200);
    }
    unsigned gate = cal_step == CAL_REVIEW ? proposed : gate_index;
    *number(value, metro ? tempo : monitor ? input_hz : gate + 1) = 0;
    if (input_key) note_name(note, input_key);
    for (int i = 0; i < STRIP; i++) {
        int x = column + i;
        menu_text(x,i,metro ? 99 : monitor ? 111 : 87,4,heading,1,MENU_ORANGE);
        menu_text(x,i,8,66,hint,1,MENU_GRAY);
        if (metro) {
            menu_text(x,i,8,4,running ? "PLAY" : "PAUSE",1,running ? TUNE_GREEN : MENU_RED);
            menu_text(x,i,tempo < 100 ? 47 : 29,19,value,3,0xffff);
            menu_text(x,i,90,30,"BPM  4/4",1,MENU_GRAY);
            if (x >= 8 && x < 152 && (x-8)%36 < 33)
                for (int y = 49; y < 57; y++)
                    strip[y][i] = running && (unsigned)(x-8)/36 == beat ?
                                  (beat ? MENU_ORANGE : TUNE_GREEN) : 0x0842;
        } else {
            if (monitor) {
                menu_text(x,i,8,4,input_peak >= 64000 ? "CLIP" : "DRY",1,input_peak >= 64000 ? MENU_RED : MENU_GRAY);
                menu_text(x,i,10,19,note,3,0xffff);
                menu_text(x,i,80,25,value,2,0xffff);
                menu_text(x,i,123,32,"HZ",1,MENU_GRAY);
                menu_text(x,i,50,66,percent,1,0xffff);
            } else {
                menu_text(x,i,8,4,"GATE",1,MENU_GRAY);
                menu_text(x,i,40,4,value,1,0xffff);
                menu_text(x,i,8,27,prompts[cal_step],1,0xffff);
            }
            if (x >= 8 && x < 152 && (x-8)%6 < 5) {
                unsigned segment = (x-8)/6;
                uint16_t color = monitor ? (segment >= 22 ? TUNE_RED : segment >= 18 ? TUNE_YELLOW : TUNE_GREEN) : MENU_ORANGE;
                for (int y = 49; y < 57; y++) strip[y][i] = segment*100 < bar*24 ? color : 0x0842;
            }
        }
    }
}

static void draw_menu_items(void)
{
    if (practice) { draw_practice(); return; }
    if (!menu && finished && health > 0) { draw_intermission(); return; }
    enum { VISIBLE = 5, LEFT = 21, ROW_HEIGHT = 11, CENTER = HEIGHT/2 - 3 };
    int selection = fx_menu ? fx_row : selected_map;
    int count = about_page ? about_rows() : list_count();
    static const char *const headings[] = {"", "BUILD", "CAMPAIGN", "STATS", "COMBAT", "RECORDS", "CREDITS"};
    _Static_assert(COUNT(headings) == ABOUT_PAGES + 1, "about page headings");
    const char *title = options_menu == OPTIONS_ROOT ? "OPTIONS" :
                        options_menu ? option_groups[options_menu - OPTIONS_FIRST].name :
                        fx_menu ? "EFFECTS" : guitar_menu ? "GUITAR" :
                        music_menu ? "JUKEBOX" : levels_menu ? "LEVELS" :
                        about_page ? headings[about_page] : menu ? "MAIN MENU" : "RESULT";
    int title_x = WIDTH - 7;
    for (const char *c = title; *c; c++) title_x -= 6;
    char counter[] = "< 0/0 >";
    const char *status = "";
    if (about_page) {
        counter[2] += about_page;
        counter[4] += ABOUT_PAGES;
        status = counter;
    }
    if (fx_menu && fx_edit) status = "EDIT";
    for (int i = 0; i < STRIP; i++) {
        int x = column + i;
        menu_text(x,i,title_x,4,title,1,MENU_ORANGE);
        if (!menu) {
            menu_text(x,i,10,31,"YOU DIED",2,0xffff);
            char total[8]; *number(total,kills) = 0;
            menu_text(x,i,8,4,"KILLS",1,MENU_RED);
            menu_text(x,i,44,4,total,1,0xffff);
        } else menu_text(x,i,8,4,status,1,0xffff);
    }
    if (!menu) {
        menu_line(10,52,MAP_TITLE(map_index),1);
        return;
    }
    int cyclic = !levels_menu && !about_page;
    int rows = cyclic && count < VISIBLE ? count : VISIBLE;
    int top = cyclic ? CENTER - rows/2 * ROW_HEIGHT : 20;
    int first = selection - rows/2;
    if (cyclic) {
        /* Move the list past the same LCD pixel. A turn
           through the end of the list travels just one row as well. */
        unsigned progress = (last_frame - selection_time) / 8;
        if (progress >= ROW_HEIGHT) menu_slide = 0;
        if (menu_slide) {
            if (progress <= ROW_HEIGHT/2) {
                first -= menu_slide;
                top -= menu_slide * (int)progress;
            } else top += menu_slide * (ROW_HEIGHT - (int)progress);
        }
    } else {
        if (first > count - VISIBLE) first = count - VISIBLE;
        if (first < 0 || about_page) first = 0;
    }
    if (!about_page) {
        int cursor = cyclic ? CENTER : top + (selection-first)*ROW_HEIGHT;
        for (int i = 0; i < STRIP; i++) menu_text(column+i,i,8,cursor,">",1,0xffff);
    }
    for (int row = 0; row < rows; row++) {
        int index = first + row;
        if (cyclic) index = (index + count) % count;
        else if (index >= count) break;
        int y = top + row*ROW_HEIGHT;
        int active = index == selection;
        /* Fill the chevron's exact 4x7 outline. Follow the playing track
           while the white navigation cursor stays in the middle. */
        if (column == 8 && music_menu == MUSIC_PLAYING && index == playing_map) {
            for (int i = 1; i <= 4; i++)
                for (int p = y+i-1; p <= y+7-i; p++)
                    if (p >= 13) strip[p][i] = active ? 0xffff : MENU_ORANGE;
        }
        if (levels_menu && !column) {
            int code = map_code(index);
            if (code < 80 && (progress.done[code/10] & (1u << (code%10))))
                for (int i = 0; i < 6; i++)
                    strip[y + (i < 2 ? i+3 : 7-i)][i+1] = MENU_ORANGE;
        }
        menu_line(about_page ? 8 : LEFT,y,menu_item(index),active || about_page);
    }
}

static int draw_menu(int force)
{
    uint32_t now = gp5_ms();
    if (force || (column < 0 && (wiping || menu_slide || now / 314 != last_frame / 314 ||
        ((levels_menu || music_menu || practice || !menu) && now - last_frame >= 45)))) column = 0;
    if (column < 0) return 0;
    if (!column) last_frame = now;
    menu_background();
    draw_menu_items();
    show_strip();
    column += STRIP;
    if (column < WIDTH) return 1;
    column = -1;
    return 0;
}

int fw_draw(int force)
{
    stats_result();
    check_page();
#ifdef __wasm__
    extern int preview_reduced_motion;
    if (preview_reduced_motion) wiping = menu_slide = 0;
#endif
    if (menu || finished || health <= 0) automap = para_pending = 0;
    if (menu || (finished && !demo.active) || health <= 0) return draw_menu(force);
    if (column < 0 || force)
        column = 0;
    if (!column) {
        if (!force && !wiping && gp5_ms() - last_frame < 60)
            return 0;
        last_frame = gp5_ms();
        view = player;
        if (demo.active) {
            float radians = demo.yaw * 0.01745329252f;
            view.dx = cosf(radians);
            view.dy = sinf(radians);
        }
        /* Latch effects once so every strip of the frame uses the same camera. */
        int phase = stride & 31;
        frame_eye = floors[view.sector] + 41 + eye_offset +
                    ((phase < 16 ? phase : 32-phase) - 8) * (int)walk_sway / 32;
        if (frame_eye > ceilings[view.sector] - 4) frame_eye = ceilings[view.sector] - 4;
        unsigned elapsed = (demo.active ? game_time() : last_frame) - shot_time;
        frame_light = impact_color == 228 && last_frame - impact_time < 130 ? 2 :
                      shot_length && !fired_fist && elapsed < 100 ? (elapsed < 55 ? 3 : 1) : 0;
        frame_tint = hurt_ticks ? 0x001f : warp_ticks ? 0xffc0 : bonus_ticks ? 0x04ff :
                     power_visible(shield_ticks) ? 0xffff : power_visible(suit_ticks) ? 0x0420 : 0;
        update_hud();
    }
    if (automap) {
        if (!column) draw_plan();
        for (int i = 0; i < STRIP; i++) {
            int x = column + i;
            for (int y = 0; y < HEIGHT; y++) {
                int dx = x - pin_x, dy = y - pin_y;
                strip[y][i] = dx*dx + dy*dy <= 3 ? 0xffff :
                    (plan[y*20 + x/8] & (1u << (x%8))) ? MENU_ORANGE : 0;
            }
            for (unsigned j = 0; j < mark_count; j++) {
                const struct MapMark *mark = &map_marks[j];
                int dx = x - mark->x;
                if (dx < -1 || dx > 1) continue;
                int radius = mark->size == 2 && dx ? 0 : mark->size;
                for (int y = mark->y - radius; y <= mark->y + radius; y++)
                    if ((unsigned)y < HEIGHT && strip[y][i] != 0xffff)
                        strip[y][i] = colors[7][mark->color];
            }
        }
    } else {
        for (int i = 0; i < STRIP; i++) render_column(column + i, i);
    }
    show_strip();
    column += STRIP;
    if (column < WIDTH)
        return 1;
    game_frames++;
    column = 0;
    return 0;
}
