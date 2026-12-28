/*
 * Tales of Zestiria Unified Patch - cutscene animation at high frame rates
 *
 * Event cutscenes play authored clips (camera, characters, props) with one key every 2 ticks (1/30 s).
 * The stock game runs at 30 FPS and only ever shows the keys themselves. At a higher frame rate the
 * sampler interpolates between them, which is what makes motion smooth, but a camera cut is just two
 * neighbouring keys far apart: the camera flew from one shot to the next for 1/30 s, through walls and
 * with characters missing, and anything that changes place or is switched on or off with the cut
 * slid along.
 *
 * A step between two keys that contains such a jump is therefore held: the last key before it is shown
 * until the next one is due, exactly as at 30 FPS. A camera cut holds every clip, so the whole scene
 * changes on one frame. A jump in a single track (a visibility switch, a prop that is moved) holds only
 * that track. Everything else keeps interpolating.
 *
 * Hook points:
 *  - 0x0098a9f0: evaluate a clip at a controller's time into a pose. ECX = controller:
 *      +0x0c clip, +0x14 track table index, +0x18 time, +0x1c speed. Runs on several threads.
 *  - 0x00568c60: TO12::CEventStage::UpdateCamera. ECX = camera, +0x14 its animated values; +0x3c in
 *      those points at the camera's position and +0x40 at its rotation, inside the pose they were
 *      sampled into.
 */
#include "cutscene_anim.h"
#include "fps.h"
#include "memory.h"

#include <math.h>
#include <string.h>

#define KEY_TICKS 2.0f

/* A step is a jump when it is this many times larger than the steps on both sides of it. In the opening
 * cutscene real motion stays below 2 and cuts are above 300. */
#define JUMP_RATIO 6.0f
#define JUMP_MIN   1e-4f

typedef struct {
    uint8_t  unk00[0x0c];
    void    *clip;
    uint32_t unk10;
    int32_t  table;
    float    time;
    float    speed;
} AnimController;

typedef struct {
    uint32_t  unk00;
    float    *values;      /* the tracks' floats, back to back */
    uint32_t  num_tracks;
    uint32_t *tracks;      /* {format, id} each; format bits 0-3 = number of floats */
    uint32_t  unk10;
    uint32_t *track_tables;
} AnimPose;

typedef void (__attribute__((thiscall)) *PFN_Evaluate)(AnimController *ctl, AnimPose *pose, void *arg);
typedef void (__attribute__((thiscall)) *PFN_UpdateCamera)(uint8_t *camera);
static PFN_Evaluate     g_orig_evaluate = NULL;
static PFN_UpdateCamera g_orig_update_camera = NULL;

/* Keys around the current step: [0] one before it, [1] its start, [2] its end, [3] and [4] after it */
#define NUM_KEYS  5
#define NUM_SLOTS 128

typedef struct {
    const AnimController *ctl;
    const void *clip;
    uint32_t    num_floats;
    uint32_t    last_frame;
    int32_t     step;              /* index of the current step; its start is step * KEY_TICKS */
    float      *keys[NUM_KEYS];
    float      *mem;
    uint32_t    mem_floats;
} KeyCache;

static KeyCache g_slots[NUM_SLOTS];
static SRWLOCK  g_lock = SRWLOCK_INIT; /* slot table and camera state; a slot in use belongs to its thread */

/* The event camera's clock and the steps of it that hold a cut */
static const float *g_camera_pos = NULL, *g_camera_rot = NULL; /* where its pose goes */
static float    g_camera_time = 0.0f;
static float    g_camera_speed = 0.0f;
static uint32_t g_camera_frame = 0;
static int32_t  g_cut_step[2] = { -1, -1 }; /* the current and the next step, or -1 */

static void __attribute__((thiscall)) hook_update_camera(uint8_t *camera)
{
    uint8_t *anim = *(uint8_t **)(camera + 0x14);
    AcquireSRWLockExclusive(&g_lock);
    g_camera_pos = anim ? *(float **)(anim + 0x3c) : NULL;
    g_camera_rot = anim ? *(float **)(anim + 0x40) : NULL;
    ReleaseSRWLockExclusive(&g_lock);
    g_orig_update_camera(camera);
}

