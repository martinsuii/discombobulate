// corrupt.cpp — the file-level discombobulation, shared by the CLI and by
// diskcombobulate's "just the files" mode (which mounts a filesystem and calls
// this on every regular file it can find).

#include "corrupt.hpp"

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>
#include <vector>

namespace fs = std::filesystem;

// Spaces, tabs, newlines, and the vertical tab nobody has seen since 1977.
static bool is_ws(unsigned char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\v' || c == '\f';
}

bool read_file(const fs::path &p, Bytes &out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    f.seekg(0, std::ios::end);
    std::streamoff n = f.tellg();
    if (n < 0) return false;
    f.seekg(0, std::ios::beg);
    out.resize((size_t)n);
    if (n > 0) f.read(reinterpret_cast<char *>(out.data()), n);
    return f.good() || f.eof();
}

bool write_file(const fs::path &p, const Bytes &b) {
    std::ofstream f(p, std::ios::binary | std::ios::trunc);
    if (!f) return false;
    if (!b.empty()) f.write(reinterpret_cast<const char *>(b.data()), (std::streamsize)b.size());
    return (bool)f;
}

// -------------------------------------------------------------- header probing
// Keep enough header for file(1) to nod knowingly, not enough for anything to
// actually open. It is the digital equivalent of leaving someone their shoes.

struct Probe {
    std::string kind = "unknown";
    size_t header = 16;
    bool text = false;
};

static bool starts_with(const Bytes &d, const char *sig, size_t n) {
    return d.size() >= n && std::memcmp(d.data(), sig, n) == 0;
}

static size_t utf8_unit(const Bytes &d, size_t i) {
    unsigned char c = d[i];
    if (c < 0x80) return 1;
    size_t n = 1;
    if ((c & 0xE0) == 0xC0) n = 2;
    else if ((c & 0xF0) == 0xE0) n = 3;
    else if ((c & 0xF8) == 0xF0) n = 4;
    if (i + n > d.size()) return 1;
    for (size_t k = 1; k < n; ++k)
        if ((d[i + k] & 0xC0) != 0x80) return 1;
    return n;
}

// A rough "does this look like text" test over the whole file.
static bool looks_text(const Bytes &d) {
    if (d.empty()) return true;
    size_t good = 0, total = 0;
    for (size_t i = 0; i < d.size();) {
        unsigned char c = d[i];
        size_t n = utf8_unit(d, i);
        if (c == 0) return false;
        if (n == 1 && (c < 0x20 ? is_ws(c) : true)) good++;
        else if (n > 1) good++;
        total++;
        i += n;
    }
    return total && (double)good / (double)total > 0.96;
}

static Probe probe(const Bytes &d) {
    Probe p;
    const size_t sz = d.size();

    if (starts_with(d, "\x89PNG\r\n\x1a\n", 8)) {
        p.kind = "PNG";
        // signature + IHDR chunk (4 len + 4 type + 13 data + 4 crc)
        p.header = 33;
    } else if (starts_with(d, "\xFF\xD8\xFF", 3)) {
        p.kind = "JPEG";
        // keep everything up to and including the SOS segment header
        size_t i = 2;
        p.header = std::min<size_t>(sz, 4);
        while (i + 4 <= sz) {
            if (d[i] != 0xFF) { ++i; continue; }
            uint8_t m = d[i + 1];
            if (m == 0xFF) { ++i; continue; }
            if (m == 0xD8 || m == 0x01 || (m >= 0xD0 && m <= 0xD7)) { i += 2; continue; }
            size_t len = ((size_t)d[i + 2] << 8) | d[i + 3];
            if (m == 0xDA) {
                p.header = std::min(sz, i + 2 + len);
                break;
            }
            if (len < 2) break;
            i += 2 + len;
        }
    } else if (starts_with(d, "GIF87a", 6) || starts_with(d, "GIF89a", 6)) {
        p.kind = "GIF";
        p.header = 13; // sig + logical screen descriptor
    } else if (starts_with(d, "%PDF-", 5)) {
        p.kind = "PDF";
        size_t e = 5;
        while (e < sz && d[e] != '\n' && e < 64) ++e;
        if (e < sz) ++e;
        p.header = e; // first line only
    } else if (starts_with(d, "PK\x03\x04", 4)) {
        p.kind = "ZIP";
        p.header = 4;
        if (sz >= 30) {
            size_t nlen = (size_t)d[26] | ((size_t)d[27] << 8);
            size_t elen = (size_t)d[28] | ((size_t)d[29] << 8);
            p.header = std::min<size_t>(sz, 30 + nlen + elen);
        }
    } else if (starts_with(d, "\x7F" "ELF", 4)) {
        p.kind = "ELF";
        p.header = 64;
    } else if (starts_with(d, "\x1F\x8B", 2)) {
        p.kind = "gzip";
        p.header = 10;
    } else if (starts_with(d, "BM", 2) && sz >= 54) {
        p.kind = "BMP";
        p.header = 54;
    } else if (starts_with(d, "RIFF", 4) && sz >= 12 && std::memcmp(d.data() + 8, "WEBP", 4) == 0) {
        p.kind = "WebP";
        p.header = 12;
    } else if (starts_with(d, "\x00\x00\x01\x00", 4)) {
        p.kind = "ICO";
        p.header = 6;
    } else if (starts_with(d, "ID3", 3)) {
        p.kind = "MP3";
        p.header = 10;
    } else if (starts_with(d, "OggS", 4)) {
        p.kind = "Ogg";
        p.header = 27;
    } else if (starts_with(d, "fLaC", 4)) {
        p.kind = "FLAC";
        p.header = 4;
    } else if (starts_with(d, "\xCA\xFE\xBA\xBE", 4) || starts_with(d, "\xBE\xBA\xFE\xCA", 4) ||
               starts_with(d, "\xCF\xFA\xED\xFE", 4) || starts_with(d, "\xFE\xED\xFA\xCF", 4)) {
        p.kind = "Mach-O/class";
        p.header = 8;
    }

    if (p.kind == "unknown" && looks_text(d)) {
        p.kind = "text";
        p.text = true;
        size_t e = 0;
        while (e < sz && d[e] != '\n') ++e;
        if (e < sz) ++e;                 // include the newline
        if (e == 0) e = std::min<size_t>(sz, 64); // single long line: keep a bit
        p.header = e;
    } else if (p.kind != "unknown") {
        p.text = false;
    } else {
        p.text = looks_text(d);
        p.header = 16;
    }

    if (p.header > sz) p.header = sz;
    return p;
}

