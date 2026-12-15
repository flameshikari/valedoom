/* Find a walkable path, then replay it through the firmware controls from a clean start. */
#include "../nds32/firmware.c"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* Search uses discrete forward steps. Replay drives all actions with decoded
   guitar notes; test/guitar.py separately exercises the audio path. */
static enum GuitarNote input_note;
static int input_attack;
static unsigned plucks, writes, stored_size, fail_store;
static uint32_t stored[ST_COUNT];
static Progress checkpoint;
static unsigned checkpoint_size, checkpoint_writes;
static uint32_t settings;
static unsigned char saved_notes[CONTROL_COUNT];
static unsigned settings_size, settings_writes;
unsigned guitar_plucks(void) { return plucks; }
unsigned gp5_store_load(uint32_t id, void *dst, unsigned max)
{
    if (id == CONTROLS_OWNER) {
        assert(max == CONTROL_COUNT);
        memcpy(dst, saved_notes, max);
        return max;
    }
    if (id == SETTINGS_OWNER) {
        assert(max == sizeof settings);
        memcpy(dst, &settings, settings_size);
        return settings_size;
    }
    if (id == (MAP_LABEL(0)[0] == 'E' ? 0x56445031u : 0x56445032u)) {
        assert(max == sizeof checkpoint);
        memcpy(dst, &checkpoint, checkpoint_size);
        return checkpoint_size;
    }
    assert(id == 0x56445331u && max == sizeof stored);
    memcpy(dst, stored, stored_size);
    return stored_size;
}
int gp5_store_save(uint32_t id, const void *src, unsigned len)
{
    if (id == CONTROLS_OWNER) {
        assert(len == CONTROL_COUNT);
        if (fail_store) return -1;
        memcpy(saved_notes, src, len);
        return 0;
    }
    if (id == SETTINGS_OWNER) {
        assert(len == sizeof settings);
        if (fail_store) return -1;
        memcpy(&settings, src, len);
        settings_size = len;
        settings_writes++;
        return 0;
    }
    if (id == (MAP_LABEL(0)[0] == 'E' ? 0x56445031u : 0x56445032u)) {
        assert(len >= ENTRY_SIZE && len <= sizeof checkpoint);
        if (fail_store) return -1;
        memcpy(&checkpoint, src, len);
        checkpoint_size = len;
        checkpoint_writes++;
        return 0;
    }
    if (id == 0x56445031u || id == 0x56445032u) {
        assert(len == ENTRY_SIZE && !memcmp(src, &(Progress){0}, len));
        return 0;
    }
    assert(id == 0x56445331u && len == sizeof stored);
    if (fail_store) return -1;
    memcpy(stored, src, len);
    stored_size = len;
    writes++;
    return 0;
}


void guitar_start(void) {}
void guitar_pause(int value) { (void)value; }
static int muted;
void gp5_tuner_sound(int sound) { assert(sound == 0); }
int gp5_tuner_show(void) { muted = 1; return 1; }
void gp5_tuner_hide(void) { muted = 0; }
int gp5_tuner_shown(void) { return muted; }
static unsigned music_restarts, loops;
unsigned audio_loops(void) { return loops; }
void audio_stop_at_end(int enabled) { (void)enabled; }
static int music_paused;
void audio_pause_music(int paused) { music_paused = paused; }
#ifdef CAMPAIGN
static const uint32_t *last_song;
#endif
void audio_restart(void)
{
#ifdef CAMPAIGN
    last_song = current_map;
#endif
    music_restarts++;
}
static unsigned played[BFG + 1];
void audio_room(unsigned height) { (void)height; }
void audio_actor(enum Effect effect, unsigned distance, unsigned kind)
{
    (void)kind;
    audio_distant(effect, distance);
}
void audio_ambient(enum Effect alert, unsigned distance, unsigned kind) { audio_actor(alert, distance, kind); }
void audio_effect(enum Effect effect) { played[effect]++; }
void audio_distant(enum Effect effect, unsigned distance) { (void)distance; audio_effect(effect); }
enum GuitarNote guitar_poll(int *attack)
{
    *attack = input_attack;
    input_attack = 0;
    return input_note;
}
void gp5_log(const char *fmt, ...) { (void)fmt; }
static uint32_t now;
uint32_t gp5_ms(void) { return now; }
static uint32_t led;
void gp5_led(uint32_t value) { led = value; }
void gp5_blit(unsigned x, unsigned y, unsigned w, unsigned h, const uint16_t *p)
{
    (void)x;
    (void)y;
    (void)w;
    (void)h;
    (void)p;
}

/* 10 world units per move. Offset zero is always the map's player start. */
enum { GRID = 768, CELLS = GRID * GRID };
static struct {
    int previous, direction, height, speed;
    Camera camera;
} nodes[CELLS];
static int queue[CELLS], route[CELLS];


static void wait_for_doors(void)
{
    input_note = QUIET;
    while (moving_doors && !finished && health > 0) {
        now += 10;
        fw_tick();
    }
}

static void step(int dir)
{
    int turn = (angle - dir * 90) % 360;
    fw_para_turn(turn / 10);
    fw_foot_down();
    fw_foot_up();
    wait_for_doors();
    if (finished)
        return;
    input_note = FORWARD;
    for (int i = 0; i < 4; i++) {
        now += 10;
        fw_tick();
    }
    input_note = QUIET;
}

static void play(enum GuitarNote note, int ticks)
{
    input_note = note;
    input_attack = 1;
    for (int i = 0; i < ticks; i++) {
        now += 10;
        fw_tick();
    }
}

static void check_menu_ignores_strings(void)
{
    int parent = menu, selected = selected_map, page = about_page;
    int list = levels_menu, music = music_menu, guitar = guitar_menu;
    assert(parent);
    for (int note = FIRE; note <= NEXT_WEAPON; note++) {
        play(note, 2);
        assert(menu == parent && selected_map == selected && about_page == page);
        assert(levels_menu == list && music_menu == music && guitar_menu == guitar);
        assert(!fx_menu && !tuner_active());
    }
    input_note = QUIET;
}

static void look_at(int degrees)
{
    int turn = (degrees - angle + 540) % 360 - 180;
    if (turn)
        play(turn > 0 ? TURN_LEFT : TURN_RIGHT, abs(turn) / 2);
}

static int bearing(float dx, float dy)
{
    int best = 0;
    float score = -32768;
    for (int a = 0; a < 360; a += 2) {
        float r = a * 0.01745329252f;
        float dot = dx * cosf(r) + dy * sinf(r);
        if (dot > score) {
            score = dot;
            best = a;
        }
    }
    return best;
}

static void guitar_step(int dir)
{
    /* A player turning at guitar speed takes fire along this route. Aim at
       visible enemies before entering their attack radius. */
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        float dx = positions[i].x - player.x, dy = positions[i].y - player.y;
        if (alive[i] != 1 || spawns[i].imp < 0 || dx * dx + dy * dy > 260 * 260 || !visible(dx, dy, positions[i].sector))
            continue;
        look_at(bearing(dx, dy));
        play(FIRE, 1);
    }
    look_at(dir * 90);
    play(USE, 1);
    wait_for_doors();
    if (!finished) play(FORWARD, 4);
}

