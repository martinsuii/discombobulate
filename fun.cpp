// fun.cpp — decode an image or video, bend it into a psychedelic mess, encode it back.
//
// Side effects of reading this file may include vertigo, mild nausea, and a
// sudden distrust of the letter "w". The code has been spinning since line 1.
//
// Built-in support: GIF (including animations), uncompressed BMP, and — when
// built with libpng/libjpeg/libwebp — PNG, JPEG and WebP.
//
// Everything else (video containers, TIFF, AVIF, HEIC, PPM, TGA, ...) and
// animated formats other than GIF go through ffmpeg/ffprobe, found on PATH or
// via DISCO_FFMPEG / DISCO_FFPROBE. ffmpeg is a runtime dependency, not a
// build dependency: the tool still builds and handles GIF/BMP without it.

#include "fun.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if !defined(_WIN32)
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

#if defined(DISCO_HAS_IMG)
#include <jpeglib.h>
#include <png.h>
#include <setjmp.h>
#if defined(DISCO_HAS_WEBP)
#include <webp/decode.h>
#include <webp/encode.h>
#endif
#endif

namespace fs = std::filesystem;

namespace {

using Bytes = std::vector<uint8_t>;
constexpr double kPi = 3.14159265358979323846;

struct Pixmap {
    unsigned w = 0, h = 0;
    std::vector<uint8_t> px; // RGBA8
};

// ------------------------------------------------------------------ helpers

inline double rnd(std::mt19937_64 &rng, double lo, double hi) {
    return lo + (hi - lo) * (double)(rng() >> 11) / 9007199254740992.0;
}
inline int rndi(std::mt19937_64 &rng, int lo, int hi) {
    if (hi <= lo) return lo;
    return lo + (int)(rng() % (uint64_t)(hi - lo + 1));
}

inline uint8_t c8(double v) {
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)(v + 0.5);
}

// Bilinear sampling: the first place the code starts seeing double.
static void sample(const Pixmap &s, double x, double y, uint8_t out[4]) {
    double fx = std::floor(x), fy = std::floor(y);
    int x0 = (int)fx, y0 = (int)fy;
    double ax = x - fx, ay = y - fy;
    for (int c = 0; c < 4; ++c) {
        auto at = [&](int px, int py) -> double {
            px = std::clamp(px, 0, (int)s.w - 1);
            py = std::clamp(py, 0, (int)s.h - 1);
            return s.px[((size_t)py * s.w + px) * 4 + c];
        };
        double v = at(x0, y0) * (1 - ax) * (1 - ay) + at(x0 + 1, y0) * ax * (1 - ay) +
                   at(x0, y0 + 1) * (1 - ax) * ay + at(x0 + 1, y0 + 1) * ax * ay;
        out[c] = c8(v);
    }
}

static void rgb2hsv(double r, double g, double b, double &h, double &s, double &v) {
    double mx = std::max({r, g, b}), mn = std::min({r, g, b});
    v = mx / 255.0; // rgb2hsv gives 0..1, hsv2rgb turns that back into 0..255
    double d = mx - mn;
    s = mx <= 0 ? 0 : d / mx;
    if (d <= 0) { h = 0; return; }
    if (mx == r) h = std::fmod((g - b) / d, 6.0);
    else if (mx == g) h = (b - r) / d + 2;
    else h = (r - g) / d + 4;
    h *= 60;
    if (h < 0) h += 360;
}

static void hsv2rgb(double h, double s, double v, double &r, double &g, double &b) {
    h = std::fmod(h, 360.0);
    if (h < 0) h += 360;
    double c = v * s;
    double x = c * (1 - std::fabs(std::fmod(h / 60.0, 2.0) - 1));
    double m = v - c;
    double rr = 0, gg = 0, bb = 0;
    if (h < 60) { rr = c; gg = x; }
    else if (h < 120) { rr = x; gg = c; }
    else if (h < 180) { gg = c; bb = x; }
    else if (h < 240) { gg = x; bb = c; }
    else if (h < 300) { rr = x; bb = c; }
    else { rr = c; bb = x; }
    r = (rr + m) * 255.0;
    g = (gg + m) * 255.0;
    b = (bb + m) * 255.0;
}

// ------------------------------------------------------------- warp effects

// Swirl: rotate pixels around a point, more the closer they are.
// Pixels go round and round; nobody asks where they came from.
// By the time this loop finishes, even the loop counter needs to sit down.
static void fx_swirl(Pixmap &p, std::mt19937_64 &rng, double strength) {
    Pixmap src = p;
    double cx = rnd(rng, 0.25, 0.75) * p.w;
    double cy = rnd(rng, 0.25, 0.75) * p.h;
    double radius = std::max(p.w, p.h) * rnd(rng, 0.35, 0.9);
    double twist = rnd(rng, 1.8, 5.0) * strength * (rng() % 2 ? 1 : -1);

    for (unsigned y = 0; y < p.h; ++y) {
        for (unsigned x = 0; x < p.w; ++x) {
            double dx = x - cx, dy = y - cy;
            double r = std::sqrt(dx * dx + dy * dy);
            double f = std::max(0.0, 1.0 - r / radius);
            double a = twist * f * f;
            double ca = std::cos(a), sa = std::sin(a);
            double sx = cx + dx * ca - dy * sa;
            double sy = cy + dx * sa + dy * ca;
            uint8_t o[4];
            sample(src, sx, sy, o);
            std::memcpy(&p.px[((size_t)y * p.w + x) * 4], o, 4);
        }
    }
}

// Wave after wave. The code is swaying gently; hold onto your monitor.
static void fx_ripple(Pixmap &p, std::mt19937_64 &rng, double strength) {
    Pixmap src = p;
    double amp = rnd(rng, 4, 26) * strength;
    double fx = rnd(rng, 0.006, 0.05);
    double fy = rnd(rng, 0.006, 0.05);
    double ph = rnd(rng, 0, 6.28);
    double ph2 = rnd(rng, 0, 6.28);

    for (unsigned y = 0; y < p.h; ++y) {
        for (unsigned x = 0; x < p.w; ++x) {
            double sx = x + amp * std::sin(y * fy + ph);
            double sy = y + amp * std::sin(x * fx + ph2);
            uint8_t o[4];
            sample(src, sx, sy, o);
            std::memcpy(&p.px[((size_t)y * p.w + x) * 4], o, 4);
        }
    }
}

// Everything looks bigger through the middle, including the bugs.
static void fx_fisheye(Pixmap &p, std::mt19937_64 &rng, double strength) {
    Pixmap src = p;
    double cx = p.w * 0.5, cy = p.h * 0.5;
    double norm = 0.5 * std::sqrt((double)p.w * p.w + (double)p.h * p.h);
    double k = rnd(rng, 0.25, 0.8) * strength;
    if (rng() % 3 == 0) k = -k;

    for (unsigned y = 0; y < p.h; ++y) {
        for (unsigned x = 0; x < p.w; ++x) {
            double dx = (x - cx) / norm, dy = (y - cy) / norm;
            double r = std::sqrt(dx * dx + dy * dy);
            double f = 1.0 + k * r * r;
            double sx = cx + dx * f * norm;
            double sy = cy + dy * f * norm;
            uint8_t o[4];
            sample(src, sx, sy, o);
            std::memcpy(&p.px[((size_t)y * p.w + x) * 4], o, 4);
        }
    }
}

// Kaleidoscope: fold coordinates into a wedge and mirror it around.
// Symmetry: because one corrupted image is never enough.
// The code stares into this function and sees itself repeated forever.
static void fx_kaleidoscope(Pixmap &p, std::mt19937_64 &rng, double) {
    Pixmap src = p;
    double cx = p.w * 0.5, cy = p.h * 0.5;
    int wedges = rndi(rng, 3, 8);
    double step = 2.0 * kPi / wedges;

    for (unsigned y = 0; y < p.h; ++y) {
        for (unsigned x = 0; x < p.w; ++x) {
            double dx = x - cx, dy = y - cy;
            double r = std::sqrt(dx * dx + dy * dy);
            double a = std::atan2(dy, dx);
            double seg = std::floor(a / step);
            a = a - seg * step;
            if ((long long)seg & 1) a = step - a;
            double sx = cx + r * std::cos(a);
            double sy = cy + r * std::sin(a);
            uint8_t o[4];
            sample(src, sx, sy, o);
            std::memcpy(&p.px[((size_t)y * p.w + x) * 4], o, 4);
        }
    }
}

