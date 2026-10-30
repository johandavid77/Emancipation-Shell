/* Dynamic palette: sample the wallpaper and build a Material-ish color scheme.
 * Inspired by how Noctalia and DankMaterialShell tint the whole UI from the
 * current wallpaper. The result keeps the same roles the rest of the shell
 * already consumes, so no widget needs to know about this module. */
#include "theme/palette.h"

#include "third_party/stb/stb_image.h"
#include "util/log.h"

#include <math.h>
#include <string.h>

#define PAL_BUCKETS 24
#define PAL_MAX_SAMPLES 140000

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static void rgb_to_hsl(float r, float g, float b, float *h, float *s, float *l)
{
    float mx = fmaxf(r, fmaxf(g, b));
    float mn = fminf(r, fminf(g, b));
    float d = mx - mn;
    *l = (mx + mn) * 0.5f;
    if (d < 1e-6f) {
        *h = 0.0f;
        *s = 0.0f;
        return;
    }
    *s = *l > 0.5f ? d / (2.0f - mx - mn) : d / (mx + mn);
    if (mx == r)
        *h = (g - b) / d + (g < b ? 6.0f : 0.0f);
    else if (mx == g)
        *h = (b - r) / d + 2.0f;
    else
        *h = (r - g) / d + 4.0f;
    *h /= 6.0f;
}

static float hue_channel(float p, float q, float t)
{
    if (t < 0.0f) t += 1.0f;
    if (t > 1.0f) t -= 1.0f;
    if (t < 1.0f / 6.0f) return p + (q - p) * 6.0f * t;
    if (t < 0.5f) return q;
    if (t < 2.0f / 3.0f) return p + (q - p) * (2.0f / 3.0f - t) * 6.0f;
    return p;
}

static void hsl_to_rgb(float h, float s, float l, float *r, float *g, float *b)
{
    h = h - floorf(h);
    s = clampf(s, 0.0f, 1.0f);
    l = clampf(l, 0.0f, 1.0f);
    if (s < 1e-6f) {
        *r = *g = *b = l;
        return;
    }
    float q = l < 0.5f ? l * (1.0f + s) : l + s - l * s;
    float p = 2.0f * l - q;
    *r = hue_channel(p, q, h + 1.0f / 3.0f);
    *g = hue_channel(p, q, h);
    *b = hue_channel(p, q, h - 1.0f / 3.0f);
}

static void set_hsl(struct color_rgba *c, float h, float s, float l)
{
    float r, g, b;
    hsl_to_rgb(h, s, l, &r, &g, &b);
    c->r = r;
    c->g = g;
    c->b = b;
    c->a = 1.0f;
}

static float hue_dist(float a, float b)
{
    float d = fabsf(a - b);
    return d > 0.5f ? 1.0f - d : d;
}

