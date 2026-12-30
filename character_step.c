/*
 * Zestiria Unlocked - character collision at high frame rates
 *
 * Characters move with a Bullet kinematic character controller, stepped once per frame. What it does at a
 * wall depends on the size of the step: its sideways sweep uses a shape grown by a fixed margin of 0.02,
 * so within 0.02 of a wall the sweep starts out touching it. A running character covers 0.19 in a step at
 * 30 FPS but only 0.03 at 175. Run into a wall at that rate and the character jittered every frame, which
 * kept the run animation blending in and out, and was then held by the first corner it brushed. Running
 * out of one corner of Mt. Mabinogio's circular hall failed 1 time in 7 at 30 FPS, 3 in 7 at 60 and 7 in 7
 * at 175.
 *
 * Above 30 FPS the margin is made small against the step. Above 60 FPS the controller also runs in fixed
 * steps of 1/60 s, and the frames in between show the character on the way from the last step's position
 * to the current one, at most one step behind. 30 FPS is left as it was.
 *
 * Hook point: 0x0085c0b0, CCharacterController::updateAction(world, dt). ECX = controller, +0x08 its
 * collision object, whose position is at +0x40, +0x38 the margin.
 */
#include "character_step.h"
#include "memory.h"

#include <string.h>

#define STEP (1.0f / 60.0f)

#define STOCK_DT (1.0f / 30.0f)
#define MARGIN   0.0034f /* 0.02 is what the game sets */

/* Leave frames about as long as a step alone, so 60 FPS does not alternate between 0 and 2 steps */
#define MIN_DIRECT_DT (STEP * 0.75f)

/* A single step that moves further than this (2 m) is a teleport, not something to show in between */
#define MAX_BLEND 2.0f

#define NUM_SLOTS 64

typedef void (__attribute__((thiscall)) *PFN_UpdateAction)(uint8_t *controller, void *world, float dt);
static PFN_UpdateAction g_orig_update = NULL;

typedef struct {
    const uint8_t *controller;
    uint32_t last_used;
    float    time;     /* not stepped yet */
    float    from[3];  /* before and after the latest step */
    float    to[3];
    float    shown[3]; /* what we last left in the collision object */
} StepState;

static StepState g_slots[NUM_SLOTS];
static uint32_t  g_use_count = 0;

static StepState *get_slot(const uint8_t *controller)
{
    StepState *oldest = &g_slots[0];
    g_use_count++;
    for (int i = 0; i < NUM_SLOTS; i++)
    {
        StepState *s = &g_slots[i];
        if (s->controller == controller)
        {
            s->last_used = g_use_count;
            return s;
        }
        if (s->last_used < oldest->last_used)
            oldest = s;
    }
    memset(oldest, 0, sizeof(*oldest));
    oldest->controller = controller;
    oldest->last_used = g_use_count;
    return oldest;
}

static void restart_at(StepState *s, const float *pos)
{
    memcpy(s->from, pos, sizeof(s->from));
    memcpy(s->to, pos, sizeof(s->to));
    memcpy(s->shown, pos, sizeof(s->shown));
}

static void run_step(uint8_t *controller, void *world, float dt)
{
    float *margin = (float *)(controller + 0x38);
    float stock = *margin;
    if (dt < STOCK_DT * 0.95f && stock > MARGIN)
        *margin = MARGIN;
    g_orig_update(controller, world, dt);
    *margin = stock;
}

/*
 * The controller keeps its own list of the colliders around the character and sweeps against that. It
 * rebuilds the list only when controller+0xa4 is set, and its update sets that when the collision world
 * says something changed this frame (the byte at +0x30 of the object at controller+0xd0) or when the
 * character's collision object is asleep or disabled (state 2 or 5 at +0xe4). On a frame where we do not
 * run the update, that notice was lost: a door whose collision was switched off on such a frame stayed in
 * the list, and the character was held by a door that was no longer there until it walked away. In the
 * Mabinogio ruins at 175 FPS that held the player up at 11 doors in 16.
 *
 * So take the notice on every frame; the next step then rebuilds the list as the update itself would.
 */
static void note_world_change(uint8_t *controller, const uint8_t *object)
{
    const uint8_t *world_state = *(const uint8_t **)(controller + 0xd0);
    int state = *(const int *)(object + 0xe4);
    if ((world_state && world_state[0x30]) || state == 2 || state == 5)
        controller[0xa4] = 1;
}

/* The physics world runs this for each character, always on the same thread */
static void __attribute__((thiscall)) hook_update_action(uint8_t *controller, void *world, float dt)
{
    /* Two scripted movers call it themselves, in a loop, and use the position straight away */
    uintptr_t caller = (uintptr_t)__builtin_return_address(0);
    bool scripted = caller == mem_rebase(0x006ae0e8u) || caller == mem_rebase(0x006ea2bdu);
    uint8_t *object = *(uint8_t **)(controller + 0x08);

    if (scripted || !object || !(dt > 0.0f))
    {
        g_orig_update(controller, world, dt);
        return;
    }

    float *pos = (float *)(object + 0x40);
    StepState *s = get_slot(controller);

    if (dt > MIN_DIRECT_DT)
    {
        if (memcmp(pos, s->shown, sizeof(s->shown)) == 0)
            memcpy(pos, s->to, sizeof(s->to));
        run_step(controller, world, dt);
        restart_at(s, pos);
        s->time = 0.0f;
        return;
    }

    note_world_change(controller, object);

    /* Put the character back where the last step left it, unless the game has moved it since */
    if (memcmp(pos, s->shown, sizeof(s->shown)) == 0)
        memcpy(pos, s->to, sizeof(s->to));
    else
        restart_at(s, pos);

    s->time += dt;
    while (s->time >= STEP)
    {
        memcpy(s->from, pos, sizeof(s->from));
        run_step(controller, world, STEP);
        memcpy(s->to, pos, sizeof(s->to));
        s->time -= STEP;
    }

    float d[3], dist2 = 0.0f;
    for (int i = 0; i < 3; i++)
    {
        d[i] = s->to[i] - s->from[i];
        dist2 += d[i] * d[i];
    }
    if (dist2 < MAX_BLEND * MAX_BLEND)
        for (int i = 0; i < 3; i++)
            pos[i] = s->from[i] + d[i] * (s->time / STEP);
    memcpy(s->shown, pos, sizeof(s->shown));
}

bool character_step_init(void)
{
    static const uint8_t sig[5] = { 0x55, 0x8B, 0xEC, 0x6A, 0xFF };
    uint8_t *update = (uint8_t *)mem_rebase(0x0085c0b0u);
    if (memcmp(update, sig, sizeof(sig)) != 0)
    {
        tz_log("character: WARNING - controller code mismatch, characters can catch on walls above 60 FPS");
        return false;
    }
    g_orig_update = (PFN_UpdateAction)(uintptr_t)mem_hook_trampoline(
        update, sizeof(sig), (void *)(uintptr_t)hook_update_action);
    tz_log("character: wall collision no longer depends on the frame rate (0x0085C0B0)");
    return g_orig_update != NULL;
}