// Double vision: blend the image with a shifted copy of itself.
// Wait, didn't we just read this comment?
static void fx_double_vision(Pixmap &p, std::mt19937_64 &rng, double strength) {
    Pixmap src = p;
    int dx = rndi(rng, -1, 1) * rndi(rng, 4, (int)std::max(4.0, p.w * 0.06));
    int dy = rndi(rng, -1, 1) * rndi(rng, 4, (int)std::max(4.0, p.h * 0.06));
    double a = rnd(rng, 0.3, 0.65) * strength;

    for (unsigned y = 0; y < p.h; ++y) {
        for (unsigned x = 0; x < p.w; ++x) {
            uint8_t o[4];
            sample(src, (double)x + dx, (double)y + dy, o);
            uint8_t *d = &p.px[((size_t)y * p.w + x) * 4];
            for (int c = 0; c < 3; ++c) d[c] = c8(d[c] * (1 - a) + o[c] * a);
        }
    }
}

// ------------------------------------------------------------- color effects

// Hue rotation: spinning the colour wheel until reality files a complaint.
static void fx_hue(Pixmap &p, std::mt19937_64 &rng, double strength) {
    double dh = rnd(rng, 40, 220) * strength;
    if (rng() % 2) dh = -dh;
    double sat = rnd(rng, 1.1, 1.55);
    double val = rnd(rng, 0.85, 1.15);

    for (size_t i = 0; i < p.px.size(); i += 4) {
        double h, s, v, r, g, b;
        rgb2hsv(p.px[i], p.px[i + 1], p.px[i + 2], h, s, v);
        hsv2rgb(h + dh, std::min(1.0, s * sat), std::min(1.0, v * val), r, g, b);
        p.px[i] = c8(r);
        p.px[i + 1] = c8(g);
        p.px[i + 2] = c8(b);
    }
}

// Plasma overlay: add slow travelling colour waves.
// The colours are moving. The comments are not. Probably.
static void fx_plasma(Pixmap &p, std::mt19937_64 &rng, double strength) {
    double f1 = rnd(rng, 0.004, 0.02), f2 = rnd(rng, 0.004, 0.02), f3 = rnd(rng, 0.004, 0.02);
    double p1 = rnd(rng, 0, 6.28), p2 = rnd(rng, 0, 6.28), p3 = rnd(rng, 0, 6.28);
    double amp = rnd(rng, 30, 85) * strength;

    for (unsigned y = 0; y < p.h; ++y) {
        for (unsigned x = 0; x < p.w; ++x) {
            double w = std::sin(x * f1 + p1) + std::sin(y * f2 + p2) +
                       std::sin((x + y) * f3 + p3);
            double wave = w * amp / 3.0;
            uint8_t *d = &p.px[((size_t)y * p.w + x) * 4];
            d[0] = c8(d[0] + wave);
            d[1] = c8(d[1] + wave * 0.85);
            d[2] = c8(d[2] - wave * 0.9);
        }
    }
}

// Gradient map: shadows and highlights get their own colour.
static void fx_gradient_map(Pixmap &p, std::mt19937_64 &rng, double strength) {
    double h1 = rnd(rng, 0, 360), h2 = rnd(rng, 0, 360);
    double r1, g1, b1, r2, g2, b2;
    hsv2rgb(h1, 0.9, 0.6, r1, g1, b1);
    hsv2rgb(h2, 0.9, 1.0, r2, g2, b2);
    double a = rnd(rng, 0.45, 0.85) * strength;

    for (size_t i = 0; i < p.px.size(); i += 4) {
        double lum = (0.299 * p.px[i] + 0.587 * p.px[i + 1] + 0.114 * p.px[i + 2]) / 255.0;
        double g[3] = {r1 + (r2 - r1) * lum, g1 + (g2 - g1) * lum, b1 + (b2 - b1) * lum};
        for (int c = 0; c < 3; ++c)
            p.px[i + c] = c8(p.px[i + c] * (1 - a) + g[c] * a);
    }
}

// Channel split: R and B drift sideways, G a little vertically.
static void fx_channel_split(Pixmap &p, std::mt19937_64 &rng, double strength) {
    Pixmap src = p;
    int dx = (int)(rnd(rng, 5, 45) * strength);
    int dy = (int)(rnd(rng, 0, 12) * strength);
    int sg = (rng() % 2) ? 1 : -1;

    for (unsigned y = 0; y < p.h; ++y) {
        for (unsigned x = 0; x < p.w; ++x) {
            uint8_t r[4], g[4], b[4];
            sample(src, (double)x + dx * sg, (double)y, r);
            sample(src, (double)x, (double)y + dy, g);
            sample(src, (double)x - dx * sg, (double)y, b);
            uint8_t *d = &p.px[((size_t)y * p.w + x) * 4];
            d[0] = r[0];
            d[1] = g[1];
            d[2] = b[2];
        }
    }
}

// Static on the line. Somewhere, the pixels are laughing.
static void fx_noise(Pixmap &p, std::mt19937_64 &rng, double strength) {
    double sigma = rnd(rng, 8, 38) * strength;
    std::normal_distribution<double> n(0, sigma);
    for (size_t i = 0; i < p.px.size(); i += 4)
        for (int c = 0; c < 3; ++c)
            p.px[i + c] = c8(p.px[i + c] + n(rng));
}

static void fx_posterize(Pixmap &p, std::mt19937_64 &rng, double strength) {
    int levels = std::max(2, (int)(rnd(rng, 3, 7) * (1.0 - 0.3 * strength)));
    double step = 255.0 / (levels - 1);
    for (size_t i = 0; i < p.px.size(); i += 4)
        for (int c = 0; c < 3; ++c)
            p.px[i + c] = c8(std::round(p.px[i + c] / step) * step);
}

static void fx_solarize(Pixmap &p, std::mt19937_64 &rng, double strength) {
    double a = rnd(rng, 0.25, 0.7) * strength;
    for (size_t i = 0; i < p.px.size(); i += 4)
        for (int c = 0; c < 3; ++c)
            p.px[i + c] = c8(p.px[i + c] * (1 - a) + (255 - p.px[i + c]) * a);
}

static void fx_saturation(Pixmap &p, std::mt19937_64 &rng, double) {
    double boost = rnd(rng, 1.15, 1.7);
    for (size_t i = 0; i < p.px.size(); i += 4) {
        double h, s, v, r, g, b;
        rgb2hsv(p.px[i], p.px[i + 1], p.px[i + 2], h, s, v);
        hsv2rgb(h, std::min(1.0, s * boost), v, r, g, b);
        p.px[i] = c8(r);
        p.px[i + 1] = c8(g);
        p.px[i + 2] = c8(b);
    }
}

// ------------------------------------------------------------------- plan

using Fx = void (*)(Pixmap &, std::mt19937_64 &, double);

struct EffectEntry {
    const char *name;
    Fx fn;
};

struct DrugPlan {
    struct Step {
        Fx fn;
        double strength;
    };
    std::vector<Step> steps;
    std::vector<std::string> names;
    std::mt19937_64 rng; // state before per-frame parameter draws
};

static DrugPlan build_plan(uint64_t seed) {
    static const EffectEntry warps[] = {
        {"swirl", fx_swirl},
        {"ripple", fx_ripple},
        {"fisheye", fx_fisheye},
        {"kaleidoscope", fx_kaleidoscope},
        {"double-vision", fx_double_vision},
    };
    static const EffectEntry colors[] = {
        {"hue-shift", fx_hue},
        {"plasma", fx_plasma},
        {"gradient-map", fx_gradient_map},
        {"channel-split", fx_channel_split},
        {"noise", fx_noise},
        {"posterize", fx_posterize},
        {"solarize", fx_solarize},
    };

    DrugPlan p;
    // The RNG has had too much coffee and is now picking effects at random.
    std::mt19937_64 rng(seed);

    const EffectEntry &warp = warps[rng() % (sizeof warps / sizeof *warps)];
    const EffectEntry &color = colors[rng() % (sizeof colors / sizeof *colors)];
    p.steps.push_back({warp.fn, 1.0});
    p.names.push_back(warp.name);
    p.steps.push_back({color.fn, 1.0});
    p.names.push_back(color.name);

    int extra = (int)(rng() % 3) + 1;
    for (int i = 0; i < extra; ++i) {
        bool use_warp = (rng() % 100) < 35;
        const EffectEntry &e = use_warp ? warps[rng() % (sizeof warps / sizeof *warps)]
                                        : colors[rng() % (sizeof colors / sizeof *colors)];
        p.steps.push_back({e.fn, 0.55});
        p.names.push_back(e.name);
    }

    p.steps.push_back({fx_saturation, 1.0});
    p.names.push_back("saturation");
    p.rng = rng;
    return p;
}