// ------------------------------------------------------------- discombobulating

struct Stats {
    size_t header = 0;
    size_t chunks = 0;
    size_t reversed = 0;
    size_t bytes_touched = 0;
    size_t words_shuffled = 0;
    size_t mode_text = 0;
};

// Binary: shuffle random-size chunks, then flip/replace/swap a good share of bytes.
static void scramble_binary(Bytes &body, std::mt19937_64 &rng, Stats &st) {
    const size_t n = body.size();
    if (n == 0) return;

    size_t maxchunk = std::clamp<size_t>(n / 24, 8, 65536);
    size_t minchunk = std::max<size_t>(4, maxchunk / 6);

    std::vector<std::pair<size_t, size_t>> chunks; // offset, len
    for (size_t pos = 0; pos < n;) {
        size_t len = minchunk + (size_t)(rng() % (maxchunk - minchunk + 1));
        if (pos + len > n) len = n - pos;
        chunks.emplace_back(pos, len);
        pos += len;
    }

    std::vector<Bytes> parts;
    parts.reserve(chunks.size());
    for (auto &[off, len] : chunks) {
        parts.emplace_back(body.begin() + (std::ptrdiff_t)off, body.begin() + (std::ptrdiff_t)(off + len));
        // About half the chunks go in backwards, because forward was too predictable.
        if (parts.size() > 1 && (rng() % 2)) {
            std::reverse(parts.back().begin(), parts.back().end());
            st.reversed++;
        }
    }
    // Shuffle like a deck of cards dropped down the stairs.
    std::shuffle(parts.begin(), parts.end(), rng);

    body.clear();
    for (auto &p : parts) body.insert(body.end(), p.begin(), p.end());
    st.chunks = parts.size();

    for (size_t i = 0; i < body.size(); ++i) {
        unsigned r = (unsigned)(rng() % 100);
        if (r < 32) {
            body[i] ^= (uint8_t)(rng() & 0xFF);
            st.bytes_touched++;
        } else if (r < 40) {
            body[i] = (uint8_t)(rng() & 0xFF);
            st.bytes_touched++;
        } else if (r < 58 && i + 1 < body.size()) {
            std::swap(body[i], body[i + 1]);
            st.bytes_touched++;
        }
    }
}