bool palette_apply_wallpaper(struct theme_config *th, const char *path, bool dark, bool night)
{
    if (!th || !path || !path[0]) return false;

    int iw = 0, ih = 0, n = 0;
    unsigned char *px = stbi_load(path, &iw, &ih, &n, 4);
    if (!px || iw <= 0 || ih <= 0) {
        if (px) stbi_image_free(px);
        return false;
    }

    int stride = 1;
    while ((double)(iw / stride) * (double)(ih / stride) > PAL_MAX_SAMPLES) stride++;

    float bucket_w[PAL_BUCKETS] = { 0 };
    float bucket_r[PAL_BUCKETS] = { 0 };
    float bucket_g[PAL_BUCKETS] = { 0 };
    float bucket_b[PAL_BUCKETS] = { 0 };
    float avg_r = 0, avg_g = 0, avg_b = 0;
    long samples = 0;

    for (int y = 0; y < ih; y += stride) {
        const unsigned char *row = px + (size_t)y * iw * 4;
        for (int x = 0; x < iw; x += stride) {
            const unsigned char *p = row + (size_t)x * 4;
            if (p[3] < 128) continue;
            float r = p[0] / 255.0f, g = p[1] / 255.0f, b = p[2] / 255.0f;
            avg_r += r; avg_g += g; avg_b += b;
            samples++;

            float h, s, l;
            rgb_to_hsl(r, g, b, &h, &s, &l);
            if (l < 0.10f || l > 0.96f || s < 0.14f) continue;
            int k = (int)(h * PAL_BUCKETS);
            if (k >= PAL_BUCKETS) k = PAL_BUCKETS - 1;
            float w = s * (0.35f + 0.65f * l);
            bucket_w[k] += w;
            bucket_r[k] += r * w;
            bucket_g[k] += g * w;
            bucket_b[k] += b * w;
        }
    }
    stbi_image_free(px);
    if (samples == 0) return false;

    avg_r /= (float)samples;
    avg_g /= (float)samples;
    avg_b /= (float)samples;

    float avg_h, avg_s, avg_l;
    rgb_to_hsl(avg_r, avg_g, avg_b, &avg_h, &avg_s, &avg_l);

    /* Most present vivid hue becomes the accent. */
    int best = -1, second = -1;
    for (int i = 0; i < PAL_BUCKETS; i++) {
        if (bucket_w[i] <= 0) continue;
        if (best < 0 || bucket_w[i] > bucket_w[best]) best = i;
    }
    float acc_h = avg_h, acc_s = avg_s;
    if (best >= 0) {
        acc_h = (best + 0.5f) / (float)PAL_BUCKETS;
        acc_s = bucket_w[best] > 0
                    ? (bucket_r[best] + bucket_g[best] + bucket_b[best]) / bucket_w[best] / 3.0f
                    : 0.0f;
        /* Use the real saturation of the bucket's mean color. */
        float hh, ss, ll;
        rgb_to_hsl(bucket_r[best] / bucket_w[best], bucket_g[best] / bucket_w[best],
                   bucket_b[best] / bucket_w[best], &hh, &ss, &ll);
        acc_h = hh;
        acc_s = ss;
        for (int i = 0; i < PAL_BUCKETS; i++) {
            if (i == best || bucket_w[i] <= 0) continue;
            float hh2 = (i + 0.5f) / (float)PAL_BUCKETS;
            if (hue_dist(hh2, acc_h) < 0.11f) continue; /* too close */
            if (second < 0 || bucket_w[i] > bucket_w[second]) second = i;
        }
    } else {
        /* Monochrome wallpaper: keep a calm neutral accent with a blue hint. */
        acc_h = avg_s < 0.08f ? 0.61f : avg_h;
        acc_s = fmaxf(avg_s, 0.18f);
    }
    if (acc_s < 0.16f) acc_s = 0.16f;

    float sec_h = (second >= 0) ? (second + 0.5f) / (float)PAL_BUCKETS : acc_h + 0.12f;
    float sec_s = 0.42f;

    /* Surfaces are tinted with the wallpaper's average hue but stay close to
     * neutral so text keeps its contrast. Panels match the bar. */
    float base_h = (avg_s < 0.06f) ? acc_h : avg_h;
    float tint = clampf(avg_s, 0.10f, 0.34f);

    if (dark) {
        set_hsl(&th->background, base_h, tint * 0.75f, 0.065f);
        set_hsl(&th->panel_background, base_h, tint * 0.40f, 0.105f);
        set_hsl(&th->surface_variant, base_h, tint * 0.65f, 0.165f);
        set_hsl(&th->on_surface_variant, base_h, tint * 0.55f, 0.66f);
        set_hsl(&th->foreground, base_h, 0.06f, 0.95f);
        set_hsl(&th->primary, acc_h, clampf(acc_s, 0.45f, 0.92f), 0.62f + 0.16f * acc_s);
        set_hsl(&th->on_primary, acc_h, 0.55f, 0.12f);
        set_hsl(&th->secondary, sec_h, sec_s, 0.62f);
        set_hsl(&th->on_secondary, sec_h, 0.45f, 0.12f);
        set_hsl(&th->error, 0.985f, 0.82f, 0.62f);
        set_hsl(&th->on_error, 0.985f, 0.55f, 0.12f);
    } else {
        set_hsl(&th->background, base_h, tint * 0.65f, 0.972f);
        set_hsl(&th->panel_background, base_h, tint * 0.35f, 0.945f);
        set_hsl(&th->surface_variant, base_h, tint * 0.60f, 0.885f);
        set_hsl(&th->on_surface_variant, base_h, tint * 0.55f, 0.34f);
        set_hsl(&th->foreground, base_h, 0.14f, 0.12f);
        set_hsl(&th->primary, acc_h, clampf(acc_s, 0.55f, 0.95f), 0.40f + 0.08f * acc_s);
        set_hsl(&th->on_primary, acc_h, 0.30f, 0.98f);
        set_hsl(&th->secondary, sec_h, sec_s, 0.44f);
        set_hsl(&th->on_secondary, sec_h, 0.30f, 0.98f);
        set_hsl(&th->error, 0.985f, 0.78f, 0.44f);
        set_hsl(&th->on_error, 0.985f, 0.35f, 0.98f);
    }

    th->dark = dark;
    th->night = night;
    if (night) theme_apply_night(th);
    log_info("palette from wallpaper: hue=%.2f sat=%.2f accent=%.2f secondary=%.2f",
             (double)base_h, (double)tint, (double)acc_h, (double)sec_h);
    return true;
}