// Same effects for every frame, so the video looks consistently haunted.
// Hold still; this will only spin a little. (It will not.)
static void drug_frame(Pixmap &pm, const DrugPlan &plan) {
    std::mt19937_64 rng = plan.rng;
    for (const auto &s : plan.steps) s.fn(pm, rng, s.strength);
}

// ---------------------------------------------------------------------- GIF
// GIF LZW: the compression format that makes grown programmers cry.
// LZW also stands for "Looping Zigzag Whirl", according to this dizzy code.

static bool gif_lzw_decode(const Bytes &data, int min_code, size_t expected, Bytes &out, std::string &err) {
    out.clear();
    out.reserve(expected);
    if (min_code < 2 || min_code > 11) { err = "gif: bad LZW code size"; return false; }
    int clear = 1 << min_code;
    int eoi = clear + 1;
    int code_size = min_code + 1;
    int next = clear + 2;
    int prev = -1;

    std::vector<int> prefix(4096, -1);
    std::vector<uint8_t> suffix(4096, 0), first(4096, 0);
    for (int i = 0; i < clear; ++i) { suffix[i] = (uint8_t)i; first[i] = (uint8_t)i; }

    size_t bitpos = 0;
    auto read_code = [&](int bits) -> int {
        int v = 0;
        for (int i = 0; i < bits; ++i) {
            size_t byte = bitpos >> 3;
            if (byte >= data.size()) return -1;
            if (data[byte] & (1 << (bitpos & 7))) v |= 1 << i;
            ++bitpos;
        }
        return v;
    };

    uint8_t stack[4096];
    while (out.size() < expected) {
        int code = read_code(code_size);
        if (code < 0) break;
        if (code == clear) {
            code_size = min_code + 1;
            next = clear + 2;
            prev = -1;
            continue;
        }
        if (code == eoi) break;
        if (code > next || (code == next && prev == -1)) {
            err = "gif: corrupt LZW stream";
            return false;
        }
        size_t sp = 0;
        int work = code;
        bool special = (code == next && prev != -1);
        if (special) {
            if (sp >= sizeof stack) { err = "gif: LZW overflow"; return false; }
            stack[sp++] = first[prev];
            work = prev;
        }
        while (work >= clear) {
            if (work >= next || sp >= sizeof stack) { err = "gif: corrupt LZW table"; return false; }
            stack[sp++] = suffix[work];
            work = prefix[work];
        }
        if (work < 0 || work >= clear || sp >= sizeof stack) { err = "gif: corrupt LZW code"; return false; }
        stack[sp++] = (uint8_t)work;
        uint8_t first_char = (uint8_t)work;

        for (size_t i = sp; i > 0 && out.size() < expected; --i) out.push_back(stack[i - 1]);

        if (prev != -1 && next < 4096) {
            prefix[next] = prev;
            suffix[next] = first_char;
            first[next] = first[prev];
            ++next;
            if (next == (1 << code_size) && code_size < 12) ++code_size;
        }
        prev = code;
    }
    if (out.size() < expected) {
        err = "gif: truncated LZW data";
        return false;
    }
    return true;
}

struct GifData {
    std::vector<Pixmap> frames;
    std::vector<int> delays; // centiseconds
    int loop = 0;
};

static bool decode_gif(const Bytes &in, GifData &g, std::string &err) {
    if (in.size() < 13 || (std::memcmp(in.data(), "GIF87a", 6) != 0 && std::memcmp(in.data(), "GIF89a", 6) != 0)) {
        err = "gif: bad header";
        return false;
    }
    size_t pos = 6;
    uint16_t sw = (uint16_t)(in[pos] | (in[pos + 1] << 8));
    uint16_t sh = (uint16_t)(in[pos + 2] | (in[pos + 3] << 8));
    uint8_t packed = in[pos + 4];
    pos += 7;
    if (sw == 0 || sh == 0) { err = "gif: zero dimensions"; return false; }

    std::vector<uint8_t> global_pal(256 * 3, 0);
    size_t global_entries = 0;
    if (packed & 0x80) {
        size_t n = (size_t)1 << ((packed & 7) + 1);
        if (pos + n * 3 > in.size()) { err = "gif: truncated global palette"; return false; }
        std::memcpy(global_pal.data(), &in[pos], n * 3);
        global_entries = n;
        pos += n * 3;
    }
    uint8_t bg_index = in[11];

    Pixmap canvas;
    canvas.w = sw;
    canvas.h = sh;
    canvas.px.assign((size_t)sw * sh * 4, 0);
    if (global_entries > bg_index) {
        const uint8_t *bg = &global_pal[(size_t)bg_index * 3];
        for (size_t i = 0; i < canvas.px.size(); i += 4) {
            canvas.px[i] = bg[0];
            canvas.px[i + 1] = bg[1];
            canvas.px[i + 2] = bg[2];
            canvas.px[i + 3] = 255;
        }
    }

    bool has_prev = false;
    int prev_disposal = 0;
    unsigned prev_l = 0, prev_t = 0, prev_w = 0, prev_h = 0;
    Pixmap prev_saved;

    int disposal = 0, delay = 0, trans = -1;

    while (pos < in.size()) {
        uint8_t b = in[pos++];
        if (b == 0x3B) break;
        if (b == 0x21) {
            if (pos >= in.size()) { err = "gif: truncated extension"; return false; }
            uint8_t label = in[pos++];
            if (label == 0xF9) {
                if (pos >= in.size()) { err = "gif: truncated GCE"; return false; }
                uint8_t len = in[pos++];
                if (len >= 4 && pos + len <= in.size()) {
                    uint8_t p = in[pos];
                    disposal = (p >> 2) & 7;
                    delay = in[pos + 1] | (in[pos + 2] << 8);
                    trans = (p & 1) ? in[pos + 3] : -1;
                }
                pos += len;
                while (pos < in.size()) {
                    uint8_t n = in[pos++];
                    if (n == 0) break;
                    if (pos + n > in.size()) { err = "gif: truncated sub-block"; return false; }
                    pos += n;
                }
            } else if (label == 0xFF) {
                if (pos >= in.size()) { err = "gif: truncated app extension"; return false; }
                uint8_t len = in[pos++];
                if (pos + len > in.size()) { err = "gif: truncated app id"; return false; }
                std::string app((const char *)&in[pos], len);
                pos += len;
                bool netscape = app.rfind("NETSCAPE2.0", 0) == 0 || app.rfind("ANIMEXTS1.0", 0) == 0;
                while (pos < in.size()) {
                    uint8_t n = in[pos++];
                    if (n == 0) break;
                    if (pos + n > in.size()) { err = "gif: truncated app data"; return false; }
                    if (netscape && n >= 3 && in[pos] == 1) {
                        g.loop = in[pos + 1] | (in[pos + 2] << 8);
                    }
                    pos += n;
                }
            } else {
                while (pos < in.size()) {
                    uint8_t n = in[pos++];
                    if (n == 0) break;
                    if (pos + n > in.size()) { err = "gif: truncated sub-block"; return false; }
                    pos += n;
                }
            }
            continue;
        }
        if (b == 0x2C) {
            if (pos + 9 > in.size()) { err = "gif: truncated image descriptor"; return false; }
            unsigned left = (unsigned)(in[pos] | (in[pos + 1] << 8));
            unsigned top = (unsigned)(in[pos + 2] | (in[pos + 3] << 8));
            unsigned iw = (unsigned)(in[pos + 4] | (in[pos + 5] << 8));
            unsigned ih = (unsigned)(in[pos + 6] | (in[pos + 7] << 8));
            uint8_t ip = in[pos + 8];
            pos += 9;
            if (iw == 0 || ih == 0) { err = "gif: zero-size frame"; return false; }

            bool lct = (ip & 0x80) != 0;
            bool interlaced = (ip & 0x40) != 0;
            std::vector<uint8_t> pal = global_pal;
            size_t pal_entries = global_entries;
            if (lct) {
                size_t n = (size_t)1 << ((ip & 7) + 1);
                if (pos + n * 3 > in.size()) { err = "gif: truncated local palette"; return false; }
                pal.assign(256 * 3, 0);
                std::memcpy(pal.data(), &in[pos], n * 3);
                pal_entries = n;
                pos += n * 3;
            }
            if (pos >= in.size()) { err = "gif: truncated image data"; return false; }
            uint8_t min_code = in[pos++];

            Bytes lzw;
            while (pos < in.size()) {
                uint8_t n = in[pos++];
                if (n == 0) break;
                if (pos + n > in.size()) { err = "gif: truncated image data"; return false; }
                lzw.insert(lzw.end(), in.begin() + (long)pos, in.begin() + (long)(pos + n));
                pos += n;
            }
            size_t npix = (size_t)iw * ih;
            Bytes idx;
            if (!gif_lzw_decode(lzw, min_code, npix, idx, err)) return false;

            if (interlaced) {
                Bytes ordered(npix, 0);
                static const int starts[4] = {0, 4, 2, 1};
                static const int steps[4] = {8, 8, 4, 2};
                size_t src_row = 0;
                for (int p = 0; p < 4; ++p) {
                    for (unsigned y = (unsigned)starts[p]; y < ih; y += (unsigned)steps[p]) {
                        std::memcpy(&ordered[(size_t)y * iw], &idx[src_row * iw], iw);
                        ++src_row;
                    }
                }
                idx.swap(ordered);
            }

            // dispose the previous frame before drawing this one
            if (has_prev) {
                if (prev_disposal == 2) {
                    for (unsigned y = 0; y < prev_h; ++y) {
                        unsigned cy = prev_t + y;
                        if (cy >= sh) continue;
                        for (unsigned x = 0; x < prev_w; ++x) {
                            unsigned cx = prev_l + x;
                            if (cx >= sw) continue;
                            uint8_t *d = &canvas.px[((size_t)cy * sw + cx) * 4];
                            d[0] = d[1] = d[2] = d[3] = 0;
                        }
                    }
                } else if (prev_disposal == 3) {
                    canvas = prev_saved;
                }
            }
            prev_saved = canvas;

            for (unsigned y = 0; y < ih; ++y) {
                unsigned cy = top + y;
                if (cy >= sh) continue;
                for (unsigned x = 0; x < iw; ++x) {
                    unsigned cx = left + x;
                    if (cx >= sw) continue;
                    uint8_t ci = idx[(size_t)y * iw + x];
                    if ((int)ci == trans) continue;
                    uint8_t *d = &canvas.px[((size_t)cy * sw + cx) * 4];
                    if (ci < pal_entries) {
                        d[0] = pal[(size_t)ci * 3 + 0];
                        d[1] = pal[(size_t)ci * 3 + 1];
                        d[2] = pal[(size_t)ci * 3 + 2];
                    } else {
                        d[0] = d[1] = d[2] = 0;
                    }
                    d[3] = 255;
                }
            }
            g.frames.push_back(canvas);
            g.delays.push_back(delay);

            has_prev = true;
            prev_disposal = disposal;
            prev_l = left;
            prev_t = top;
            prev_w = iw;
            prev_h = ih;
            disposal = 0;
            delay = 0;
            trans = -1;
            continue;
        }
        err = "gif: unexpected block";
        return false;
    }

    if (g.frames.empty()) { err = "gif: no frames"; return false; }
    return true;
}