static void check_menu_pixels(void)
{
    /* Check every step of both wraps, including the moving rows. */
    for (int pass = 0; pass < 4; pass++) {
        music_menu = pass >= 2 ? MUSIC_BROWSE : 0;
        int step = pass % 2 ? 1 : -1;
        fw_para_turn(step);
        if (list_count() > 1) assert(menu_slide == step);
        for (int t = 0; t <= 96; t += 8) {
            column = 8;
            last_frame = now + t;
            memset(strip, 0, sizeof strip);
            draw_menu_items();
            for (int x = 0; x < 5; x++)
                for (int y = 0; y < HEIGHT; y++) {
                    int row = y - (HEIGHT/2 - 3);
                    int ink = row >= 0 && row < 7 && (font['>' - 32][x] & (1 << row));
                    assert((strip[y][x] == 0xffff) == ink);
                }
            column = 16;
            memset(strip, 0, sizeof strip);
            draw_menu_items();
            int remaining = list_count() > 1 && t < 88 ? 11 - t/8 : 0;
            int top = HEIGHT/2 - 3 + step * remaining, ink = 0;
            for (int y = 0; y < HEIGHT; y++)
                for (int x = 0; x < STRIP; x++) {
                    if (y < 13) assert(!strip[y][x]);
                    if (strip[y][x] == MENU_RED || strip[y][x] == 0xffff) {
                        assert(y >= top && y < top + 7);
                        ink++;
                    }
                }
            assert(ink);
        }
        now += 96;
    }
    music_menu = MUSIC_BROWSE;
    memset(strip, 0, sizeof strip);
    column = 30;
    menu_line(0,16,"E1M1: Music",0);
    column = 36;
    menu_line(0,24,"MAP02: Music",0);
    column = 78;
    menu_line(0,32,"Intermission: Music",0);
    assert(strip[16][0] == MENU_GRAY);
    assert(!memcmp(strip + 16, strip + 24, 7 * sizeof *strip));
    assert(!memcmp(strip + 16, strip + 32, 7 * sizeof *strip));
    music_menu = 0;
    levels_menu = 1;
    selection_time = now;
    column = 0;
    memset(strip, 0, sizeof strip);
    menu_line(0,16,"E1M1: Hangar",0);
    menu_line(0,24,"E1M1: Hangar",1);
    assert(strip[16][0] == MENU_DARK_RED && strip[24][0] == MENU_RED);
    uint16_t start[7][STRIP];
    for (int frame = 0; frame < 2; frame++) {
        last_frame = now + 2400 * frame;
        for (column = 0; column <= 40; column += STRIP) {
            memset(strip, 0, sizeof strip);
            menu_line(0,16,"MAP14: The Inmost Dens and a long title",1);
            if (column == 40) {
                if (!frame) memcpy(start, strip + 16, sizeof start);
                else assert(memcmp(start, strip + 16, sizeof start) != 0);
            }
            for (int x = 0; column+x < 36 && x < STRIP; x++)
                for (int y = 0; y < 7; y++) {
                    int px = column+x;
                    char c = "MAP14 "[px/6];
                    int ink = px%6 < 5 && (font[c-32][px%6] & (1<<y));
                    assert(strip[16+y][x] == (ink ? MENU_RED : 0));
                }
        }
    }
    levels_menu = column = 0;
}

static void check_about(void)
{
    assert(selected_map == MAIN_ABOUT && !strcmp(menu_item(MAIN_ABOUT), "ABOUT"));
    fw_para_down();
    assert(about_page == ABOUT_BUILD && music_paused);
    assert(!strcmp(menu_item(1), "VERSION:" VALEDOOM_VERSION));
    assert(!strcmp(menu_item(2), "PLATFORM:OpenGP5 " GP5_VERSION_TEXT));
    assert(!strcmp(menu_item(3), "DEVICE:Valeton GP-5"));
    static const int rows[] = {0, 4, 3, 5, 5, 5, 5};
    for (int page = 1; page <= ABOUT_PAGES; page++) {
        assert(about_page == page && !fw_param_set(0x5644, 1));
        assert(about_rows() == rows[page]);
        for (int row = 0; row < about_rows(); row++) {
            const char *label = menu_item(row);
            if (page == ABOUT_CREDITS && row == 4) continue;
            const char *split = strchr(label, ':');
            assert(split && split - label <= 8 && split[1] && strlen(split + 1) <= 16);
        }
        if (page == ABOUT_CAMPAIGN) {
            char text[26];
            snprintf(text, sizeof text, "LEVELS:%d", MAP_COUNT);
            assert(!strcmp(menu_item(0), text));
            assert(!strcmp(menu_item(1) + 6, MAP_LABEL(0)));
            assert(!strcmp(menu_item(2) + 5, MAP_LABEL(MAP_COUNT - 1)));
        }
        fw_para_turn(1);
    }
    assert(about_page == ABOUT_BUILD);
    fw_para_turn(-1);
    assert(about_page == ABOUT_CREDITS && !strcmp(menu_item(0), "IDEA:flameshikari"));
    assert(!strcmp(menu_item(2), "SCORE:Bobby Prince"));
    assert(about_rows() == 5 && !strcmp(menu_item(3), "BASE:OpenGP5"));
    assert(!strcmp(menu_item(4), "AND MANY MORE"));
    fw_foot_down();
    fw_foot_up();
    assert(!about_page && selected_map == MAIN_ABOUT && music_paused);
}

static void check_guitar_menu(void)
{
    int parent = menu;
    assert(!guitar_menu && selected_map == MAIN_GUITAR);
    assert(!strcmp(menu_item(MAIN_GUITAR), "GUITAR"));
    fw_para_down();
    assert(guitar_menu && selected_map == GUITAR_TUNER && !muted);
    check_menu_ignores_strings();
    assert(!strcmp(menu_item(GUITAR_TUNER), "TUNER"));
    assert(!strcmp(menu_item(GUITAR_EFFECTS), "EFFECTS"));
    assert(GUITAR_COUNT == 5);
    fw_para_down();
    assert(guitar_menu && tuner_active() && muted);
    fw_tick();
    fw_foot_down();
    fw_foot_up();
    assert(!tuner_active() && !muted && guitar_menu && selected_map == GUITAR_TUNER);
    fw_para_down();
    assert(tuner_active());
    fw_para_down();
    assert(!tuner_active() && !muted && guitar_menu && selected_map == GUITAR_TUNER);
    fw_para_turn(1);
    assert(selected_map == GUITAR_EFFECTS);
    fw_para_down();
    assert(guitar_menu && fx_menu);
    fw_foot_down();
    fw_foot_up();
    assert(!fx_menu && guitar_menu && selected_map == GUITAR_EFFECTS);
    fw_para_turn(1);
    assert(selected_map == GUITAR_METRONOME);
    fw_para_down();
    assert(practice == GUITAR_METRONOME && running);
    unsigned prior_tempo = tempo;
    fw_para_turn(10);
    assert(tempo == prior_tempo + 10);
    fw_foot_down();
    fw_foot_up();
    now += 600;
    fw_foot_down();
    fw_foot_up();
    assert(tempo == 100);
    fw_para_down();
    assert(!running);
    fw_foot_down();
    assert(!running);
    now += 710;
    fw_foot_up();
    assert(!practice && guitar_menu);
    fw_para_turn(1);
    fw_para_down();
    assert(input_meter() == 1);
    practice_measure(2000, 110);
    assert(input_key == 45 && input_peak == 2000);
    fw_foot_down();
    fw_foot_up();
    fw_para_turn(1);
    fw_para_down();
    assert(input_meter() == 2);
    fw_para_down();
    practice_measure(80, 0);
    now += 1210;
    fw_tick();
    assert(cal_step == CAL_PLAY);
    practice_measure(6000, 110);
    now += 3010;
    fw_tick();
    assert(cal_step == CAL_REVIEW);
    unsigned old = gate_index;
    fw_para_down();
    assert(!practice && guitar_gate() == 180);
    settings_load();
    assert(guitar_gate() == 180);
    gate_index = old;
    assert(settings_save());
    fw_para_turn(1);
    assert(selected_map == GUITAR_TUNER);
    fw_foot_down();
    fw_foot_up();
    assert(!guitar_menu && selected_map == MAIN_GUITAR && menu == parent && music_paused);
}