static const uint32_t *pose_tracks(const AnimController *ctl, const AnimPose *pose)
{
    if (ctl->table == -1)
        return pose->tracks;
    return pose->track_tables + 2u * pose->num_tracks * (uint32_t)ctl->table;
}

static KeyCache *get_slot(const AnimController *ctl, uint32_t num_floats, uint32_t frame)
{
    KeyCache *found = NULL, *oldest = NULL;

    AcquireSRWLockExclusive(&g_lock);
    for (int i = 0; i < NUM_SLOTS && !found; i++)
    {
        KeyCache *s = &g_slots[i];
        if (s->ctl == ctl && s->clip == ctl->clip && s->num_floats == num_floats)
            found = s;
        else if (frame - s->last_frame > 2 && (!oldest || s->last_frame < oldest->last_frame))
            oldest = s;
    }
    if (!found && oldest)
    {
        found = oldest;
        found->ctl = ctl;
        found->clip = ctl->clip;
        found->num_floats = num_floats;
        found->step = INT32_MIN;
    }
    if (found)
        found->last_frame = frame;
    ReleaseSRWLockExclusive(&g_lock);

    if (found && found->mem_floats < num_floats)
    {
        if (found->mem)
            HeapFree(GetProcessHeap(), 0, found->mem);
        found->mem = (float *)HeapAlloc(GetProcessHeap(), 0, num_floats * NUM_KEYS * sizeof(float));
        found->mem_floats = found->mem ? num_floats : 0;
        found->step = INT32_MIN;
    }
    return found && found->mem ? found : NULL;
}

static void evaluate_at(const AnimController *ctl, const AnimPose *pose, void *arg, float time, float *out)
{
    AnimController c = *ctl;
    AnimPose p = *pose;
    c.time = time;
    p.values = out;
    g_orig_evaluate(&c, &p, arg);
}

/* Bring the cached keys to `step`. Playback moves one step at a time, which costs one evaluation. */
static void load_keys(KeyCache *s, const AnimController *ctl, const AnimPose *pose, void *arg, int32_t step)
{
    int first = 0;
    if (s->step == step)
        return;
    if (s->step != INT32_MIN && step == s->step + 1)
    {
        float *k = s->keys[0];
        memmove(&s->keys[0], &s->keys[1], (NUM_KEYS - 1) * sizeof(s->keys[0]));
        s->keys[NUM_KEYS - 1] = k;
        first = NUM_KEYS - 1;
    }
    else
    {
        for (int i = 0; i < NUM_KEYS; i++)
            s->keys[i] = s->mem + (size_t)i * s->num_floats;
    }
    for (int i = first; i < NUM_KEYS; i++) /* the game clamps times outside the clip */
        evaluate_at(ctl, pose, arg, (float)(step - 1 + i) * KEY_TICKS, s->keys[i]);
    s->step = step;
}

static float distance(const float *a, const float *b, uint32_t n)
{
    float sum = 0.0f;
    for (uint32_t i = 0; i < n; i++)
        sum += (a[i] - b[i]) * (a[i] - b[i]);
    return sqrtf(sum);
}

/* Is the step from k[1] to k[2] a jump, given the keys before and after it? */
static bool is_jump(float *const *k, uint32_t offset, uint32_t n)
{
    float d = distance(k[1] + offset, k[2] + offset, n);
    return d > JUMP_MIN &&
           d > JUMP_RATIO * distance(k[0] + offset, k[1] + offset, n) &&
           d > JUMP_RATIO * distance(k[2] + offset, k[3] + offset, n);
}

/* If the camera is inside a step with a cut, how far into it (in ticks); otherwise 0 */
static float ticks_past_cut_key(uint32_t frame)
{
    float past = 0.0f;
    AcquireSRWLockShared(&g_lock);
    if (frame - g_camera_frame <= 1)
    {
        /* Clips are evaluated in any order, so the camera's clock may still be last frame's */
        float t = g_camera_time;
        if (g_camera_frame != frame)
            t += g_camera_speed * fps_frame_ticks();
        int32_t step = (int32_t)floorf(t / KEY_TICKS);
        if (step >= 0 && (step == g_cut_step[0] || step == g_cut_step[1]))
            past = t - (float)step * KEY_TICKS;
    }
    ReleaseSRWLockShared(&g_lock);
    return past;
}