static bool encode_gif(const GifData &g, Bytes &out, std::string &err) {
    if (g.frames.empty()) { err = "gif: nothing to encode"; return false; }
    unsigned w = g.frames[0].w, h = g.frames[0].h;
    if (w == 0 || h == 0 || w > 65535 || h > 65535) { err = "gif: bad dimensions"; return false; }
    for (const auto &f : g.frames) {
        if (f.w != w || f.h != h || f.px.size() != (size_t)w * h * 4) {
            err = "gif: inconsistent frame size";
            return false;
        }
    }

    out.clear();
    auto put16 = [&](uint16_t v) {
        out.push_back((uint8_t)(v & 0xFF));
        out.push_back((uint8_t)(v >> 8));
    };
    const char *hdr = "GIF89a";
    out.insert(out.end(), hdr, hdr + 6);
    put16((uint16_t)w);
    put16((uint16_t)h);
    out.push_back(0xF7); // global colour table, 256 entries
    out.push_back(0);
    out.push_back(0);

    // 6x6x6 RGB cube in indices 0..215, index 216 reserved transparent
    for (int r = 0; r < 6; ++r)
        for (int gr = 0; gr < 6; ++gr)
            for (int b = 0; b < 6; ++b) {
                out.push_back((uint8_t)(r * 51));
                out.push_back((uint8_t)(gr * 51));
                out.push_back((uint8_t)(b * 51));
            }
    out.insert(out.end(), 40 * 3, 0);

    bool animated = g.frames.size() > 1;
    if (animated) {
        const uint8_t app[] = {0x21, 0xFF, 0x0B, 'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0',
                               0x03, 0x01, 0, 0, 0x00};
        size_t at = out.size();
        out.insert(out.end(), app, app + sizeof app);
        out[at + 16] = (uint8_t)(g.loop & 0xFF);
        out[at + 17] = (uint8_t)((g.loop >> 8) & 0xFF);
    }

    Bytes indices((size_t)w * h);
    Bytes lzw;
    for (size_t fi = 0; fi < g.frames.size(); ++fi) {
        const Pixmap &f = g.frames[fi];
        bool has_trans = false;
        for (unsigned y = 0; y < h; ++y) {
            for (unsigned x = 0; x < w; ++x) {
                const uint8_t *s = &f.px[((size_t)y * w + x) * 4];
                uint8_t idx;
                if (s[3] < 128) {
                    idx = 216;
                    has_trans = true;
                } else {
                    int r6 = std::min(5, (s[0] * 5 + 127) / 255);
                    int g6 = std::min(5, (s[1] * 5 + 127) / 255);
                    int b6 = std::min(5, (s[2] * 5 + 127) / 255);
                    idx = (uint8_t)(r6 * 36 + g6 * 6 + b6);
                }
                indices[(size_t)y * w + x] = idx;
            }
        }

        if (animated || has_trans) {
            int delay = fi < g.delays.size() ? g.delays[fi] : 0;
            if (delay < 0) delay = 0;
            if (delay > 65535) delay = 65535;
            uint8_t packed = (uint8_t)(((animated ? 2 : 0) << 2) | (has_trans ? 1 : 0));
            out.push_back(0x21);
            out.push_back(0xF9);
            out.push_back(0x04);
            out.push_back(packed);
            put16((uint16_t)delay);
            out.push_back(has_trans ? 216 : 0);
            out.push_back(0x00);
        }

        out.push_back(0x2C);
        put16(0);
        put16(0);
        put16((uint16_t)w);
        put16((uint16_t)h);
        out.push_back(0x00); // global palette, no interlace

        // LZW encode with 8-bit minimum code size
        const int min_code = 8;
        const int clear = 1 << min_code;
        const int eoi = clear + 1;
        // Bit-packing, because every bit deserves to be confused.
        // The bit buffer is spinning too; do not drop it.
        lzw.clear();
        uint32_t bitbuf = 0;
        int bitcnt = 0;
        auto emit = [&](int code, int bits) {
            bitbuf |= (uint32_t)code << bitcnt;
            bitcnt += bits;
            while (bitcnt >= 8) {
                lzw.push_back((uint8_t)(bitbuf & 0xFF));
                bitbuf >>= 8;
                bitcnt -= 8;
            }
        };

        std::unordered_map<uint32_t, int> dict;
        dict.reserve(4096);
        int next_code = clear + 2;
        int code_size = min_code + 1;
        auto reset_dict = [&]() {
            dict.clear();
            next_code = clear + 2;
            code_size = min_code + 1;
        };
        emit(clear, code_size);

        if (!indices.empty()) {
            int prefix = indices[0];
            for (size_t i = 1; i < indices.size(); ++i) {
                int c = indices[i];
                uint32_t key = ((uint32_t)prefix << 8) | (uint32_t)c;
                auto it = dict.find(key);
                if (it != dict.end()) {
                    prefix = it->second;
                } else {
                    emit(prefix, code_size);
                    if (next_code < 4096) {
                        dict[key] = next_code++;
                        if (next_code > (1 << code_size) && code_size < 12) ++code_size;
                        if (next_code == 4096) {
                            emit(clear, code_size);
                            reset_dict();
                        }
                    }
                    prefix = c;
                }
            }
            emit(prefix, code_size);
        }
        emit(eoi, code_size);
        if (bitcnt > 0) lzw.push_back((uint8_t)(bitbuf & 0xFF));

        out.push_back(min_code);
        for (size_t i = 0; i < lzw.size(); i += 255) {
            size_t n = std::min<size_t>(255, lzw.size() - i);
            out.push_back((uint8_t)n);
            out.insert(out.end(), lzw.begin() + (long)i, lzw.begin() + (long)(i + n));
        }
        out.push_back(0x00);
    }
    out.push_back(0x3B);
    return true;
}