static void check_options(void)
{
    settings_size = 0;
    fw_init();
    assert(menu && !fx_menu && !tuner_active() && selected_map == MAIN_PLAY && options == BOOT_MENU);
    fw_para_turn(MAIN_OPTIONS);
    fw_para_down();
    assert(list_count() == 5 && !strcmp(menu_item(0), "GAMEPLAY"));
    assert(!strcmp(menu_item(1), "JUKEBOX") && !strcmp(menu_item(2), "PEDAL") && !strcmp(menu_item(3), "CONTROLS"));
    fw_para_down();
    assert(list_count() == 3 && !strcmp(menu_item(OPT_MARKER), "HITMARKER:ON"));
    fw_para_down();
    health = 100;
    armor = 20;
    hurt_player(20);
    assert(health == 100 && armor == 20 && !hurt_ticks);
    fw_para_down();
    armor = 0;
    fw_para_turn(1);
    fw_para_down();
    hurt_player(20);
    assert(health == 70);
    fw_para_down();
    hurt_player(20);
    assert(health == 60);
    fw_para_turn(1);
    fw_para_down();
    assert(!strcmp(menu_item(OPT_MARKER), "HITMARKER:OFF"));
    toggle_menu();
    assert(options_menu == OPTIONS_ROOT && selected_map == 0);
    fw_para_turn(1);
    fw_para_down();
    assert(list_count() == 4 && !strcmp(menu_item(3), "REPEAT:TRACK"));
    fw_para_turn(3);
    fw_para_down();
    assert(!strcmp(menu_item(3), "REPEAT:ALL"));
    fw_para_down();
    assert(!strcmp(menu_item(3), "REPEAT:NEVER"));
    fw_para_down();
    assert(!strcmp(menu_item(3), "REPEAT:TRACK"));
    fw_para_turn(1);
    fw_para_down();
    fw_para_turn(2);
    fw_para_down();
    toggle_menu();
    assert(selected_map == 1);
    fw_para_turn(1);
    fw_para_down();
    assert(list_count() == 1 && !strcmp(menu_item(0), "BOOT ENTRY:MAIN MENU"));
    fw_para_down();
    fw_para_down();
    assert(!strcmp(menu_item(0), "BOOT ENTRY:GUITAR FX"));
    fw_para_down();
    fw_init();
    assert(!fx_menu && menu && selected_map == MAIN_PLAY);
    fw_para_turn(MAIN_OPTIONS);
    fw_para_down();
    fw_para_turn(2);
    fw_para_down();
    assert(!strcmp(menu_item(0), "BOOT ENTRY:MAIN MENU"));
    fw_para_down();
    toggle_menu();
    assert(selected_map == 2);
    fw_init();
    assert(tuner_active());
    fw_foot_down();
    assert(!tuner_active() && selected_map == MAIN_PLAY);
    fw_para_turn(MAIN_OPTIONS);
    fw_para_down();
    fw_para_turn(2);
    fw_para_down();
    assert(!strcmp(menu_item(0), "BOOT ENTRY:TUNER"));
    fw_para_down();
    toggle_menu();
    fw_para_turn(1);
    fw_para_down();
    assert(list_count() == CONTROL_COUNT + 1 && !strcmp(menu_item(0), "FIRE:E2"));
    fw_para_down();
    assert(learning && tuner_active());
    draw_tuning(110,9,0,1);
    assert(!learned_key);
    draw_tuning(110,9,0,1);
    assert(learned_key == 45);
    fw_para_down();
    assert(!learning && !tuner_active() && guitar_notes[0] == 45 && guitar_notes[3] == 40);
    controls_load();
    assert(guitar_notes[0] == 45);
    fw_para_down();
    fw_foot_down();
    assert(!learning && guitar_notes[0] == 45);
    fw_para_turn(-1);
    fw_para_down();
    assert(reset_prompt && guitar_notes[0] == 45);
    fw_para_down();
    assert(!reset_prompt && !memcmp(guitar_notes, default_notes, CONTROL_COUNT));
    uint32_t lo = control_word(0), hi = control_word(1);
    assert(!fw_param_set(CONTROL_BASE + 3, hi));
    assert(fw_param_set(CONTROL_BASE, lo) && fw_param_set(CONTROL_BASE+1, hi));
    assert(fw_param_set(CONTROL_BASE+2, lo + 1) && control_word(0) == lo);
    assert(fw_param_set(CONTROL_BASE+3, hi) && guitar_notes[0] == 41);
    assert(fw_param_set(CONTROL_BASE, lo) && fw_param_set(CONTROL_BASE+1, hi));
    assert(fw_param_set(CONTROL_BASE+2, lo) && !fw_param_set(CONTROL_BASE+3, hi));
    assert(controls_save(default_notes));
    toggle_menu();
    toggle_menu();
    assert(selected_map == MAIN_OPTIONS);
    fw_init();
    assert(difficulty == EASY && options == (NO_MARKER | EVERYWHERE | AUTO_NEXT | SHUFFLE));
    toggle_menu();
    fw_para_turn(MAIN_MUSIC);
    fw_para_down();
    fw_para_down();
    assert(global_music() && !music_paused);
    fw_para_down();
    assert(!global_music() && music_paused);
    fw_para_down();
    toggle_menu();
    unsigned before = music_restarts;
    fw_para_turn(-MAIN_MUSIC);
    fw_para_down();
    assert(!menu && !music_paused && music_restarts == before);
    toggle_menu();
    assert(!music_paused);
    loops++;
    fw_tick();
    assert(playing_map >= 0 && playing_map < SONG_COUNT);
    if (SONG_COUNT > 1) assert(playing_map != 0);
    options &= ~SHUFFLE;
    int next = (playing_map + 1) % SONG_COUNT;
    loops++;
    fw_tick();
    assert(playing_map == next && last_loop == loops);
    options |= NO_REPEAT;
    play_track(SONG_COUNT - 1);
    loops++;
    fw_tick();
    assert(!track_on && music_paused);
    options |= SHUFFLE;
    start_shuffle(SONG_COUNT - 1);
    play_track(0);
    unsigned char visited[SONG_COUNT];
    memset(visited, 0, sizeof visited);
    for (int i = 0; i < SONG_COUNT; i++) {
        assert(track_on && !visited[playing_map]);
        visited[playing_map] = 1;
        loops++;
        fw_tick();
    }
    assert(!track_on && music_paused);
    settings_size = 0;
}

static void check_settings(void)
{
    settings_size = settings_writes = 0;
    fw_init();
    options &= ~BOOT_MASK;
    enter_effects();
    assert(effects_setting() == FX_CRUNCH);
    fw_para_down();
    fw_para_turn(1);
    fw_para_turn(1);
    assert(!settings_writes); /* Previewing a preset never wears the flash. */
    fw_para_down();
    assert(settings_writes == 1);
    fw_para_turn(1);
    fw_para_down(); /* BYPASS */
    assert(settings_writes == 2);
    toggle_menu();
    assert(settings_writes == 2);
    fw_para_turn(MAIN_GUITAR);
    fw_para_down();
    settings |= 8;
    if (!boot_tag) settings |= 7u << 8; /* Older VDF1 records may have a tone byte. */
    fw_init();
    assert(fx_menu && fx_preset == FX_SUB && fx_bypass);
    assert(!(current_settings() & 0xff08));
    settings = 0xffffffffu;
    fw_init();
    assert(effects_setting() == FX_CRUNCH && options == BOOT_MENU);
    settings_size = 0;
}