// Text: keep the whitespace skeleton, shuffle the words, jumble letters in each.
static void scramble_text(Bytes &body, std::mt19937_64 &rng, Stats &st) {
    std::string s(body.begin(), body.end());
    std::vector<std::string> gaps, words;
    size_t i = 0;
    gaps.emplace_back();
    while (i < s.size()) {
        bool ws = is_ws((unsigned char)s[i]);
        size_t j = i;
        while (j < s.size() && is_ws((unsigned char)s[j]) == ws) {
            if (ws) ++j;
            else j += utf8_unit(body, j);
        }
        std::string tok = s.substr(i, j - i);
        if (ws) gaps.back() += tok;
        else { words.push_back(tok); gaps.emplace_back(); }
        i = j;
    }
    if (words.empty()) return;

    // Word salad, but at least the punctuation stays where it was left.
    std::shuffle(words.begin(), words.end(), rng);

    for (auto &w : words) {
        Bytes wb(w.begin(), w.end());
        std::vector<std::pair<size_t, size_t>> units;
        for (size_t k = 0; k < wb.size();) {
            size_t u = utf8_unit(wb, k);
            units.emplace_back(k, u);
            k += u;
        }
        if (units.size() >= 2) {
            int swaps = 1 + (int)(rng() % 3);
            for (int t = 0; t < swaps; ++t) {
                size_t a = (size_t)(rng() % units.size());
                size_t b = (size_t)(rng() % units.size());
                if (a != b) {
                    std::swap(units[a], units[b]);
                    st.bytes_touched++;
                }
            }
        }
        std::string out;
        for (auto &[off, len] : units) {
            std::string u = w.substr(off, len);
            if (u.size() == 1 && (rng() % 100) < 35) {
                unsigned char c = (unsigned char)u[0];
                if (std::isalpha(c)) {
                    u[0] = (char)((rng() % 2) ? std::toupper(c) : std::tolower(c));
                    st.bytes_touched++;
                }
            }
            out += u;
        }
        w = out;
    }

    std::string out;
    for (size_t k = 0; k < words.size(); ++k) out += gaps[k] + words[k];
    out += gaps.back();
    if (out.size() < s.size()) out.append(s.size() - out.size(), ' ');
    else if (out.size() > s.size()) out.resize(s.size());
    body.assign(out.begin(), out.end());
    st.words_shuffled = words.size();
}

// --------------------------------------------------------------------- public

bool corrupt_bytes(Bytes &data, const CorruptOptions &opt, std::mt19937_64 &rng, CorruptStats &out) {
    Probe pr = probe(data);
    size_t header = opt.no_header ? 0 : (opt.keep >= 0 ? (size_t)opt.keep : pr.header);
    if (header > data.size()) header = data.size();

    std::string use_mode = opt.mode;
    if (use_mode == "auto") use_mode = pr.text ? "text" : "binary";

    Bytes body(data.begin() + (std::ptrdiff_t)header, data.end());
    Stats st;
    st.header = header;
    if (use_mode == "text") {
        st.mode_text = 1;
        scramble_text(body, rng, st);
    } else {
        scramble_binary(body, rng, st);
    }
    std::copy(body.begin(), body.end(), data.begin() + (std::ptrdiff_t)header);

    out.header = header;
    out.kind = pr.kind;
    out.mode_used = use_mode;
    out.chunks = st.chunks;
    out.reversed = st.reversed;
    out.bytes_touched = st.bytes_touched;
    out.words = st.words_shuffled;
    out.size = data.size();
    return body.size() > 4;
}

bool corrupt_path(const fs::path &p, const CorruptOptions &opt, std::mt19937_64 &rng,
                  CorruptStats &out, std::string &err) {
    Bytes data;
    if (!read_file(p, data)) {
        err = "cannot read";
        return false;
    }
    corrupt_bytes(data, opt, rng, out);
    if (!write_file(p, data)) {
        err = "cannot write";
        return false;
    }
    return true;
}

TreeResult corrupt_tree(const fs::path &root, const CorruptOptions &opt, std::mt19937_64 &rng,
                        TreeCallback cb, void *user, const volatile sig_atomic_t *stop, bool dry) {
    TreeResult r;
    std::error_code ec;
    fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end;
    if (ec) {
        r.failed++;
        return r;
    }

    for (; it != end; it.increment(ec)) {
        if (ec) {
            ec.clear();
            r.skipped++;
            continue;
        }
        if (stop && *stop) {
            r.interrupted = true;
            break;
        }

        std::error_code st_ec;
        fs::file_status ss = it->symlink_status(st_ec);
        if (st_ec) {
            r.skipped++;
            continue;
        }
        if (fs::is_symlink(ss)) { // never write through a symlink
            r.skipped++;
            continue;
        }
        if (!fs::is_regular_file(ss)) continue;

        std::string path = it->path().string();
        if (dry) {
            std::error_code sz_ec;
            uintmax_t sz = fs::file_size(it->path(), sz_ec);
            if (!sz_ec) r.bytes += sz;
            r.files++;
            if (cb) cb(path, true, CorruptStats{}, user);
            continue;
        }

        CorruptStats st;
        std::string err;
        bool ok = corrupt_path(it->path(), opt, rng, st, err);
        if (ok) {
            r.files++;
            r.bytes += st.size;
        } else {
            r.failed++;
        }
        if (cb) cb(path, ok, st, user);
    }
    return r;
}