// -------------------------------------------------------------------- BMP

static uint32_t le16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool decode_bmp(const Bytes &in, Pixmap &pm, std::string &err) {
    if (in.size() < 54 || in[0] != 'B' || in[1] != 'M') { err = "bmp: bad header"; return false; }
    uint32_t off = le32(&in[10]);
    int32_t w = (int32_t)le32(&in[18]);
    int32_t h = (int32_t)le32(&in[22]);
    uint32_t bpp = le16(&in[28]);
    uint32_t comp = le32(&in[30]);
    if (comp != 0 || (bpp != 24 && bpp != 32) || w <= 0 || h == 0 || off >= in.size()) {
        err = "bmp: only uncompressed 24/32-bit BMP is supported";
        return false;
    }
    bool topdown = h < 0;
    uint32_t ah = (uint32_t)(topdown ? -h : h);
    uint32_t stride = ((uint32_t)w * bpp + 31) / 32 * 4;
    if ((size_t)off + (size_t)stride * ah > in.size()) { err = "bmp: truncated"; return false; }

    pm.w = (unsigned)w;
    pm.h = ah;
    pm.px.resize((size_t)pm.w * pm.h * 4);
    for (uint32_t y = 0; y < ah; ++y) {
        uint32_t srcrow = topdown ? y : ah - 1 - y;
        const uint8_t *s = &in[off + (size_t)srcrow * stride];
        for (uint32_t x = 0; x < (uint32_t)w; ++x) {
            uint8_t *d = &pm.px[((size_t)y * pm.w + x) * 4];
            d[0] = s[x * (bpp / 8) + 2];
            d[1] = s[x * (bpp / 8) + 1];
            d[2] = s[x * (bpp / 8) + 0];
            d[3] = bpp == 32 ? s[x * 4 + 3] : 255;
        }
    }
    return true;
}

static bool encode_bmp(const Pixmap &pm, Bytes &out, std::string &err) {
    (void)err;
    uint32_t stride = (pm.w * 3 + 3) & ~3u;
    uint32_t filesize = 54 + stride * pm.h;
    out.assign(filesize, 0);
    uint8_t *p = out.data();
    p[0] = 'B'; p[1] = 'M';
    auto w32 = [&](size_t at, uint32_t v) { std::memcpy(p + at, &v, 4); };
    auto w16 = [&](size_t at, uint16_t v) { std::memcpy(p + at, &v, 2); };
    w32(2, filesize);
    w32(10, 54);
    w32(14, 40);
    w32(18, pm.w);
    w32(22, pm.h);
    w16(26, 1);
    w16(28, 24);
    w32(34, stride * pm.h);
    w32(38, 2835);
    w32(42, 2835);
    for (unsigned y = 0; y < pm.h; ++y) {
        uint8_t *row = p + 54 + (size_t)(pm.h - 1 - y) * stride;
        for (unsigned x = 0; x < pm.w; ++x) {
            const uint8_t *s = &pm.px[((size_t)y * pm.w + x) * 4];
            row[x * 3 + 0] = s[2];
            row[x * 3 + 1] = s[1];
            row[x * 3 + 2] = s[0];
        }
    }
    return true;
}

// ----------------------------------------------------- libpng/libjpeg/libwebp

#if defined(DISCO_HAS_IMG)

struct JErr {
    jpeg_error_mgr pub;
    jmp_buf jb;
    char msg[JMSG_LENGTH_MAX];
};

static void jerr_exit(j_common_ptr cinfo) {
    JErr *e = (JErr *)cinfo->err;
    (*cinfo->err->format_message)(cinfo, e->msg);
    longjmp(e->jb, 1);
}

static bool decode_png(const Bytes &in, Pixmap &pm, std::string &err) {
    png_image img;
    std::memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, in.data(), in.size())) {
        err = std::string("png: ") + img.message;
        return false;
    }
    img.format = PNG_FORMAT_RGBA;
    pm.w = img.width;
    pm.h = img.height;
    pm.px.resize((size_t)pm.w * pm.h * 4);
    if (!png_image_finish_read(&img, nullptr, pm.px.data(), 0, nullptr)) {
        err = std::string("png: ") + img.message;
        png_image_free(&img);
        return false;
    }
    png_image_free(&img);
    return true;
}

static bool encode_png(const Pixmap &pm, Bytes &out, std::string &err) {
    png_image img;
    std::memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    img.width = pm.w;
    img.height = pm.h;
    img.format = PNG_FORMAT_RGBA;
    png_alloc_size_t sz = 0;
    if (!png_image_write_to_memory(&img, nullptr, &sz, 0, pm.px.data(), 0, nullptr)) {
        err = std::string("png: ") + img.message;
        return false;
    }
    out.resize(sz);
    if (!png_image_write_to_memory(&img, out.data(), &sz, 0, pm.px.data(), 0, nullptr)) {
        err = std::string("png: ") + img.message;
        return false;
    }
    out.resize(sz);
    return true;
}

static bool decode_jpeg(const Bytes &in, Pixmap &pm, std::string &err) {
    jpeg_decompress_struct c;
    JErr je;
    std::memset(&je, 0, sizeof je);
    c.err = jpeg_std_error(&je.pub);
    je.pub.error_exit = jerr_exit;
    if (setjmp(je.jb)) {
        err = std::string("jpeg: ") + je.msg;
        jpeg_destroy_decompress(&c);
        return false;
    }
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c, const_cast<unsigned char *>(in.data()), (unsigned long)in.size());
    jpeg_read_header(&c, TRUE);
    c.out_color_space = JCS_RGB;
    jpeg_start_decompress(&c);
    pm.w = c.output_width;
    pm.h = c.output_height;
    pm.px.resize((size_t)pm.w * pm.h * 4);
    std::vector<uint8_t> row((size_t)pm.w * 3);
    while (c.output_scanline < c.output_height) {
        JSAMPROW rp = row.data();
        jpeg_read_scanlines(&c, &rp, 1);
        size_t y = c.output_scanline - 1;
        for (unsigned x = 0; x < pm.w; ++x) {
            uint8_t *d = &pm.px[(y * pm.w + x) * 4];
            d[0] = row[x * 3];
            d[1] = row[x * 3 + 1];
            d[2] = row[x * 3 + 2];
            d[3] = 255;
        }
    }
    jpeg_finish_decompress(&c);
    jpeg_destroy_decompress(&c);
    return true;
}

static bool encode_jpeg(const Pixmap &pm, Bytes &out, std::string &err) {
    jpeg_compress_struct c;
    JErr je;
    std::memset(&je, 0, sizeof je);
    c.err = jpeg_std_error(&je.pub);
    je.pub.error_exit = jerr_exit;
    if (setjmp(je.jb)) {
        err = std::string("jpeg: ") + je.msg;
        jpeg_destroy_compress(&c);
        return false;
    }
    jpeg_create_compress(&c);
    unsigned char *buf = nullptr;
    unsigned long sz = 0;
    jpeg_mem_dest(&c, &buf, &sz);
    c.image_width = pm.w;
    c.image_height = pm.h;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    jpeg_set_quality(&c, 91, TRUE);
    jpeg_start_compress(&c, TRUE);
    std::vector<uint8_t> row((size_t)pm.w * 3);
    while (c.next_scanline < c.image_height) {
        size_t y = c.next_scanline;
        for (unsigned x = 0; x < pm.w; ++x) {
            const uint8_t *s = &pm.px[(y * pm.w + x) * 4];
            row[x * 3] = s[0];
            row[x * 3 + 1] = s[1];
            row[x * 3 + 2] = s[2];
        }
        JSAMPROW rp = row.data();
        jpeg_write_scanlines(&c, &rp, 1);
    }
    jpeg_finish_compress(&c);
    jpeg_destroy_compress(&c);
    out.assign(buf, buf + sz);
    std::free(buf);
    return true;
}