static void check_play_icon(int y, int color)
{
    column = 8;
    memset(strip, 0, sizeof strip);
    last_frame = now + 100;
    draw_menu_items();
    for (int i = 1; i <= 4; i++)
        for (int k = 0; k < 7; k++)
            assert(strip[y+k][i] == (abs(3-k) <= 4-i ? color : 0));
    for (int k = 0; k < 12; k++) assert(!strip[k][1]); /* No PLAYING header. */
}

static void check_hits_and_doors(void)
{
    fw_init();
    enter_effects();
    assert(led == FOOTSWITCH_IDLE);
    fw_tick();
    now += 800;
    fw_tick();
    assert(led_brightness() == 63);
    now += 800;
    fw_tick();
    assert(led_brightness() == 25 && led == GP5_LED_RGB(7,2,1));
    now += 1600;
    fw_tick();
    assert(led_brightness() == 100 && led == FOOTSWITCH_IDLE);
    assert(menu && fx_menu && music_paused && effects_setting() == FX_CRUNCH);
    uint32_t id, value;
    fw_dsp_ready();
    assert(fw_take(&id, &value) && !id && value == (FX_CRUNCH | VD_LOCAL_AMP));
    assert(!fw_take(&id, &value));
    fw_para_down();
    fw_para_turn(1);
    fw_para_down();
    assert(effects_setting() == FX_RHYTHM);
    fw_para_turn(1);
    fw_para_down();
    assert(fx_menu && effects_setting() == FX_BYPASS);
    fw_para_down();
    fw_foot_down();
    fw_foot_up();
    assert(!fx_menu && !guitar_menu && selected_map == MAIN_PLAY && effects_setting() == FX_RHYTHM);
    check_menu_ignores_strings();
    assert(fw_take(&id, &value) && value == FX_RHYTHM);
    check_menu_pixels();
    fw_para_turn(-1);
    check_about();
    fw_para_turn(1);
    assert(selected_map == MAIN_PLAY);
    fw_para_turn(MAIN_GUITAR - MAIN_PLAY);
    check_guitar_menu();
    fw_para_turn(-1);
    assert(selected_map == MAIN_MUSIC && !strcmp(menu_item(MAIN_MUSIC), "JUKEBOX"));
    fw_para_down();
    assert(music_menu && music_paused);
    check_menu_ignores_strings();
    fw_para_down();
    assert(playing_map == 0 && menu && !music_paused);
    check_play_icon(HEIGHT/2 - 3, 0xffff);
    fw_para_turn(-1);
    assert(selected_map == SONG_COUNT - 1);
    if (SONG_COUNT > 2) check_play_icon(HEIGHT/2 - 3 + 11, MENU_ORANGE);
    fw_foot_down();
    fw_foot_up();
    assert(!music_menu && menu && music_paused);
    unsigned jukebox_restarts = music_restarts;
    fw_para_down();
    assert(music_menu == MUSIC_BROWSE && music_paused);
    fw_para_down();
    assert(!music_paused && music_restarts == jukebox_restarts);
    assert(!fw_param_set(0x5644, SONG_COUNT + 1));
    assert(!fw_param_set(1, 1));
    assert(fw_param_set(0x5644, 0) && music_paused);
    assert(fw_param_set(0x5644, 1) && !music_paused && playing_map == 0);
    assert(music_restarts == jukebox_restarts + 1);
    fw_foot_down();
    fw_foot_up();
    assert(music_paused);
    /* A USB track selection leaves both the child and its GUITAR parent. */
    for (int nested_fx = 0; nested_fx <= 1; nested_fx++) {
        fw_para_turn(1);
        fw_para_down();
        assert(guitar_menu && selected_map == GUITAR_TUNER);
        if (nested_fx) {
            fw_para_turn(1);
            fw_para_down();
            assert(guitar_menu && fx_menu);
        }
        assert(fw_param_set(0x5644, 1));
        assert(!fx_menu && !guitar_menu && music_menu == MUSIC_PLAYING);
        assert(!music_paused && playing_map == 0);
        fw_foot_down();
        fw_foot_up();
        assert(!music_menu && !guitar_menu && selected_map == MAIN_MUSIC && music_paused);
    }
    fw_para_turn(-1);
    fw_para_down();
    assert(levels_menu && selected_map == 0);
    check_menu_ignores_strings();
    fw_para_turn(-1);
    assert(selected_map == MAP_COUNT - 1);
    fw_para_down();
    fw_para_up();
    assert(!menu && !music_paused && !para_pending && map_index == MAP_COUNT - 1);
    unsigned before_pause = music_restarts;
    health = 73;
    toggle_menu();
    assert(menu == 1 && music_paused && selected_map == MAIN_PLAY);
    check_menu_ignores_strings();
    fw_para_turn(-1);
    fw_para_down();
    assert(about_page == ABOUT_BUILD && music_paused && music_restarts == before_pause);
    check_menu_ignores_strings();
    fw_para_turn(-1);
    assert(about_page == ABOUT_CREDITS);
    fw_para_turn(1);
    assert(about_page == ABOUT_BUILD);
    fw_para_down();
    assert(!about_page && menu == 1 && health == 73);
    fw_para_turn(MAIN_GUITAR - MAIN_ABOUT);
    check_guitar_menu();
    fw_para_turn(-2);
    fw_para_down();
    assert(levels_menu && selected_map == map_index);
    fw_para_turn(1);
    assert(selected_map == 0);
    fw_foot_down();
    fw_foot_up();
    assert(!levels_menu && menu && selected_map == MAIN_LEVELS);
    fw_para_turn(-1);
    fw_para_down();
    assert(!menu && !music_paused && health == 73);
    assert(music_restarts == before_pause);
    fw_init();
    fw_foot_down();
    fw_foot_up();
    fw_foot_down();
    fw_foot_up();
    assert(menu == 2);
    fw_para_down();
    int ammo_before_hold = bullets;
    fw_foot_down();
    now += 699;
    fw_tick();
    assert(!menu);
    now++;
    fw_tick();
    assert(menu == 1 && bullets == ammo_before_hold);
    fw_foot_up();
    assert(menu == 1);
    fw_foot_down();
    fw_foot_up();
    assert(!menu && map_index == MAP_COUNT - 1 && health == 73);
    const int sector = player.sector;
    const Edge portal = {.neighbor = sector};
    door_top[sector] = ceilings[sector] = floors[sector];
    raise_door(sector, floors[sector] + 55);
    raise_door(sector, floors[sector] + 55);
    assert(moving_doors == 1);
    for (int tick = 0; tick < 23; tick++) tick_doors();
    assert(!open_portal(sector, &portal));
    tick_doors();
    assert(open_portal(sector, &portal));
    while (moving_doors) tick_doors();
    assert(ceilings[sector] == floors[sector] + 55);

    memset(alive, 0, sizeof(alive));
    angle = 0;
    face();
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (spawns[i].imp < 0) continue;
        positions[i] = (Position){.x = player.x, .y = player.y, .sector = sector};
        alive[i] = 1;
        strength[i] = 3;
        shoot();
        assert(hit_ticks && strength[i] == 2);
        positions[i].y += 19;
        hit_ticks = 0;
        shoot();
        assert(!hit_ticks && strength[i] == 2);
        break;
    }
}

