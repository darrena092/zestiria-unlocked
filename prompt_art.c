/*
 * Zestiria Unlocked - pictures made in memory (see prompt_art.h)
 */
#include "prompt_art.h"
#include "embedded_art.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) (int)(sizeof(a) / sizeof((a)[0]))

static bool art_alloc(ArtImage *im, int w, int h)
{
    im->w = w;
    im->h = h;
    im->rgba = (uint8_t *)calloc((size_t)w * (size_t)h, 4);
    return im->rgba != NULL;
}

void art_free(ArtImage *im)
{
    free(im->rgba);
    memset(im, 0, sizeof(*im));
}

static uint8_t *pixel(const ArtImage *im, int x, int y)
{
    return im->rgba + ((size_t)y * (size_t)im->w + (size_t)x) * 4;
}

static uint32_t get32(const uint8_t *p)
{
    return p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24;
}

static void put32(uint8_t *p, uint32_t v)
{
    for (int i = 0; i < 4; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* --- DDS --- */

static void decode_dxt5_block(const uint8_t *b, uint8_t out[16][4])
{
    uint8_t alpha[8] = { b[0], b[1] };
    for (int i = 0; i < 6; i++)
    {
        if (b[0] > b[1])
            alpha[2 + i] = (uint8_t)(((6 - i) * b[0] + (1 + i) * b[1]) / 7);
        else
            alpha[2 + i] = i < 4 ? (uint8_t)(((4 - i) * b[0] + (1 + i) * b[1]) / 5) : i == 4 ? 0 : 255;
    }

    uint8_t colour[4][3];
    for (int c = 0; c < 2; c++)
    {
        int v = b[8 + 2 * c] | b[9 + 2 * c] << 8;
        int r = v >> 11, g = v >> 5 & 63, bl = v & 31;
        colour[c][0] = (uint8_t)(r << 3 | r >> 2);
        colour[c][1] = (uint8_t)(g << 2 | g >> 4);
        colour[c][2] = (uint8_t)(bl << 3 | bl >> 2);
    }
    for (int k = 0; k < 3; k++)
    {
        colour[2][k] = (uint8_t)((2 * colour[0][k] + colour[1][k]) / 3);
        colour[3][k] = (uint8_t)((colour[0][k] + 2 * colour[1][k]) / 3);
    }

    uint64_t abits = 0;
    for (int i = 0; i < 6; i++)
        abits |= (uint64_t)b[2 + i] << (8 * i);
    uint32_t cbits = get32(b + 12);
    for (int i = 0; i < 16; i++)
    {
        memcpy(out[i], colour[cbits >> (2 * i) & 3], 3);
        out[i][3] = alpha[abits >> (3 * i) & 7];
    }
}

bool art_decode_dds(const void *file, size_t size, ArtImage *out)
{
    const uint8_t *f = (const uint8_t *)file;
    memset(out, 0, sizeof(*out));
    if (size < 128 || memcmp(f, "DDS ", 4) != 0 || memcmp(f + 84, "DXT5", 4) != 0)
        return false;
    uint32_t h = get32(f + 12), w = get32(f + 16);
    if (!w || !h || w > 4096 || h > 4096 || (w | h) & 3 || (size_t)w * h > size - 128 || !art_alloc(out, (int)w, (int)h))
        return false;

    const uint8_t *block = f + 128;
    for (int y = 0; y < out->h; y += 4)
        for (int x = 0; x < out->w; x += 4, block += 16)
        {
            uint8_t px[16][4];
            decode_dxt5_block(block, px);
            for (int row = 0; row < 4; row++)
                memcpy(pixel(out, x, y + row), px[4 * row], 16);
        }
    return true;
}

void *art_encode_dds(const ArtImage *im, size_t *out_size)
{
    size_t pixels = (size_t)im->w * (size_t)im->h;
    uint8_t *f = (uint8_t *)calloc(1, 128 + pixels * 4);
    if (!f)
        return NULL;
    memcpy(f, "DDS ", 4);
    put32(f + 4, 124);
    put32(f + 8, 0x100F); /* caps, height, width, pitch, pixel format */
    put32(f + 12, (uint32_t)im->h);
    put32(f + 16, (uint32_t)im->w);
    put32(f + 20, (uint32_t)im->w * 4);
    put32(f + 76, 32);
    put32(f + 80, 0x41); /* RGB with alpha */
    put32(f + 88, 32);
    put32(f + 92, 0x00FF0000u);
    put32(f + 96, 0x0000FF00u);
    put32(f + 100, 0x000000FFu);
    put32(f + 104, 0xFF000000u);
    put32(f + 108, 0x1000);
    for (size_t i = 0; i < pixels; i++)
    {
        const uint8_t *s = im->rgba + 4 * i;
        uint8_t *d = f + 128 + 4 * i;
        d[0] = s[2];
        d[1] = s[1];
        d[2] = s[0];
        d[3] = s[3];
    }
    *out_size = 128 + pixels * 4;
    return f;
}

/* --- Drawing --- */

static uint8_t to_byte(float v)
{
    return v <= 0.0f ? 0 : v >= 255.0f ? 255 : (uint8_t)(v + 0.5f);
}

static float lanczos3(float x)
{
    if (x == 0.0f)
        return 1.0f;
    if (x <= -3.0f || x >= 3.0f)
        return 0.0f;
    float p = 3.14159265f * x;
    return 3.0f * sinf(p) * sinf(p / 3.0f) / (p * p);
}

/* One direction of a resize: `lines` lines of in_n premultiplied pixels become out_n pixels each. Rounds
 * like Pillow, so the result can be checked against tools/make_ps_glyphs.py --png. */
static void resize_pass(const float *in, int in_n, int in_step, int in_line, float *out, int out_n, int out_step,
                        int out_line, int lines)
{
    float scale = (float)in_n / (float)out_n, filter = scale > 1.0f ? scale : 1.0f, support = 3.0f * filter;
    for (int o = 0; o < out_n; o++)
    {
        float centre = ((float)o + 0.5f) * scale;
        int from = (int)(centre - support + 0.5f), to = (int)(centre + support + 0.5f);
        if (centre - support + 0.5f < 0.0f) from = 0;
        if (to > in_n) to = in_n;
        for (int l = 0; l < lines; l++)
        {
            float sum[4] = { 0 }, total = 0.0f;
            for (int i = from; i < to; i++)
            {
                float w = lanczos3(((float)i + 0.5f - centre) / filter);
                const float *p = in + 4 * (l * in_line + i * in_step);
                total += w;
                for (int k = 0; k < 4; k++)
                    sum[k] += w * p[k];
            }
            for (int k = 0; k < 4; k++)
                out[4 * (l * out_line + o * out_step) + k] = to_byte(sum[k] / total);
        }
    }
}

/* Scale part of an image to a w x h image */
static bool resized(const ArtImage *src, ArtRect r, int w, int h, ArtImage *out)
{
    float *a = (float *)malloc((size_t)r.w * (size_t)r.h * 4 * sizeof(float));
    float *b = (float *)malloc((size_t)w * (size_t)r.h * 4 * sizeof(float));
    float *c = (float *)malloc((size_t)w * (size_t)h * 4 * sizeof(float));
    bool ok = a && b && c && art_alloc(out, w, h);
    if (ok)
    {
        for (int y = 0; y < r.h; y++)
            for (int x = 0; x < r.w; x++)
            {
                const uint8_t *p = pixel(src, r.x + x, r.y + y);
                float *q = a + 4 * (y * r.w + x);
                for (int k = 0; k < 3; k++)
                    q[k] = to_byte((float)p[k] * (float)p[3] / 255.0f);
                q[3] = p[3];
            }
        resize_pass(a, r.w, 1, r.w, b, w, 1, w, r.h);
        resize_pass(b, r.h, w, 1, c, h, w, 1, w);
        for (int i = 0; i < w * h; i++)
        {
            float alpha = c[4 * i + 3];
            uint8_t *q = out->rgba + 4 * i;
            q[3] = to_byte(alpha);
            for (int k = 0; k < 3 && q[3]; k++)
                q[k] = to_byte(c[4 * i + k] * 255.0f / alpha);
        }
    }
    free(a);
    free(b);
    free(c);
    return ok;
}

static void put_over(uint8_t *dst, const uint8_t src[4])
{
    float sa = (float)src[3] / 255.0f, da = (float)dst[3] / 255.0f, a = sa + da * (1.0f - sa);
    if (a <= 0.0f)
        return;
    for (int k = 0; k < 3; k++)
        dst[k] = to_byte(((float)src[k] * sa + (float)dst[k] * da * (1.0f - sa)) / a);
    dst[3] = to_byte(a * 255.0f);
}

static void paste(ArtImage *dst, int x, int y, const ArtImage *src, bool blend)
{
    for (int row = 0; row < src->h; row++)
        for (int col = 0; col < src->w; col++)
        {
            if (blend)
                put_over(pixel(dst, x + col, y + row), pixel(src, col, row));
            else
                memcpy(pixel(dst, x + col, y + row), pixel(src, col, row), 4);
        }
}

static void paste_rle(ArtImage *dst, ArtRect r, const uint8_t *rle, bool blend)
{
    int run = 0;
    for (int i = 0; i < r.w * r.h; i++)
    {
        if (!run)
            run = *rle;
        uint8_t *p = pixel(dst, r.x + i % r.w, r.y + i / r.w);
        if (blend)
            put_over(p, rle + 1);
        else
            memcpy(p, rle + 1, 4);
        if (--run == 0)
            rle += 5;
    }
}

/* --- Pictures --- */

bool art_make_prompt_atlas(const ArtImage *xbox, const ArtImage *ps, ArtImage *out)
{
    static const ArtRect create = ART_CREATE_CELL, options = ART_OPTIONS_CELL;
    memset(out, 0, sizeof(*out));
    if (xbox->w != 512 || xbox->h != 240 || ps->w != 1024 || ps->h != 512 || !art_alloc(out, xbox->w, xbox->h))
        return false;
    memcpy(out->rgba, xbox->rgba, (size_t)out->w * (size_t)out->h * 4);

    bool ok = true;
    for (int i = 0; i < COUNT(art_copied_cells) && ok; i++)
    {
        const ArtCopy *c = &art_copied_cells[i];
        ArtImage cell = { 0 };
        ok = resized(ps, c->src, c->dst.w, c->dst.h, &cell);
        if (ok)
            paste(out, c->dst.x, c->dst.y, &cell, false);
        art_free(&cell);
    }
    for (int i = 0; i < COUNT(art_trigger_cells) && ok; i++)
    {
        const ArtCopy *c = &art_trigger_cells[i];
        const int s = ART_TRIGGER_SCALE;
        ArtImage plate = { 0 }, text = { 0 }, cell = { 0 };
        ArtRect whole = { 0, 0, c->dst.w * s, c->dst.h * s };
        ok = art_alloc(&plate, whole.w, whole.h) &&
             resized(ps, c->src, (c->dst.w - 5) * s, ART_TRIGGER_TEXT_H * s, &text);
        if (ok)
        {
            paste_rle(&plate, whole, art_trigger_plate, false);
            paste(&plate, 5 * s / 2, (whole.h - text.h) / 2, &text, true);
            ok = resized(&plate, whole, c->dst.w, c->dst.h, &cell);
        }
        if (ok)
            paste(out, c->dst.x, c->dst.y, &cell, false);
        art_free(&plate);
        art_free(&text);
        art_free(&cell);
    }
    if (!ok)
    {
        art_free(out);
        return false;
    }
    paste_rle(out, create, art_create, false);
    paste_rle(out, options, art_options, false);
    return true;
}

bool art_make_diagram(ArtImage *im)
{
    static const ArtRect ring = ART_GUIDE_RING;
    if (im->w != 2560 || im->h != 1440)
        return false;
    for (int i = 0; i < COUNT(art_diagram_patches); i++)
        paste_rle(im, art_diagram_patches[i].dst, art_diagram_patches[i].rle, true);

    /* The green guide button becomes a neutral one */
    for (int y = 0; y < ring.h; y++)
        for (int x = 0; x < ring.w; x++)
        {
            uint8_t *p = pixel(im, ring.x + x, ring.y + y);
            uint8_t grey = (uint8_t)((p[0] * 19595u + p[1] * 38470u + p[2] * 7471u + 0x8000u) >> 16);
            p[0] = p[1] = p[2] = grey;
        }
    return true;
}

static void box_blur(float *v, int w, int h, int radius, float *line)
{
    for (int pass = 0; pass < 2; pass++)
    {
        int n = pass ? h : w, step = pass ? w : 1, lines = pass ? w : h, next = pass ? 1 : w;
        for (int l = 0; l < lines; l++)
        {
            float *p = v + l * next, sum = 0.0f;
            for (int i = 0; i < n; i++)
                line[i] = p[i * step];
            for (int i = 0; i < radius && i < n; i++)
                sum += line[i];
            for (int i = 0; i < n; i++)
            {
                if (i + radius < n) sum += line[i + radius];
                if (i - radius - 1 >= 0) sum -= line[i - radius - 1];
                p[i * step] = sum / (float)(2 * radius + 1);
            }
        }
    }
}

bool art_make_title_label(bool highlighted, ArtImage *out)
{
    enum { W = 1280, H = 80 };
    const int left = (W - ART_TITLE_LABEL_W) / 2, top = ART_TITLE_LABEL_TOP;
    float *text = (float *)calloc(W * H, sizeof(float));
    float *glow = (float *)calloc(W * H, sizeof(float));
    float line[W];
    memset(out, 0, sizeof(*out));
    bool ok = text && glow && art_alloc(out, W, H);
    if (ok)
    {
        const uint8_t *rle = art_title_label;
        for (int i = 0, run = 0; i < ART_TITLE_LABEL_W * ART_TITLE_LABEL_H; i++)
        {
            if (!run)
                run = rle[0];
            text[(top + i / ART_TITLE_LABEL_W) * W + left + i % ART_TITLE_LABEL_W] = (float)rle[1] / 255.0f;
            if (--run == 0)
                rle += 2;
        }
        memcpy(glow, text, W * H * sizeof(float));
        for (int i = 0; i < 3; i++)
            box_blur(glow, W, H, 2, line);

        for (int y = 0; y < H; y++)
            for (int x = 0; x < W; x++)
            {
                uint8_t *p = pixel(out, x, y);
                if (highlighted)
                {
                    /* An orange bar, brightest left of the middle, fading to nothing before the edges */
                    float dx = ((float)x - 560.0f) / (x < 560 ? 130.0f : 230.0f), dy = ((float)y - 40.0f) / 13.0f;
                    uint8_t bar[4] = { 255, 167, 0, to_byte(230.0f * expf(-0.5f * (dx * dx + dy * dy)) - 2.0f) };
                    put_over(p, bar);
                }
                float g = glow[y * W + x] * 1.9f;
                uint8_t blue[4] = { 24, 91, 203, to_byte(g > 1.0f ? 255.0f : 255.0f * g) };
                uint8_t white[4] = { 255, 255, 255, to_byte(255.0f * text[y * W + x]) };
                put_over(p, blue);
                put_over(p, white);
            }
    }
    free(text);
    free(glow);
    return ok;
}
