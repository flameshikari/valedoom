/* A replay drives the same 100 Hz simulation as a guitar. Directions are
   absolute, so looking around while watching must not rotate the player.
   The route buffer belongs to the current geometry and expires on restart. */
static void demo_stop(void)
{
    demo.active = 0;
    last_plucks = guitar_plucks();
    map_index = demo.previous;
    restart();
    menu = 2;
    selected_map = MAIN_SPEEDRUN;
    audio_pause_music(!global_music());
}

static void demo_level(int index)
{
    if (!index) demo.ticks = 0;
    map_index = index;
    restart();
    const uint8_t *data = DEMO_ROUTE;
    if (!data || !DEMO_ROUTE_SIZE) {
        demo_stop();
        return;
    }
    demo.cursor = data;
    demo.end = data + DEMO_ROUTE_SIZE;
    demo.yaw = angle;
    demo.remaining = demo.hold = demo.failed = demo.fast = 0;
}

static void demo_start(void)
{
    if (!DEMO_ROUTE_SIZE) return;
    if (menu == 1) {
        if (save_failed || !progress.next) return;
        resume_map = map_index;
    }
    sync_plucks();
    demo.previous = map_index;
    demo.active = 1;
    demo.rate = 2;
    demo_level(0);
}

static void demo_next(void)
{
    /* Iterate the actual pack, including secret levels and sparse selections.
       Never let a secret exit select a different route or skip later maps. */
    demo_level(map_index + 1 == MAP_COUNT ? 0 : map_index + 1);
}

/* See tools/demo_routes.py. A bearing on the eight-way compass uses
   the low three bits. Other commands carry a nine-bit absolute heading. */
static int demo_command(void)
{
    static const uint8_t timed[] = {USE, QUIET, RUN};
    if (demo.cursor == demo.end) return 0;
    unsigned token = *demo.cursor++;
    unsigned op = token >> 3;
    int heading = (token & 7) * 45;
    if (op < 25) {
        demo.note = op == 24 ? USE : RUN;
        demo.remaining = op == 24 ? 1 : op + 1;
    } else if (op < 28) {
        if (demo.cursor == demo.end) return 0;
        demo.note = timed[op - 25];
        demo.remaining = *demo.cursor++;
    } else {
        if (demo.end - demo.cursor < 2) return 0;
        demo.note = (token >> 1) & 15;
        heading = ((token & 1) << 8) | *demo.cursor++;
        if (heading >= 360 || demo.note > NEXT_WEAPON) return 0;
        demo.remaining = *demo.cursor++;
        if (!demo.remaining) {
            if (demo.end - demo.cursor < 2) return 0;
            demo.remaining = demo.cursor[0] | (demo.cursor[1] << 8);
            demo.cursor += 2;
        }
    }
    /* Use the exact float32 directions recorded by the planner. A few
       ulps at a vertex can change which side of a switch the camera hits. */
    static const float compass[8][2] = {
        { 1.0f,  0.0f},
        { 0.707106769f,  0.707106769f},
        {-4.37113883e-08f,  1.0f},
        {-0.707106769f,  0.707106769f},
        {-1.0f, -8.74227766e-08f},
        {-0.707106829f, -0.707106709f},
        { 1.19248806e-08f, -1.0f},
        { 0.70710665f, -0.707106888f},
    };
    angle = heading;
    if (heading % 45) face();
    else {
        player.dx = compass[heading / 45][0];
        player.dy = compass[heading / 45][1];
    }
    return demo.remaining != 0;
}

static int demo_input(enum GuitarNote *note, int *attack)
{
    if (finished || demo.failed) {
        if (++demo.hold >= (demo.failed || map_index + 1 == MAP_COUNT ? 200u : 60u)) {
            if (demo.failed) demo_stop();
            else demo_next();
        }
        return 0;
    }
    *attack = !demo.remaining;
    if (*attack && !demo_command()) {
        /* A truncated or divergent replay is never a successful finish. */
        demo.failed = 1;
        return 0;
    }
    demo.ticks++;
    demo.remaining--;
    *note = demo.note;
    /* Smooth only the camera. Turns and shots keep their exact simulation tick. */
    int change = (angle - demo.yaw + 540) % 360 - 180;
    demo.yaw = (demo.yaw + (change > 7 ? 7 : change < -7 ? -7 : change) + 360) % 360;
    return 1;
}