#if defined(DISCO_HAS_WEBP)
static bool decode_webp(const Bytes &in, Pixmap &pm, std::string &err) {
    WebPBitstreamFeatures feat;
    if (WebPGetFeatures(in.data(), in.size(), &feat) != VP8_STATUS_OK) {
        err = "webp: not a valid bitstream";
        return false;
    }
    int w = 0, h = 0;
    uint8_t *rgba = WebPDecodeRGBA(in.data(), in.size(), &w, &h);
    if (!rgba) {
        err = "webp: decode failed";
        return false;
    }
    pm.w = (unsigned)w;
    pm.h = (unsigned)h;
    pm.px.assign(rgba, rgba + (size_t)w * h * 4);
    WebPFree(rgba);
    return true;
}

static bool encode_webp(const Pixmap &pm, Bytes &out, std::string &err) {
    uint8_t *buf = nullptr;
    size_t n = WebPEncodeRGBA(pm.px.data(), (int)pm.w, (int)pm.h, (int)pm.w * 4, 88.0f, &buf);
    if (n == 0 || !buf) {
        err = "webp: encode failed";
        return false;
    }
    out.assign(buf, buf + n);
    WebPFree(buf);
    return true;
}
#endif // DISCO_HAS_WEBP

#endif // DISCO_HAS_IMG

// ------------------------------------------------------------ format sniffing

static bool has_png_chunk(const Bytes &in, const char *type) {
    if (in.size() < 8 || in[0] != 0x89 || in[1] != 'P' || in[2] != 'N' || in[3] != 'G') return false;
    size_t pos = 8;
    while (pos + 12 <= in.size()) {
        uint32_t len = (uint32_t)in[pos] << 24 | (uint32_t)in[pos + 1] << 16 |
                       (uint32_t)in[pos + 2] << 8 | (uint32_t)in[pos + 3];
        if (pos + 12 + (size_t)len > in.size()) return false;
        if (std::memcmp(&in[pos + 4], type, 4) == 0) return true;
        if (std::memcmp(&in[pos + 4], "IDAT", 4) == 0) return false;
        pos += 12 + (size_t)len;
    }
    return false;
}

static bool is_gif(const Bytes &in) {
    return in.size() >= 6 && (std::memcmp(in.data(), "GIF87a", 6) == 0 || std::memcmp(in.data(), "GIF89a", 6) == 0);
}
static bool is_png(const Bytes &in) {
    return in.size() > 8 && in[0] == 0x89 && in[1] == 'P' && in[2] == 'N' && in[3] == 'G';
}
static bool is_jpeg(const Bytes &in) {
    return in.size() > 3 && in[0] == 0xFF && in[1] == 0xD8;
}
static bool is_bmp(const Bytes &in) {
    return in.size() > 2 && in[0] == 'B' && in[1] == 'M';
}
static bool is_webp(const Bytes &in) {
    return in.size() > 12 && std::memcmp(in.data(), "RIFF", 4) == 0 &&
           std::memcmp(in.data() + 8, "WEBP", 4) == 0;
}
static bool webp_has_chunk(const Bytes &in, const char *fourcc) {
    if (!is_webp(in)) return false;
    size_t pos = 12;
    while (pos + 8 <= in.size()) {
        uint32_t len = le32(&in[pos + 4]);
        if (std::memcmp(&in[pos], fourcc, 4) == 0) return true;
        if (pos + 8 + (size_t)len > in.size()) break;
        pos += 8 + (size_t)len + (len & 1);
    }
    return false;
}

// ------------------------------------------------------------ ffmpeg backend

#if !defined(_WIN32)