static void start_game(void)
{
    checkpoint_size = 0; /* Independent scenarios start without a previous run. */
    fw_init();
    fw_foot_down();
    fw_foot_up();
    fw_para_down();
    assert(!menu && !effects_active());
}

static void check_projectiles(void)
{
    start_game();
    const float z = sectors[player.sector].floor + 36;
    // The same shot hits a stationary player and misses one who stepped aside.
    Shot test = {player.x - 20, player.y, z, 3, 0, 0, player.sector, 40, 1};
    Shot dodge = test;
    for (int i = 0; i < 8 && test.life; i++) advance_shot(&test);
    assert(health == 90 && !test.life);
    player.y += 32;
    for (int i = 0; i < 8 && dodge.life; i++) advance_shot(&dodge);
    assert(health == 90);

    // Shoot from one unit inside a solid wall towards its midpoint.
    for (unsigned n = 0; n < SECTOR_COUNT; n++) {
        const Sector *s = &sectors[n];
        for (int i = s->first; i < s->first + s->count; i++) {
            const Edge *e = edge_at(i);
            if (e->neighbor >= 0 || e->length < 16 || s->ceiling - s->floor < 40) continue;
            float dx = -(float)e->dy / e->length, dy = (float)e->dx / e->length;
            Shot wall = {e->x + e->dx * .5f - dx, e->y + e->dy * .5f - dy,
                         s->floor + 32, dx * 3, dy * 3, 0, (int)n, 40, 1};
            advance_shot(&wall);
            assert(!wall.life);
            // Walk into the same wall and cast the camera ray straight at it.
            player = (Camera){.x = e->x + e->dx * .5f - dx * 8,
                              .y = e->y + e->dy * .5f - dy * 8, .sector = n};
            if (!inside(n, player.x, player.y) || !clears_walls(n, player.x, player.y)) continue;
            for (int step = 0; step < 12; step++) move(dx, dy);
            Hit camera = boundary(&player, player.sector, dx, dy, 0);
            assert(camera.edge == e && camera.distance >= 3.99f && camera.distance < 5.1f);
            return;
        }
    }
    assert(0 && "map has no solid wall");
}

static void check_armor_and_barrels(void)
{
    start_game();
    armor = 100;
    hurt_player(30);
    assert(health == 80 && armor == 90);
    blue_armor = 1;
    hurt_player(30);
    assert(health == 65 && armor == 75);
    assert(led == GP5_LED_RGB(32, 0, 0));
    for (int i = 0; i < 18; i++) fw_tick();
    assert(led == FOOTSWITCH_IDLE);

    int first = -1, second = -1;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) {
        if (spawns[i].imp != BARREL) continue;
        if (first < 0) first = i;
        else { second = i; break; }
    }
    if (second < 0) return;
    memset(alive, 0, sizeof(alive));
    positions[first] = positions[second] = (Position){player.x, player.y, player.sector};
    alive[first] = alive[second] = 1;
    health = armor = 200;
    menu = 0;
    unsigned barrels = stats[ST_BARRELS];
    damage_actor(first, 2);
    for (unsigned t = 0; t < 16; t++) fw_tick();
    assert(alive[second] > 1 && health == 72 && armor == 72 && !kills);
    assert(stats[ST_BARRELS] == barrels + 2);

    start_game();
    memset(alive, 0, sizeof alive);
    int victims = 0;
    for (unsigned i = 0; i < SPAWN_COUNT && victims < 3; i++) {
        if (spawns[i].imp < 0) continue;
        positions[i] = positions[first] = (Position){player.x, player.y, player.sector};
        strength[i] = alive[i] = 1;
        victims++;
    }
    if (!victims) return;
    unsigned total = stats[ST_KILLS], blasts = stats[ST_BLAST_KILLS];
    health = 200;
    explode_barrel(first);
    assert(kills == victims && stats[ST_KILLS] == total + victims);
    assert(stats[ST_BLAST_KILLS] == blasts + victims && stats[ST_MULTI] >= (unsigned)victims);
    assert(streak == (unsigned)victims && stats[ST_STREAK] >= streak && stats[ST_MAP_BEST] >= streak);
    hurt_player(1);
    assert(!streak);
    finished = 1;
    unsigned unhurt = stats[ST_UNHURT];
    fw_tick();
    assert(stats[ST_UNHURT] == unhurt);
}

static void check_monster_voices(void)
{
    static const struct { int kind; MonsterVoice voice; } cases[] = {
        {3004, {POS_ALERT, POS_PAIN, PISTOL, ENEMY_DOWN}},
        {9, {POS_ALERT, POS_PAIN, SHOTGUN, ENEMY_DOWN}},
        {65, {POS_ALERT, POS_PAIN, SHOTGUN, ENEMY_DOWN}},
        {3001, {IMP_ALERT, POS_PAIN, FIRE_LAUNCH, IMP_DOWN}},
        {3002, {DEMON_ALERT, DEMON_PAIN, DEMON_BITE, DEMON_DOWN}},
        {58, {DEMON_ALERT, DEMON_PAIN, DEMON_BITE, DEMON_DOWN}},
        {3003, {BARON_ALERT, DEMON_PAIN, FIRE_LAUNCH, BARON_DOWN}},
        {69, {KNIGHT_ALERT, DEMON_PAIN, FIRE_LAUNCH, KNIGHT_DOWN}},
        {3005, {CAC_ALERT, DEMON_PAIN, FIRE_LAUNCH, CAC_DOWN}},
    };
    for (unsigned i = 0; i < COUNT(cases); ++i) {
        MonsterVoice v = monster_voice(cases[i].kind);
        assert(!memcmp(&v, &cases[i].voice, sizeof v));
    }
}

