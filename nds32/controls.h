#ifndef VALEDOOM_CONTROLS_H
#define VALEDOOM_CONTROLS_H

#define CONTROLS_OWNER 0x56444331u /* VDC1 */
unsigned char guitar_notes[CONTROL_COUNT] = DEFAULT_NOTES;
static const unsigned char default_notes[CONTROL_COUNT] = DEFAULT_NOTES;
static const char *const action_labels[CONTROL_COUNT] = {
    "FIRE:", "TURN LEFT:", "TURN RIGHT:", "FORWARD:", "BACKWARD:", "STRAFE LEFT:", "STRAFE RIGHT:", "USE:",
    "RUN:", "NEXT WEAPON:"
};
static int learning, reset_prompt, candidate_key, learned_key;

static int valid_notes(const unsigned char *notes)
{
    for (int i = 0; i < CONTROL_COUNT; i++) {
        if (notes[i] < NOTE_MIN || notes[i] > NOTE_MAX) return 0;
        for (int j = 0; j < i; j++) if (notes[i] == notes[j]) return 0;
    }
    return 1;
}

static void controls_load(void)
{
    learning = reset_prompt = 0;
    unsigned size = gp5_store_load(CONTROLS_OWNER, guitar_notes, CONTROL_COUNT);
    if (size == 8) {
        for (int i = 8; i < CONTROL_COUNT; i++) guitar_notes[i] = default_notes[i];
        size = CONTROL_COUNT;
    }
    if (size != CONTROL_COUNT || !valid_notes(guitar_notes))
        for (int i = 0; i < CONTROL_COUNT; i++) guitar_notes[i] = default_notes[i];
}

static int controls_save(const unsigned char *notes)
{
    if (!valid_notes(notes)) return 0;
    for (int i = 0; i < CONTROL_COUNT; i++) {
        if (guitar_notes[i] == notes[i]) continue;
        if (gp5_store_save(CONTROLS_OWNER, notes, CONTROL_COUNT)) return 0;
        for (int j = 0; j < CONTROL_COUNT; j++) guitar_notes[j] = notes[j];
        break;
    }
    return 1;
}

/* The map fits in two words. Commit a swap as one record after comparing
   both old words. An interrupted or expired transaction has no effect. */
enum { CONTROL_BASE = 0x56e0 };
static uint32_t control_word(unsigned i)
{
    /* Protocol 3 packs five 6-bit note offsets into each word. */
    uint32_t word = 0;
    for (unsigned j = 0; j < 5; j++)
        word |= (uint32_t)(guitar_notes[5*i + j] - NOTE_MIN) << (6*j);
    return word;
}

static int save_words(uint32_t low, uint32_t high)
{
    if ((low | high) >> 30) return 0;
    unsigned char notes[CONTROL_COUNT];
    for (unsigned i = 0; i < CONTROL_COUNT; i++)
        notes[i] = NOTE_MIN + (((i < 5 ? low : high) >> ((i % 5) * 6)) & 63);
    return controls_save(notes);
}

static unsigned control_stage;
static int control_update(unsigned part, uint32_t value)
{
    static uint32_t staged[3], started;
    if (!part) { control_stage = 0; started = gp5_ms(); }
    if (control_stage != part || gp5_ms() - started > 1500) { control_stage = 0; return 0; }
    if (part < 3) { staged[control_stage++] = value; return 1; }
    control_stage = 0;
    return !learning && !reset_prompt && staged[0] == control_word(0) && staged[1] == control_word(1)
           && save_words(staged[2], value);
}

static int binding_owner(int key)
{
    for (int i = 0; i < CONTROL_COUNT; i++)
        if (i != selected_map && guitar_notes[i] == key) return i;
    return -1;
}

/* The platform intercepts both switches while the tuner owns the screen. */
int finish_binding(int confirm)
{
    if (!learning) return 0;
    if (confirm) {
        if (!learned_key) return 1;
        unsigned char notes[CONTROL_COUNT];
        for (int i = 0; i < CONTROL_COUNT; i++) notes[i] = guitar_notes[i];
        int other = binding_owner(learned_key);
        if (other >= 0) notes[other] = notes[selected_map];
        notes[selected_map] = learned_key;
        if (!controls_save(notes)) return 1;
    }
    learning = learned_key = candidate_key = column = 0;
    gp5_tuner_hide();
    return 1;
}
#endif