static void __attribute__((thiscall)) hook_evaluate(AnimController *ctl, AnimPose *pose, void *arg)
{
    if (!fps_is_in_cutscene() || !ctl->clip || !pose->num_tracks || !pose->values ||
        !(ctl->time >= 0.0f && ctl->time < 1e6f))
    {
        g_orig_evaluate(ctl, pose, arg);
        return;
    }

    const uint32_t *tracks = pose_tracks(ctl, pose);
    uint32_t num_floats = 0;
    for (uint32_t i = 0; i < pose->num_tracks; i++)
        num_floats += tracks[2 * i] & 0xF;

    uint32_t frame = fps_frame_number();
    KeyCache *s = num_floats ? get_slot(ctl, num_floats, frame) : NULL;
    if (!s)
    {
        g_orig_evaluate(ctl, pose, arg);
        return;
    }

    int32_t step = (int32_t)floorf(ctl->time / KEY_TICKS);
    load_keys(s, ctl, pose, arg, step);

    AcquireSRWLockExclusive(&g_lock);
    if (g_camera_pos >= pose->values && g_camera_pos + 3 <= pose->values + num_floats &&
        g_camera_rot >= pose->values && g_camera_rot + 4 <= pose->values + num_floats)
    {
        uint32_t pos = (uint32_t)(g_camera_pos - pose->values), rot = (uint32_t)(g_camera_rot - pose->values);
        g_camera_time  = ctl->time;
        g_camera_speed = ctl->speed;
        g_camera_frame = frame;
        for (int i = 0; i < 2; i++)
            g_cut_step[i] = is_jump(&s->keys[i], pos, 3) || is_jump(&s->keys[i], rot, 4) ? step + i : -1;
    }
    ReleaseSRWLockExclusive(&g_lock);

    float past = ticks_past_cut_key(frame);
    if (past > 0.0f)
    {
        evaluate_at(ctl, pose, arg, fmaxf(ctl->time - past * ctl->speed, 0.0f), pose->values);
        return;
    }

    g_orig_evaluate(ctl, pose, arg);

    for (uint32_t i = 0, offset = 0; i < pose->num_tracks; i++)
    {
        uint32_t n = tracks[2 * i] & 0xF;
        if (n && is_jump(s->keys, offset, n))
            memcpy(pose->values + offset, s->keys[1] + offset, n * sizeof(float));
        offset += n;
    }
}

bool cutscene_anim_init(void)
{
    static const uint8_t evaluate_sig[6] = { 0x55, 0x8B, 0xEC, 0x8B, 0x51, 0x14 };
    static const uint8_t camera_sig[6]   = { 0x55, 0x8B, 0xEC, 0x83, 0xE4, 0xF0 };
    uint8_t *evaluate = (uint8_t *)mem_rebase(0x0098a9f0u);
    uint8_t *camera   = (uint8_t *)mem_rebase(0x00568c60u);

    if (memcmp(evaluate, evaluate_sig, sizeof(evaluate_sig)) != 0 ||
        memcmp(camera, camera_sig, sizeof(camera_sig)) != 0)
    {
        tz_log("cutscene: WARNING - animation code mismatch, camera cuts will smear above 30 FPS");
        return false;
    }
    g_orig_update_camera = (PFN_UpdateCamera)(uintptr_t)mem_hook_trampoline(
        camera, sizeof(camera_sig), (void *)(uintptr_t)hook_update_camera);
    g_orig_evaluate = (PFN_Evaluate)(uintptr_t)mem_hook_trampoline(
        evaluate, sizeof(evaluate_sig), (void *)(uintptr_t)hook_evaluate);
    tz_log("cutscene: camera cuts are held at their keys (0x0098A9F0, 0x00568C60)");
    return g_orig_update_camera && g_orig_evaluate;
}