static void check_stats_transfer(void)
{
    uint32_t values[ST_COUNT], word;
    stored_size = writes = 0;
    fw_init();
    assert(!host_connected());
    assert(menu && fw_param_get(STATS_BASE, &word) && (word & 65535) == (STATS_OWNER & 65535));
    assert(host_connected());
    now += 3000;
    assert(!host_connected());
    now -= 3000;
    assert(fw_param_get(STATS_BASE + 36, &word) && word);
    assert(fw_param_get(STATS_BASE + 37, &word) && word == (current_settings() & 65535));
    assert(fw_param_get(STATS_BASE + 38, &word) && word == current_settings() >> 16);
    assert(fw_param_get(STATS_BASE + 39, &word) && word == 5);
    assert(!fw_param_get(STATS_BASE + 40, &word));
    assert(!fw_param_set(0x56c0, 0) && !fw_param_set(0x56d0, 1));
    unsigned preset = current_settings();
    assert(fw_param_set(SETTINGS_EXPECT, preset));
    assert(!fw_param_set(SETTINGS_APPLY, 0));
    assert(fw_param_set(SETTINGS_EXPECT, preset));
    now += 2000;
    assert(!fw_param_set(SETTINGS_APPLY, FX_SUB));
    assert(fw_param_set(SETTINGS_EXPECT, preset));
    assert(fw_param_set(SETTINGS_APPLY, FX_SUB) && settings == (FX_SUB | boot_tag));
    stats[0] = 12;
    assert(!fw_param_set(DATA_RESET, stats_hash(stats) ^ 1));
    menu = 0;
    assert(!fw_param_set(DATA_RESET, stats_hash(stats)));
    menu = 2;
    fail_store = 1;
    assert(!fw_param_set(DATA_RESET, stats_hash(stats)) && stats[0] == 12);
    fail_store = 0;
    assert(fw_param_set(DATA_RESET, stats_hash(stats)));
    assert(!stats[0] && fx_preset == FX_CRUNCH && options == BOOT_MENU && resume_map < 0);
    options_menu = OPTIONS_ROOT;
    selected_map = list_count() - 1;
    stats[1] = 17;
    assert(!strcmp(menu_item(selected_map), "RESET"));
    interact();
    assert(reset_prompt && stats[1] == 17);
    toggle_menu();
    assert(!reset_prompt && stats[1] == 17);
    interact();
    interact();
    assert(menu && !options_menu && !stats[1]);
    fw_init();
    assert(!stats[1] && !memcmp(guitar_notes, default_notes, CONTROL_COUNT));
    settings_size = stored_size = writes = 0;
    fw_init();
    for (unsigned i = 0; i < ST_COUNT; ++i) values[i] = 0xf0000010u + i;
    assert(!fw_param_set(STATS_BASE, stats_hash(stats) ^ 1));
    assert(fw_param_set(STATS_BASE, stats_hash(stats)));
    assert(!fw_param_set(STATS_BASE + 2, 1));
    for (int attempt = 0; attempt < 4; attempt++) {
        assert(fw_param_set(STATS_BASE, stats_hash(stats)));
        for (unsigned i = 0; i < ST_COUNT; ++i)
            assert(fw_param_set(STATS_BASE + 1 + i, values[i]));
        if (!attempt) ++plucks;
        fail_store = attempt == 1;
        assert(fw_param_set(STATS_COMMIT, stats_hash(values) ^ (attempt == 2)) == (attempt == 3));
        assert(writes == (attempt == 3));
    }
    fw_init();
    assert(!memcmp(stats, values, sizeof values));
    assert(fw_param_get(STATS_BASE + 3, &word) && word == 0xf000);
    menu = 0;
    assert(!fw_param_set(STATS_BASE, stats_hash(stats)));
    stored_size = writes = 0;
}

static void check_statistics(void)
{
    stored[0] = 50;
    stored_size = 4; /* Incomplete record must not become a valid total. */
    writes = 0;
    input_note = QUIET;
    input_attack = 0;
    fw_init();
    assert(!stats[ST_PLUCKS]);
    plucks += 5;
    for (int i = 0; i < 200; i++) fw_tick();
    assert(!writes && !stats[ST_SECONDS]);
    toggle_menu();
    assert(writes == 1 && stored[ST_PLUCKS] == 5);
    fw_para_turn(-1);
    fw_para_down();
    fw_para_turn(ABOUT_STATS - ABOUT_BUILD);
    assert(!strcmp(menu_item(0), "PLUCKS:5"));
    plucks++;
    fw_tick();
    assert(!strcmp(menu_item(0), "PLUCKS:6") && writes == 1);
    stats[ST_SECONDS] = 3788;
    assert(!strcmp(menu_item(1), "PLAYED:1:03:08"));
    toggle_menu();
    assert(writes == 2);
    start_game();
    assert(writes == 2);
    memset(alive, 0, sizeof alive);
    for (int i = 0; i < 100; i++) fw_tick();
    assert(stats[ST_SECONDS] == 3789);
    shoot();
    assert(stats[ST_SHOTS] == 1 && !stats[ST_HITS]);
    hurt_player(100);
    fw_tick();
    fw_tick();
    assert(writes == 3 && stored[ST_DEATHS] == 1);
    play(USE, 1);
    assert(!damaged && !streak && health == 100 && !menu);
    finished = secret_exit = 1;
    fw_tick();
    fw_tick();
    assert(writes == 4 && stored[ST_SECRET] == 1 && stored[ST_UNHURT] == 1);
    plucks++;
    fail_store = 1;
    stats_save();
    fail_store = 0;
    stats_save();
    assert(writes == 5);
    fw_init();
    assert(stats[ST_CLEARS] == 1 && stats[ST_DEATHS] == 1 && stats[ST_PLUCKS] == 7);
    stored_size = checkpoint_size = 0;
}

static void check_checkpoint(void)
{
    start_game();
    assert(checkpoint_size == ENTRY_SIZE);
    Camera origin = player;
    play(FORWARD, 1);
    float walk = (player.x-origin.x)*origin.dx + (player.y-origin.y)*origin.dy;
    player = origin;
    play(RUN, 2);
    float run = (player.x-origin.x)*origin.dx + (player.y-origin.y)*origin.dy;
    assert(run > 2 * walk && run > 0);
    Camera stopped = player;
    play(QUIET, 2);
    assert(stopped.x == player.x && stopped.y == player.y);
    player = origin;
    assert(active_slot() == 2);
    play(NEXT_WEAPON, 20);
    assert(active_slot() == 1);
    play(NEXT_WEAPON, 1);
    assert(active_slot() == 2);
    input_note = QUIET;
    fw_para_down();
    now += 700;
    fw_tick();
    fw_para_up();
    assert(!automap && (player.x != origin.x || player.y != origin.y));
    stopped = player;
    fw_tick();
    assert(player.x == stopped.x && player.y == stopped.y);
    fw_para_down();
    fw_para_up();
    assert(automap);
    int more = fw_draw(1);
    while (more) more = fw_draw(0);
    fw_para_down();
    fw_para_up();
    assert(!automap && !para_pending);
    uint32_t reported;
    assert(fw_param_get(0x56fa, &reported) && reported == 1);
    unsigned frames = game_frames;
    more = fw_draw(1);
    while (more) more = fw_draw(0);
    assert(game_frames == frames + 1);
    assert(fw_param_get(0x56f8, &reported) && reported == (game_frames & 65535));
    assert(!fw_param_set(0x56f8, 0));
    health = 77;
    keys = 5;
    kills = 9;
    streak = 4;
    damaged = 1;
    backpack = berserk = 1;
    arsenal = 31;
    rockets = 97;
    cells = 598;
    selected_slot = BIG_GUN;
    bullets = 385;
    shield_ticks = 1500;
    cloak_ticks = 3500;
    level_ticks = 123456;
    suit_ticks = 1200;
    vision_ticks = 2300;
    full_map = 1;
    visit_floor(0, 9);
    angle = -12;
    player.x += 0.25f;
    eye_offset = 12;
    float x = player.x;
    door_top[0] += 8;
    active_platforms = press_count = timed_count = 1;
    platforms[0] = (Platform){1, floors[1] - 12, floors[1], 225, 2};
    presses[0] = (Press){2, ceilings[2], -1, 1};
    timed_doors[0] = (TimedDoor){3, ceilings[3], 325};
    Edge switch_edge = {.flags = 7 << 7, .action = 103, .tag = 22};
    press_switch(&switch_edge);
    switch_edge.action = 139;
    assert(change_lighting(&switch_edge, 0));
    floors[1] -= 6;
    ceilings[2] -= 10;
    if (SPAWN_COUNT) alive[0] = 0;
    toggle_menu();
    assert(!save_failed && checkpoint_size > SAVE_HEADER);
    unsigned writes_before = checkpoint_writes;
    toggle_menu();
    toggle_menu();
    assert(checkpoint_writes == writes_before);
    fw_init();
    toggle_menu();
    fw_para_down();
    assert(!menu && health == 77 && keys == 5 && kills == 9 && streak == 4 && damaged);
    assert(level_ticks == 123456 && suit_ticks == 1200 && vision_ticks == 2300);
    assert(full_map && visited(0) && eye_offset == 12);
    assert(backpack && berserk && bullets == 385);
    assert(arsenal == 31 && rockets == 97 && cells == 598 && active_slot() == BIG_GUN);
    assert(timed_count == 1 && timed_doors[0].sector == 3 && timed_doors[0].wait == 325);
    assert(pressed[0] == 128 && light_count == 1);
    Sector lit = {.tag = 22, .light = 173};
    vision_ticks = 0;
    assert(sector_light(&lit, 0) == 35);
    switch_edge.action = 13;
    assert(change_lighting(&switch_edge, 1));
    assert(sector_light(&lit, 0) == 255);
    assert(active_platforms == 1 && platforms[0].wait == 225 && floors[1] == sectors[1].floor - 6);
    assert(press_count == 1 && presses[0].speed == -1 && ceilings[2] == sectors[2].ceiling - 10);
    assert(shield_ticks == 1500 && cloak_ticks == 3500);
    hurt_player(20);
    assert(health == 77);
    assert(angle == 348 && player.x == x && ceilings[0] == sectors[0].ceiling + 8);
    if (SPAWN_COUNT) assert(!alive[0]);
    health = 65;
    now += 120001;
    fw_tick();
    assert(checkpoint.health == 65 && checkpoint_writes == writes_before + 1);
    fail_store = 1;
    health = 20;
    toggle_menu();
    assert(save_failed && checkpoint.health == 65);
    fail_store = 0;
    checkpoint.layout ^= 1;
    fw_init();
    toggle_menu();
    fw_para_down();
    assert(player.x == START_X && !kills && !streak && !keys);
    checkpoint_size = stored_size = 0;
}