static std::string lower_str(std::string s) {
    for (auto &c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

static std::string find_in_path(const std::string &name) {
    if (name.find('/') != std::string::npos) {
        return access(name.c_str(), X_OK) == 0 ? name : "";
    }
    const char *path = std::getenv("PATH");
    if (!path) return "";
    std::string p(path);
    size_t start = 0;
    while (start <= p.size()) {
        size_t end = p.find(':', start);
        std::string dir = p.substr(start, end == std::string::npos ? std::string::npos : end - start);
        if (dir.empty()) dir = ".";
        std::string cand = dir + "/" + name;
        if (access(cand.c_str(), X_OK) == 0) return cand;
        if (end == std::string::npos) break;
        start = end + 1;
    }
    return "";
}

static std::string find_ffmpeg() {
    if (const char *v = std::getenv("DISCO_FFMPEG"); v && *v) return find_in_path(v);
    return find_in_path("ffmpeg");
}

static std::string find_ffprobe(const std::string &ffmpeg) {
    if (const char *v = std::getenv("DISCO_FFPROBE"); v && *v) return find_in_path(v);
    std::string p = find_in_path("ffprobe");
    if (!p.empty()) return p;
    if (!ffmpeg.empty()) {
        fs::path dir = fs::path(ffmpeg).parent_path();
        std::string cand = (dir / "ffprobe").string();
        if (access(cand.c_str(), X_OK) == 0) return cand;
    }
    return "";
}

static std::string read_text_file(const std::string &path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return "";
    std::string s((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ' || s.back() == '\t')) s.pop_back();
    return s;
}

static bool make_pipe(int fds[2]) {
#if defined(__linux__) && defined(O_CLOEXEC)
    if (pipe2(fds, O_CLOEXEC) == 0) return true;
    if (errno != ENOSYS) return false;
#endif
    if (pipe(fds) != 0) return false;
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);
    return true;
}

// Spawns argv[0] with optional stdin/stdout fds and stderr redirected to err_path.
static pid_t spawn_child(const std::vector<std::string> &args, int in_fd, int out_fd,
                         const std::string &err_path) {
    std::vector<char *> argv;
    argv.reserve(args.size() + 1);
    for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);

    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (in_fd >= 0) {
            dup2(in_fd, STDIN_FILENO);
        } else {
            int fd = open("/dev/null", O_RDONLY);
            if (fd >= 0) { dup2(fd, STDIN_FILENO); if (fd > 2) close(fd); }
        }
        if (out_fd >= 0) {
            dup2(out_fd, STDOUT_FILENO);
        } else {
            int fd = open("/dev/null", O_WRONLY);
            if (fd >= 0) { dup2(fd, STDOUT_FILENO); if (fd > 2) close(fd); }
        }
        if (!err_path.empty()) {
            int fd = open(err_path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
            if (fd >= 0) { dup2(fd, STDERR_FILENO); if (fd > 2) close(fd); }
        }
        execvp(argv[0], argv.data());
        _exit(127);
    }
    return pid;
}

static void wait_child(pid_t pid, int &status) {
    status = -1;
    if (pid <= 0) return;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
}

static bool process_ok(int status) {
    return status != -1 && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static bool read_all_fd(int fd, std::string &out) {
    char buf[4096];
    for (;;) {
        ssize_t n = read(fd, buf, sizeof buf);
        if (n > 0) out.append(buf, (size_t)n);
        else if (n == 0) return true;
        else if (errno != EINTR) return false;
    }
}

static bool write_all_fd(int fd, const uint8_t *data, size_t len) {
    while (len > 0) {
        ssize_t n = write(fd, data, len);
        if (n > 0) { data += n; len -= (size_t)n; }
        else if (n < 0 && errno == EINTR) continue;
        else return false;
    }
    return true;
}

static bool capture_command(const std::vector<std::string> &args, const std::string &err_path,
                            std::string &out, std::string &errout) {
    int pfd[2];
    if (!make_pipe(pfd)) return false;
    pid_t pid = spawn_child(args, -1, pfd[1], err_path);
    close(pfd[1]);
    if (pid < 0) { close(pfd[0]); return false; }
    bool okread = read_all_fd(pfd[0], out);
    close(pfd[0]);
    int status = -1;
    wait_child(pid, status);
    errout = read_text_file(err_path);
    return okread && process_ok(status);
}

struct ProbeInfo {
    int w = 0, h = 0;
    std::string fps = "25/1";
    std::string format_name;
    std::string codec_name;
    int nb_frames = -1;
};

static bool valid_rational(const std::string &s) {
    auto slash = s.find('/');
    if (slash == std::string::npos) return false;
    try {
        long long num = std::stoll(s.substr(0, slash));
        long long den = std::stoll(s.substr(slash + 1));
        return num > 0 && den > 0;
    } catch (...) {
        return false;
    }
}

static bool probe_media(const std::string &ffprobe, const std::string &input,
                        const std::string &tempdir, ProbeInfo &p, std::string &err) {
    std::vector<std::string> args = {
        ffprobe, "-v", "error", "-select_streams", "v:0", "-show_entries",
        "stream=width,height,r_frame_rate,avg_frame_rate,codec_name,nb_frames:format=format_name",
        "-of", "default=noprint_wrappers=1", input};
    std::string out, errout;
    if (!capture_command(args, tempdir + "/probe.err", out, errout)) {
        err = "ffprobe failed: " + (errout.empty() ? std::string("could not inspect input") : errout);
        return false;
    }
    std::string r_rate, avg_rate;
    size_t start = 0;
    while (start < out.size()) {
        size_t end = out.find('\n', start);
        std::string line = out.substr(start, end == std::string::npos ? std::string::npos : end - start);
        while (!line.empty() && line.back() == '\r') line.pop_back();
        auto eq = line.find('=');
        if (eq != std::string::npos) {
            std::string key = line.substr(0, eq), val = line.substr(eq + 1);
            try {
                if (key == "width") p.w = std::stoi(val);
                else if (key == "height") p.h = std::stoi(val);
                else if (key == "nb_frames") p.nb_frames = std::stoi(val);
            } catch (...) {}
            if (key == "r_frame_rate") r_rate = val;
            else if (key == "avg_frame_rate") avg_rate = val;
            else if (key == "format_name") p.format_name = val;
            else if (key == "codec_name") p.codec_name = val;
        }
        if (end == std::string::npos) break;
        start = end + 1;
    }
    if (p.w <= 0 || p.h <= 0) {
        err = "could not determine video dimensions";
        return false;
    }
    if (valid_rational(r_rate)) p.fps = r_rate;
    else if (valid_rational(avg_rate)) p.fps = avg_rate;
    else p.fps = "25/1";
    return true;
}

static std::string path_ext_lower(const std::string &path) {
    return lower_str(fs::path(path).extension().string());
}

static bool is_image_ext(const std::string &ext) {
    static const std::unordered_set<std::string> exts = {
        ".png", ".apng", ".jpg", ".jpeg", ".jpe", ".jfif", ".bmp", ".dib", ".gif",
        ".webp", ".tif", ".tiff", ".tga", ".ppm", ".pgm", ".pbm", ".pnm", ".qoi",
        ".avif", ".heic", ".heif", ".ico", ".cur", ".jp2", ".j2k", ".jpf", ".jpx",
        ".jpc", ".psd", ".xpm", ".xbm", ".pcx", ".dds", ".exr", ".hdr", ".dpx",
        ".fits", ".jxl", ".svg"};
    return exts.count(ext) != 0;
}

static std::string guess_ext_from_format(const std::string &fmt) {
    if (fmt.find("mp4") != std::string::npos) return ".mp4";
    if (fmt.find("webm") != std::string::npos) return ".webm";
    if (fmt.find("matroska") != std::string::npos) return ".mkv";
    if (fmt.find("avi") != std::string::npos) return ".avi";
    if (fmt.find("mov") != std::string::npos) return ".mov";
    if (fmt.find("flv") != std::string::npos) return ".flv";
    if (fmt.find("mpeg") != std::string::npos) return ".mpg";
    if (fmt.find("ogg") != std::string::npos) return ".ogv";
    if (fmt.find("gif") != std::string::npos) return ".gif";
    if (fmt.find("apng") != std::string::npos) return ".apng";
    if (fmt.find("webp") != std::string::npos) return ".webp";
    if (fmt.find("png") != std::string::npos) return ".png";
    if (fmt.find("jpeg") != std::string::npos || fmt.find("mjpeg") != std::string::npos) return ".jpg";
    if (fmt.find("tiff") != std::string::npos) return ".tiff";
    if (fmt.find("bmp") != std::string::npos) return ".bmp";
    return ".mkv";
}

struct FfmpegResult {
    bool ok = false;
    std::string error;
    Bytes bytes;
    std::string format;
    unsigned width = 0, height = 0;
    unsigned frames = 0;
};

static FfmpegResult make_drugs_ffmpeg(const Bytes &input, uint64_t seed,
                                      const std::string &source_path) {
    FfmpegResult r;
    std::string ffmpeg = find_ffmpeg();
    if (ffmpeg.empty()) {
        r.error = "this format needs ffmpeg (install ffmpeg or set DISCO_FFMPEG)";
        return r;
    }
    std::string ffprobe = find_ffprobe(ffmpeg);
    if (ffprobe.empty()) {
        r.error = "this format needs ffprobe (install ffmpeg/ffprobe or set DISCO_FFPROBE)";
        return r;
    }

    std::string tempdir;
    {
        const char *base = std::getenv("TMPDIR");
        if (!base || !*base) base = "/tmp";
        std::string tmpl = std::string(base) + "/disco-fun-XXXXXX";
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        char *d = mkdtemp(buf.data());
        if (!d) {
            r.error = std::string("could not create temp dir: ") + std::strerror(errno);
            return r;
        }
        tempdir = d;
    }
    auto cleanup = [&]() {
        std::error_code ec;
        fs::remove_all(tempdir, ec);
    };

    std::string ext = path_ext_lower(source_path);
    std::string input_path = source_path;
    std::error_code ec;
    if (input_path.empty() || !fs::exists(input_path, ec)) {
        input_path = tempdir + "/input" + (ext.empty() ? ".bin" : ext);
        std::ofstream f(input_path, std::ios::binary);
        if (!f || !f.write((const char *)input.data(), (std::streamsize)input.size())) {
            cleanup();
            r.error = "could not write temporary input";
            return r;
        }
    }

    ProbeInfo probe;
    std::string perr;
    if (!probe_media(ffprobe, input_path, tempdir, probe, perr)) {
        cleanup();
        r.error = perr;
        return r;
    }
    unsigned w = (unsigned)probe.w, h = (unsigned)probe.h;
    if (w < 4 || h < 4) {
        cleanup();
        r.error = "image/video is too small to have fun with";
        return r;
    }

    if (ext.empty()) ext = guess_ext_from_format(probe.format_name);
    bool image = is_image_ext(ext);
    bool apng = has_png_chunk(input, "acTL") || probe.format_name.find("apng") != std::string::npos;
    bool animated_webp = webp_has_chunk(input, "ANIM");
    bool multi_frame_capable = image && (ext == ".webp" || ext == ".png" || ext == ".apng" ||
                                         ext == ".tif" || ext == ".tiff" || ext == ".gif");
    if (apng) ext = ".apng";

    std::string raw_out = tempdir + "/out" + ext;

    // reader: decode every video frame to raw RGBA on stdout
    std::vector<std::string> rargs = {
        ffmpeg, "-v", "error", "-noautorotate", "-i", input_path, "-map", "0:v:0",
        "-f", "rawvideo", "-pix_fmt", "rgba", "-"};

    // writer: encode raw RGBA from stdin back into the original container/format
    std::vector<std::string> wargs = {
        ffmpeg, "-y", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgba",
        "-s", std::to_string(w) + "x" + std::to_string(h), "-r", probe.fps,
        "-i", "pipe:0"};
    if (image) {
        if (!multi_frame_capable) {
            wargs.push_back("-frames:v");
            wargs.push_back("1");
        }
        if (apng) {
            wargs.push_back("-plays");
            wargs.push_back("0");
            wargs.push_back("-f");
            wargs.push_back("apng");
        } else if (ext == ".webp" && animated_webp) {
            wargs.push_back("-c:v");
            wargs.push_back("libwebp_anim");
            wargs.push_back("-loop");
            wargs.push_back("0");
        }
    } else {
        wargs.push_back("-i");
        wargs.push_back(input_path);
        wargs.push_back("-map");
        wargs.push_back("0:v:0");
        wargs.push_back("-map");
        wargs.push_back("1:a?");
        wargs.push_back("-c:a");
        wargs.push_back("copy");
        if ((w % 2) == 0 && (h % 2) == 0) {
            wargs.push_back("-pix_fmt");
            wargs.push_back("yuv420p");
        }
    }
    wargs.push_back(raw_out);

    // Spawning ffmpeg with pipes: plumbing, but with more cursing.
    int rout[2], win[2];
    if (!make_pipe(rout) || !make_pipe(win)) {
        cleanup();
        r.error = "could not create pipes";
        return r;
    }
    pid_t rpid = spawn_child(rargs, -1, rout[1], tempdir + "/reader.err");
    close(rout[1]);
    pid_t wpid = spawn_child(wargs, win[0], -1, tempdir + "/writer.err");
    close(win[0]);
    if (rpid < 0 || wpid < 0) {
        close(rout[0]);
        close(win[1]);
        if (rpid > 0) { int st; wait_child(rpid, st); }
        if (wpid > 0) { int st; wait_child(wpid, st); }
        cleanup();
        r.error = "could not start ffmpeg";
        return r;
    }

    struct sigaction old_pipe, ign_pipe;
    std::memset(&ign_pipe, 0, sizeof ign_pipe);
    ign_pipe.sa_handler = SIG_IGN;
    sigemptyset(&ign_pipe.sa_mask);
    sigaction(SIGPIPE, &ign_pipe, &old_pipe);

    // Frames go in one end, come out the other, and the code forgets which
    // direction is up.
    DrugPlan plan = build_plan(seed);
    size_t frame_bytes = (size_t)w * h * 4;
    Bytes frame(frame_bytes);
    unsigned frames = 0;
    bool read_error = false, write_error = false;

    for (;;) {
        size_t got = 0;
        while (got < frame_bytes) {
            ssize_t n = read(rout[0], frame.data() + got, frame_bytes - got);
            if (n > 0) got += (size_t)n;
            else if (n == 0) break;
            else if (errno == EINTR) continue;
            else { read_error = true; break; }
        }
        if (read_error) break;
        if (got == 0) break;
        if (got < frame_bytes) { read_error = true; break; }

        Pixmap pm;
        pm.w = w;
        pm.h = h;
        pm.px.assign(frame.begin(), frame.end());
        drug_frame(pm, plan);
        if (!write_all_fd(win[1], pm.px.data(), frame_bytes)) { write_error = true; break; }
        ++frames;
    }
    close(rout[0]);
    close(win[1]);
    sigaction(SIGPIPE, &old_pipe, nullptr);

    int rstatus = -1, wstatus = -1;
    wait_child(rpid, rstatus);
    wait_child(wpid, wstatus);

    std::string rerr = read_text_file(tempdir + "/reader.err");
    std::string werr = read_text_file(tempdir + "/writer.err");

    if (frames == 0 || read_error || write_error || !process_ok(rstatus) || !process_ok(wstatus)) {
        cleanup();
        r.error = !werr.empty() ? "ffmpeg encode: " + werr
                : !rerr.empty() ? "ffmpeg decode: " + rerr
                                : "ffmpeg failed";
        return r;
    }

    std::ifstream in(raw_out, std::ios::binary);
    if (!in) {
        cleanup();
        r.error = "ffmpeg produced no output";
        return r;
    }
    r.bytes.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    if (r.bytes.empty()) {
        cleanup();
        r.error = "ffmpeg produced empty output";
        return r;
    }

    r.width = w;
    r.height = h;
    r.frames = frames;
    if (apng) r.format = "APNG";
    else if (!ext.empty() && ext[0] == '.') r.format = lower_str(ext.substr(1));
    else r.format = probe.codec_name.empty() ? "video" : probe.codec_name;
    for (auto &c : r.format) c = (char)std::toupper((unsigned char)c);
    r.ok = true;
    cleanup();
    return r;
}

#endif // !_WIN32

} // namespace

bool fun_available() {
    return true;
}

FunResult make_drugs(const std::vector<uint8_t> &input, uint64_t seed, const std::string &source_path) {
    FunResult r;
    std::mt19937_64 rng(seed);

    // Native GIF path: animated GIFs work without any external tools.
    // Frames in a circle, each one slightly more confused than the last.
    if (is_gif(input)) {
        GifData g;
        if (!decode_gif(input, g, r.error)) return r;
        unsigned w = g.frames[0].w, h = g.frames[0].h;
        if (w < 4 || h < 4) { r.error = "image is too small to have fun with"; return r; }
        DrugPlan plan = build_plan(seed);
        for (auto &f : g.frames) drug_frame(f, plan);
        if (!encode_gif(g, r.bytes, r.error)) { r.bytes.clear(); return r; }
        r.format = "GIF";
        r.width = w;
        r.height = h;
        r.frames = (unsigned)g.frames.size();
        r.effects = plan.names;
        r.ok = true;
        return r;
    }

    // Built-in single-frame formats (when the corresponding libraries are present).
    std::string native_fmt;
    bool native_candidate = false;
    bool animated_builtin = false;
    if (is_png(input)) {
        native_fmt = "PNG";
        native_candidate = true;
        animated_builtin = has_png_chunk(input, "acTL");
    } else if (is_jpeg(input)) {
        native_fmt = "JPEG";
        native_candidate = true;
    } else if (is_bmp(input)) {
        native_fmt = "BMP";
        native_candidate = true;
    } else if (is_webp(input)) {
        native_fmt = "WebP";
        native_candidate = true;
        animated_builtin = webp_has_chunk(input, "ANIM");
    }

    if (native_candidate && !animated_builtin) {
        Pixmap pm;
        bool have_decoder = false;
        bool ok = false;
#if defined(DISCO_HAS_IMG)
        if (native_fmt == "PNG") { have_decoder = true; ok = decode_png(input, pm, r.error); }
        else if (native_fmt == "JPEG") { have_decoder = true; ok = decode_jpeg(input, pm, r.error); }
        else if (native_fmt == "WebP") {
#if defined(DISCO_HAS_WEBP)
            have_decoder = true;
            ok = decode_webp(input, pm, r.error);
#else
            r.error = "webp: this build has no libwebp support (install libwebp and rebuild, or install ffmpeg)";
#endif
        }
#endif
        if (native_fmt == "BMP") { have_decoder = true; ok = decode_bmp(input, pm, r.error); }

        if (have_decoder) {
            if (!ok) return r;
            if (pm.w < 4 || pm.h < 4) { r.error = "image is too small to have fun with"; return r; }
            DrugPlan plan = build_plan(seed);
            drug_frame(pm, plan);
            bool enc = false;
#if defined(DISCO_HAS_IMG)
            if (native_fmt == "PNG") enc = encode_png(pm, r.bytes, r.error);
            else if (native_fmt == "JPEG") enc = encode_jpeg(pm, r.bytes, r.error);
            else
#endif
            if (native_fmt == "BMP") enc = encode_bmp(pm, r.bytes, r.error);
            else if (native_fmt == "WebP") {
#if defined(DISCO_HAS_WEBP)
                enc = encode_webp(pm, r.bytes, r.error);
#endif
            }
            if (!enc) { r.bytes.clear(); return r; }
            r.format = native_fmt;
            r.width = pm.w;
            r.height = pm.h;
            r.frames = 1;
            r.effects = plan.names;
            r.ok = true;
            return r;
        }

        // No built-in decoder for this format; fall through to ffmpeg.
    }

    // Everything else — video, animated images, extra image formats — via ffmpeg.
    // If it looks like something famous, believe it; otherwise let ffmpeg identify the body.
    std::string hint = source_path;
    if (hint.empty()) {
        if (native_fmt == "PNG") hint = "input.png";
        else if (native_fmt == "JPEG") hint = "input.jpg";
        else if (native_fmt == "WebP") hint = "input.webp";
        else if (native_fmt == "BMP") hint = "input.bmp";
    }
#if !defined(_WIN32)
    FfmpegResult fr = make_drugs_ffmpeg(input, seed, hint);
    if (!fr.ok) {
        r.error = fr.error;
        return r;
    }
    r.bytes = std::move(fr.bytes);
    r.format = fr.format;
    r.width = fr.width;
    r.height = fr.height;
    r.frames = fr.frames;
    r.ok = true;
    DrugPlan plan = build_plan(seed);
    r.effects = plan.names;
    return r;
#else
    (void)hint;
    (void)rng;
    r.error = "this format needs ffmpeg, which is not wired up on this platform";
    return r;
#endif
}

// End of file. Take a deep breath; the room should stop moving shortly.
