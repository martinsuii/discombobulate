// fun.cpp — decode an image, bend it into a psychedelic mess, encode it back.
//
// Build support requires libpng and libjpeg (Makefile adds DISCO_HAS_IMG when
// both are found). Without them --fun reports that it is unavailable.

#include "fun.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#if defined(DISCO_HAS_IMG)
#include <jpeglib.h>
#include <png.h>
#include <setjmp.h>
#if defined(DISCO_HAS_WEBP)
#include <webp/decode.h>
#include <webp/encode.h>
#endif
#endif

namespace {

struct Pixmap {
    unsigned w = 0, h = 0;
    std::vector<uint8_t> px; // RGBA8
};

#if defined(DISCO_HAS_IMG)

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
static void fx_kaleidoscope(Pixmap &p, std::mt19937_64 &rng, double) {
    Pixmap src = p;
    double cx = p.w * 0.5, cy = p.h * 0.5;
    int wedges = rndi(rng, 3, 8);
    double step = 2.0 * M_PI / wedges;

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

static void fx_saturation(Pixmap &p, std::mt19937_64 &rng) {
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

// --------------------------------------------------------------- decoders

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

static bool decode_png(const std::vector<uint8_t> &in, Pixmap &pm, std::string &err) {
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

static bool encode_png(const Pixmap &pm, std::vector<uint8_t> &out, std::string &err) {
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

static bool decode_jpeg(const std::vector<uint8_t> &in, Pixmap &pm, std::string &err) {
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

static bool encode_jpeg(const Pixmap &pm, std::vector<uint8_t> &out, std::string &err) {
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

static uint32_t le16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static bool decode_bmp(const std::vector<uint8_t> &in, Pixmap &pm, std::string &err) {    if (in.size() < 54 || in[0] != 'B' || in[1] != 'M') { err = "bmp: bad header"; return false; }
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

static bool encode_bmp(const Pixmap &pm, std::vector<uint8_t> &out, std::string &err) {    (void)err;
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

#if defined(DISCO_HAS_WEBP)
static bool decode_webp(const std::vector<uint8_t> &in, Pixmap &pm, std::string &err) {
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

static bool encode_webp(const Pixmap &pm, std::vector<uint8_t> &out, std::string &err) {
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

} // namespace

bool fun_available() {
#if defined(DISCO_HAS_IMG)
    return true;
#else
    return false;
#endif
}

FunResult make_drugs(const std::vector<uint8_t> &input, uint64_t seed) {
    FunResult r;
#if !defined(DISCO_HAS_IMG)
    (void)input;
    (void)seed;
    r.error = "this build has no image support (install libpng + libjpeg and rebuild)";
    return r;
#else
    Pixmap pm;
    std::mt19937_64 rng(seed);

    // sniff
    std::string fmt;
    bool ok = false;
    if (input.size() > 8 && input[0] == 0x89 && input[1] == 'P' && input[2] == 'N' && input[3] == 'G') {
        fmt = "PNG";
        ok = decode_png(input, pm, r.error);
    } else if (input.size() > 3 && input[0] == 0xFF && input[1] == 0xD8) {
        fmt = "JPEG";
        ok = decode_jpeg(input, pm, r.error);
    } else if (input.size() > 2 && input[0] == 'B' && input[1] == 'M') {
        fmt = "BMP";
        ok = decode_bmp(input, pm, r.error);
    } else if (input.size() > 12 && std::memcmp(input.data(), "RIFF", 4) == 0 &&
               std::memcmp(input.data() + 8, "WEBP", 4) == 0) {
        fmt = "WebP";
#if defined(DISCO_HAS_WEBP)
        ok = decode_webp(input, pm, r.error);
#else
        r.error = "webp: this build has no libwebp support (install libwebp and rebuild)";
        return r;
#endif
    } else {
        r.error = "not an image (PNG, JPEG, WebP or BMP)";
        return r;
    }
    if (!ok) return r;
    if (pm.w < 4 || pm.h < 4) { r.error = "image is too small to have fun with"; return r; }

    // one geometry effect, always
    typedef void (*Fx)(Pixmap &, std::mt19937_64 &, double);
    struct Entry { const char *name; Fx fn; };
    static const Entry warps[] = {
        {"swirl", fx_swirl},
        {"ripple", fx_ripple},
        {"fisheye", fx_fisheye},
        {"kaleidoscope", fx_kaleidoscope},
        {"double-vision", fx_double_vision},
    };
    static const Entry colors[] = {
        {"hue-shift", fx_hue},
        {"plasma", fx_plasma},
        {"gradient-map", fx_gradient_map},
        {"channel-split", fx_channel_split},
        {"noise", fx_noise},
        {"posterize", fx_posterize},
        {"solarize", fx_solarize},
    };

    const Entry &warp = warps[rng() % (sizeof warps / sizeof *warps)];
    int idx = (int)(rng() % (sizeof colors / sizeof *colors));
    const Entry &color = colors[idx];
    r.effects.push_back(warp.name);
    r.effects.push_back(color.name);

    warp.fn(pm, rng, 1.0);
    color.fn(pm, rng, 1.0);

    // a couple more for good measure, avoiding immediate repeats
    int extra = (int)(rng() % 3) + 1;
    for (int i = 0; i < extra; ++i) {
        bool use_warp = (rng() % 100) < 35;
        const Entry &e = use_warp ? warps[rng() % (sizeof warps / sizeof *warps)]
                                  : colors[rng() % (sizeof colors / sizeof *colors)];
        e.fn(pm, rng, 0.55);
        r.effects.push_back(e.name);
    }

    fx_saturation(pm, rng);
    r.effects.push_back("saturation");

    // encode back in kind
    bool enc = false;
    if (fmt == "PNG") enc = encode_png(pm, r.bytes, r.error);
    else if (fmt == "JPEG") enc = encode_jpeg(pm, r.bytes, r.error);
    else if (fmt == "WebP") {
#if defined(DISCO_HAS_WEBP)
        enc = encode_webp(pm, r.bytes, r.error);
#else
        enc = false;
#endif
    } else enc = encode_bmp(pm, r.bytes, r.error);

    if (!enc) { r.bytes.clear(); return r; }
    r.format = fmt;
    r.width = pm.w;
    r.height = pm.h;
    r.ok = true;
    return r;
#endif
}