static void check_difficulty(void)
{
    static const unsigned masks[] = {2, 4, 1, 1, 4};
    for (unsigned skill = 0; skill < SKILL_COUNT; skill++) {
        assert(valid_settings((skill << 24) | FX_CRUNCH));
        spawn_mask = skill_mask(skill);
        assert(spawn_mask == masks[skill]);
        for (int mask = 0; mask < 8; mask++) {
            Spawn item = {.sector = 123 | (mask << 12)};
            assert(spawn_enabled(&item) == (!mask || (mask & masks[skill])));
        }
    }
    assert(!valid_settings((SKILL_COUNT << 24) | FX_CRUNCH));
    difficulty = NORMAL;
    restart();
}

static void check_platforms(void)
{
    start_game();
    int n = player.sector;
    int base = floors[n];
    assert(move_floor(n, base - 15, 4, 1));
    assert(!move_floor(n, base - 30, 2, 0));
    for (int i = 0; i < 4; i++) tick_platforms();
    assert(floors[n] == base - 15 && saved_floor(n) == base);
    for (int i = 0; i < 250; i++) tick_platforms();
    assert(floors[n] == base - 15);
    for (int i = 0; i < 5; i++) tick_platforms();
    assert(!active_platforms && floors[n] == base);
    assert(move_floor(n, base - 9, 2, 0));
    tick_platforms();
    assert(floors[n] == base - 2 && saved_floor(n) == base - 9);
    for (int i = 0; i < 5; i++) tick_platforms();
    assert(!active_platforms && floors[n] == base - 9);
    Edge trigger = {.tag = 1, .action = 123};
    assert(!activate_floor(&trigger, 1));
    trigger.action = 120;
    assert(!activate_floor(&trigger, 0));
    restart();
    assert(floors[n] == base && !active_platforms);
    options &= ~GOD;
    difficulty = NORMAL;
    door_top[n] = ceilings[n] = base + 50;
    presses[0] = (Press){n, base + 50, -2, 1};
    press_count = 1;
    tick_presses();
    assert(ceilings[n] == base + 48 && health == 100);
    tick_presses();
    assert(presses[0].speed == 2 && health == 90);
    tick_presses();
    assert(ceilings[n] == door_top[n] && presses[0].speed == -2);
    player_noise();
    assert(noise_ticks && (heard[n >> 3] & (1u << (n & 7))));
    restart();
    assert(!press_count && !noise_ticks);
}

static void check_timed_door(void)
{
    start_game();
    int n = player.sector;
    int base = floors[n];
    ceilings[n] = door_top[n] = base;
    open_door(n, base + 64, 1);
    while (moving_doors) tick_doors();
    for (int i = 0; i < 400; i++) tick_timed_doors();
    assert(timed_count == 1 && !timed_doors[0].wait);
    tick_timed_doors();
    assert(timed_doors[0].wait == 400 && ceilings[n] == base + 64);
    player.sector = n ? 0 : 1;
    for (unsigned i = 0; i < SPAWN_COUNT; i++) alive[i] = 0;
    for (int i = 0; i < 432; i++) tick_timed_doors();
    assert(!timed_count && ceilings[n] == base);
    open_door(n, base + 64, 31);
    while (moving_doors) tick_doors();
    open_door(n, base, 16);
    for (int i = 0; i < 32; i++) tick_timed_doors();
    assert(ceilings[n] == base && timed_count == 1);
    for (int i = 0; i < 2999; i++) tick_timed_doors();
    assert(!moving_doors);
    tick_timed_doors();
    assert(!timed_count && moving_doors);
    while (moving_doors) tick_doors();
    assert(ceilings[n] == base + 64);
    open_door(n, base + 64, 1);
    open_door(n, base + 64, 31);
    assert(!timed_count);
    restart();
}

static void check_extra_slots(void)
{
    start_game();
    arsenal = 31;
    cells = 41;
    rockets = 1;
    shells = 2;
    int ammo = bullets;
    for (int slot = LAUNCHER; slot <= LAST_SLOT; slot++) {
        assert(available_slot(slot));
        selected_slot = slot;
        now += 1500;
        shoot();
        assert(fired_slot == slot);
        if (slot != CHAINSAW && slot != PLASMA_GUN) assert(!available_slot(slot));
        else assert(available_slot(slot));
    }
    assert(!cells && !rockets && !shells && bullets == ammo);
    unsigned reloads = played[DOUBLE_LOAD];
    now += 590;
    fw_tick();
    assert(played[DOUBLE_LOAD] == reloads);
    now += 10;
    fw_tick();
    fw_tick();
    assert(played[DOUBLE_LOAD] == reloads + 1);
    assert(active_slot() == 2);
    restart();
    assert(!arsenal && active_slot() == 2);
}

static void check_steps(void)
{
    start_game();
    Edge portal = {.neighbor = 1};
    floors[0] = 0;
    ceilings[0] = ceilings[1] = 128;
    floors[1] = 24;
    assert(can_step(0, &portal, floors[0]));
    floors[1]++;
    assert(open_portal(0, &portal) && !can_step(0, &portal, floors[0]));
    /* The same edge is crossable from a ledge over a narrow gap. */
    assert(can_step(0, &portal, floors[1]));
    ceilings[0] = floors[1] + 47;
    assert(!can_step(0, &portal, floors[1]));
    unsigned before = played[LAND];
    change_height(24);
    assert(eye_offset == -24);
    for (int i = 0; i < 24; i++) settle_camera();
    assert(!eye_offset && played[LAND] == before);
    change_height(-64);
    for (int i = 0; i < 45; i++) settle_camera();
    assert(!eye_offset && !fall_speed && played[LAND] == before + 1);
    assert(power_visible(301) && !power_visible(20) && power_visible(1) && !power_visible(0));
    restart();
}

static void check_exploration(void)
{
    start_game();
    options &= ~GOD;
    difficulty = NORMAL;
    armor = 0;
    health = 100;
    level_ticks = 92;
    visit_floor(0, 7);
    assert(health == 95);
    suit_ticks = 10;
    visit_floor(0, 16);
    assert(health == 95);
    reset_exploration();
    visit_floor(0, 9);
    assert(visited(0) && pickup_ticks);
    pickup_ticks = 0;
    visit_floor(0, 9);
    assert(!pickup_ticks);
    Sector glow = {.animation = (8 << 8) | 3, .light = 192};
    assert(sector_light(&glow, 0) > sector_light(&glow, 512));
    vision_ticks = 1;
    assert(sector_light(&glow, 512) == 255);
    assert(percentage(0, 0) == 100 && percentage(2, 4) == 50);
    restart();
    assert(!visited(0) && !vision_ticks && !full_map);
}

static void check_intermission(void)
{
    checkpoint_size = checkpoint_writes = 0;
    start_game();
    health = 87;
    armor = 150;
    bullets = 120;
    shells = 16;
    blue_armor = chaingun = has_shotgun = 1;
    int next = next_map();
    unsigned before = music_restarts;
    finished = 1;
    for (int i = 0; i < 4; i++) {
        now += 350;
        fw_tick();
        int more = fw_draw(1);
        while (more) more = fw_draw(0);
    }
    assert(!save_failed && checkpoint_writes == 2 && checkpoint_size == ENTRY_SIZE);
    assert(pin_x >= 0 && pin_x < WIDTH && pin_y >= 12 && pin_y < 68);
    assert(!!cleared_maps == !!TILE(ART + ART_ANIM)[0]);
#ifdef CAMPAIGN
    assert(current_map == MAP_HEADER(0));
    if (INTERMISSION_HEADER) {
        assert(music_restarts == before + 1 && !music_paused && last_song == INTERMISSION_HEADER);
        assert(last_song != current_map);
    }
#else
    (void)before;
#endif
    fw_init();
    toggle_menu();
    assert(resume_map == next);
    assert(!strcmp(menu_item(MAIN_PLAY), "RESUME"));
    if (next >= 0) {
        fw_para_down();
        assert(map_index == next && health == 87 && armor == 150 && bullets == 120);
        assert(blue_armor && has_shotgun && chaingun && shells == 16);
        assert(!finished && !menu && !music_paused);
        hurt_player(200);
        fw_tick();
        assert(checkpoint_writes == 2);
        fw_init();
        toggle_menu();
        fw_para_turn(1);
        fw_para_down();
        fw_para_down(); /* Starting from LEVELS keeps the normal fresh inventory. */
        assert(!menu && map_index == 0 && health == 100 && !armor && !has_shotgun);
    }
    checkpoint.next = 255; /* Missing level in a different campaign build. */
    fw_init();
    assert(resume_map < 0);
    checkpoint_size = stored_size = 0;
}

static int walk_map(int index)
{
    assert(hit_distance(0, 0, 18) == 0);
    assert(hit_distance(-17, 0, 18) == 0);
    assert(hit_distance(-19, 0, 18) < 0);
    assert(hit_distance(40, 18, 18) > 39);
    assert(hit_distance(40, -18, 18) > 39);
    assert(hit_distance(40, 19, 18) < 0);
    check_options();
    check_settings();
    check_stats_transfer();
    check_monster_voices();
    check_statistics();
    check_checkpoint();
    check_difficulty();
    check_platforms();
    check_steps();
    check_extra_slots();
    check_timed_door();
    check_exploration();
    check_intermission();
    check_hits_and_doors();
    check_projectiles();
    check_armor_and_barrels();
    int origin = GRID / 2 * GRID + GRID / 2, tail = 1, end = -1, exit_dir = 0;
    fw_init();
    assert(index >= 0 && index < MAP_COUNT);
    map_index = index;
    restart();
    queue[0] = origin;
    nodes[origin].camera = player;
    nodes[origin].previous = -1;
    for (int head = 0; head < tail && end < 0; head++) {
        int at = queue[head];
        for (int dir = 0; dir < 4; dir++) {
            player = nodes[at].camera;
            eye_offset = nodes[at].height;
            fall_speed = nodes[at].speed;
            /* Player starts of both test WADs face a cardinal direction. */
            angle = 0;
            face();
            health = 100;
            step(dir);
            if (finished) {
                end = at;
                exit_dir = dir;
                break;
            }
            int gx = GRID / 2 + (int)floorf((player.x - START_X) / 10 + 0.5f);
            int gy = GRID / 2 + (int)floorf((player.y - START_Y) / 10 + 0.5f);
            if (gx <= 0 || gx >= GRID || gy <= 0 || gy >= GRID) continue;
            int next = gx + GRID * gy;
            if (nodes[next].previous)
                continue;
            float dx = player.x - nodes[at].camera.x, dy = player.y - nodes[at].camera.y;
            if (dx * dx + dy * dy < 99)
                continue;
            nodes[next].camera = player;
            nodes[next].height = eye_offset;
            nodes[next].speed = fall_speed;
            nodes[next].previous = at;
            nodes[next].direction = dir;
            queue[tail++] = next;
        }
    }
    if (end < 0) {
        fprintf(stderr, "Exit unreachable (%d positions)\n", tail);
        return 1;
    }
    int n = 0;
    for (int at = end; at != origin; at = nodes[at].previous)
        route[n++] = at;
    now = 0;
    restart();
    for (int i = n - 1; i >= 0; i--) {
        int at = route[i];
        guitar_step(nodes[at].direction);
        Camera expect = nodes[at].camera;
        if (fabsf(player.x - expect.x) > 1 || fabsf(player.y - expect.y) > 1) {
            fprintf(stderr,
                    "Replay step %d: sector %d expected %d; angle %d hp %d, position %.1f,%.1f "
                    "expected %.1f,%.1f\n",
                    n - i, player.sector, expect.sector, angle, health, player.x, player.y,
                    expect.x, expect.y);
            return 1;
        }
    }
    guitar_step(exit_dir);
    // E1M8 ends in the arena. The exit search can discover the boss kill
    // across different branches; replay must actually face and shoot both.
    if (label_is(MAP_LABEL(map_index), "E1M8")) {
        for (int step = 0; step < 200 && !finished && health > 0; step++) {
            int target = -1;
            float best = 1e15f;
            for (unsigned i = 0; i < SPAWN_COUNT; i++) {
                if (spawns[i].imp != 3003 || alive[i] != 1) continue;
                float dx = positions[i].x - player.x, dy = positions[i].y - player.y;
                float rank = dx * dx + dy * dy;
                if (!visible(dx, dy, positions[i].sector)) rank += 1e8f;
                if (rank < best) { best = rank; target = i; }
            }
            if (target < 0) break;
            float dx = positions[target].x - player.x, dy = positions[target].y - player.y;
            look_at(bearing(dx, dy));
            play(FIRE, 1);
            if (!finished && !visible(dx, dy, positions[target].sector)) {
                play(USE, 1);
                play(FORWARD, 4);
            }
        }
    }
    assert(finished && health > 0);
    int expected_map = next_map();
    int expected_health = expected_map < 0 ? 100 : health;
    play(USE, 1);
    assert(map_index == (expected_map < 0 ? 0 : expected_map));
    assert(!finished && health == expected_health && player.sector == START_SECTOR);
    printf("Reached exit through guitar commands in %d moves, then restarted.\n", n);
    return 0;
}

int main(void) { return walk_map(0); }
