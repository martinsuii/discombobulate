// disk.cpp — diskcombobulate: read the disk like fsck, then ruin it like a
// toddler with a permanent marker.
//
// It insists on a block device (or, with --file, a regular file for testing),
// refuses anything mounted or held by device-mapper/md, explains in detail what
// it is about to annihilate, then asks four separate times.
//
// TODO: teach it to feel remorse. (Low priority, probably wontfix.)

#include "disk.hpp"
#include "corrupt.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <atomic>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <random>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <unistd.h>

#if defined(__linux__)
#include <linux/fs.h>
#endif

namespace {

const char *C_R = "";
const char *C_B = "";
const char *C_D = "";
const char *C_RED = "";
const char *C_YEL = "";

static void init_color() {
    const char *nc = std::getenv("NO_COLOR");
    if (nc || !isatty(STDOUT_FILENO)) return;
    C_R = "\033[0m";
    C_B = "\033[1m";
    C_D = "\033[2m";
    C_RED = "\033[31m";
    C_YEL = "\033[33m";
}

static std::string human(uint64_t n) {
    static const char *u[] = {"B", "KiB", "MiB", "GiB", "TiB", "PiB"};
    double v = (double)n;
    int i = 0;
    while (v >= 1024.0 && i < 5) { v /= 1024.0; ++i; }
    char buf[64];
    if (i == 0) snprintf(buf, sizeof buf, "%llu B", (unsigned long long)n);
    else snprintf(buf, sizeof buf, "%.1f %s", v, u[i]);
    return buf;
}

static std::string trim(const std::string &s) {
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a])) ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1])) --b;
    return s.substr(a, b - a);
}

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t le64(const uint8_t *p) {
    return (uint64_t)le32(p) | ((uint64_t)le32(p + 4) << 32);
}

static bool pread_all(int fd, uint64_t off, void *buf, size_t len) {
    uint8_t *p = (uint8_t *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = pread(fd, p + done, len - done, (off_t)(off + done));
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        done += (size_t)n;
    }
    return true;
}

static bool read_small_file(const std::string &path, std::string &out) {
    std::ifstream f(path);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

static std::string canon(const std::string &p) {
    char buf[4096];
    if (realpath(p.c_str(), buf)) return buf;
    return p;
}

// --------------------------------------------------------------- filesystems

struct FsGuess {
    std::string name;
    std::string label;
};

static FsGuess detect_fs(const uint8_t *b, size_t len) {
    FsGuess g;
    auto has = [&](size_t off, const char *sig, size_t n) {
        return off + n <= len && std::memcmp(b + off, sig, n) == 0;
    };
    if (len > 1081 && b[1080] == 0x53 && b[1081] == 0xEF) {
        // ext superblock lives at 1024, magic at +0x38 (=1080)
        uint32_t compat = le32(b + 1024 + 0x5C);
        uint32_t incompat = le32(b + 1024 + 0x60);
        g.name = (incompat & 0x40) ? "ext4" : (compat & 0x4) ? "ext3" : "ext2";
        if (len >= 1024 + 0x78 + 16) {
            char lab[17];
            std::memcpy(lab, b + 1024 + 0x78, 16);
            lab[16] = 0;
            g.label = trim(lab);
        }
        return g;
    }
    if (has(0, "XFSB", 4)) { g.name = "xfs"; return g; }
    if (len >= 0x10048 && std::memcmp(b + 0x10040, "_BHRfS_M", 8) == 0) { g.name = "btrfs"; return g; }
    if (has(0, "LUKS\xBA\xBE", 6)) {
        g.name = (len > 8 && b[6] == 2) ? "LUKS2 (encrypted)" : "LUKS (encrypted)";
        return g;
    }
    if (has(3, "NTFS    ", 8)) { g.name = "ntfs"; return g; }
    if (has(3, "EXFAT   ", 8)) { g.name = "exfat"; return g; }
    if (has(54, "FAT12", 5) || has(54, "FAT16", 5)) { g.name = "fat"; return g; }
    if (has(82, "FAT32", 5)) { g.name = "fat32"; return g; }
    if (has(0x8001, "CD001", 5)) { g.name = "iso9660"; return g; }
    if (len > 32 && std::memcmp(b + 32, "NXSB", 4) == 0) { g.name = "apfs"; return g; }
    if (len > 4086 && std::memcmp(b + 4086, "SWAPSPACE2", 10) == 0) { g.name = "swap"; return g; }
    if (len > 516 && std::memcmp(b + 512, "SWAPSPACE2", 10) == 0) { g.name = "swap"; return g; }
    if (len > 0x1FE && b[0x1FE] == 0x55 && b[0x1FF] == 0xAA) {
        if ((b[0] == 0xEB || b[0] == 0xE9) && len > 90) { g.name = "fat"; return g; }
    }
    return g;
}

// ---------------------------------------------------------------- inspection

struct Part {
    unsigned index = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
    std::string type; // "linux", "swap", "efi", ...
    std::string fs;
    std::string label;
    std::string device;
};

struct DiskInfo {
    std::string path;
    std::string real;
    bool is_block = false;
    uint64_t size = 0;
    std::string model, serial;
    std::string rotation;
    std::string table = "none";
    std::vector<Part> parts;
    std::vector<std::string> mounts;
    std::vector<std::string> swaps;
    std::vector<std::string> holders;
    bool busy = false;
    double density = -1;
};

static std::string mbr_type(uint8_t t) {
    switch (t) {
        case 0x83: return "linux";
        case 0x82: return "swap";
        case 0x07: return "ntfs/exfat";
        case 0x0B: case 0x0C: return "fat32";
        case 0xEF: return "efi";
        case 0xFD: return "raid";
        case 0x8E: return "lvm";
        case 0xAF: return "hfs";
        case 0x05: case 0x0F: return "extended";
        default: break;
    }
    char b[16];
    snprintf(b, sizeof b, "0x%02X", t);
    return b;
}

static std::string utf16le_str(const uint8_t *p, size_t bytes) {
    std::string out;
    for (size_t i = 0; i + 1 < bytes; i += 2) {
        uint16_t c = (uint16_t)(p[i] | (p[i + 1] << 8));
        if (c == 0) break;
        out += (c < 0x80) ? (char)c : '?';
    }
    return trim(out);
}

static void inspect_table(int fd, DiskInfo &d) {
    uint8_t sec[512];
    if (!pread_all(fd, 0, sec, sizeof sec)) return;

    bool mbr = sec[0x1FE] == 0x55 && sec[0x1FF] == 0xAA;
    if (mbr) {
        d.table = "MBR";
        for (int i = 0; i < 4; ++i) {
            const uint8_t *e = sec + 446 + i * 16;
            uint8_t type = e[4];
            uint32_t lba = le32(e + 8), cnt = le32(e + 12);
            if (!type || !cnt) continue;
            Part p;
            p.index = (unsigned)d.parts.size() + 1;
            p.offset = (uint64_t)lba * 512;
            p.size = (uint64_t)cnt * 512;
            p.type = mbr_type(type);
            d.parts.push_back(p);
        }
    }

    uint8_t gpt[512];
    if (pread_all(fd, 512, gpt, sizeof gpt) && std::memcmp(gpt, "EFI PART", 8) == 0) {
        d.table = "GPT";
        d.parts.clear();
        uint64_t ent_lba = le64(gpt + 72);
        uint32_t count = le32(gpt + 80);
        uint32_t esize = le32(gpt + 84);
        if (esize < 128 || esize > 4096 || count > 256) return;
        std::vector<uint8_t> ents((size_t)esize * count);
        if (!pread_all(fd, ent_lba * 512, ents.data(), ents.size())) return;
        for (uint32_t i = 0; i < count; ++i) {
            const uint8_t *e = ents.data() + (size_t)i * esize;
            bool used = false;
            for (int k = 0; k < 16; ++k) used |= e[k] != 0;
            if (!used) continue;
            Part p;
            p.index = i + 1;
            p.offset = le64(e + 32) * 512;
            uint64_t last = le64(e + 40) * 512 + 511;
            p.size = last >= p.offset ? last - p.offset : 0;
            p.label = utf16le_str(e + 56, 72);
            p.type = "gpt";
            d.parts.push_back(p);
        }
    }

    for (auto &p : d.parts) {
        uint8_t buf[0x10060];
        size_t want = std::min<size_t>(sizeof buf, p.size ? p.size : sizeof buf);
        if (want < 4096) want = std::min<uint64_t>(sizeof buf, 4096);
        if (pread_all(fd, p.offset, buf, want)) {
            FsGuess g = detect_fs(buf, want);
            p.fs = g.name;
            if (p.label.empty()) p.label = g.label;
        }
        if (p.type == "gpt" && p.fs.empty()) p.type = "unknown";
    }
}

static void inspect_mounts(DiskInfo &d) {
    auto scan = [&](const char *file, std::vector<std::string> &out) {
        std::ifstream f(file);
        std::string line;
        while (std::getline(f, line)) {
            std::istringstream is(line);
            std::string dev;
            is >> dev;
            if (dev.rfind("/dev/", 0) == 0) out.push_back(dev);
        }
    };
    scan("/proc/mounts", d.mounts);
    scan("/proc/swaps", d.swaps);
}

static void inspect_sysfs(DiskInfo &d) {
    std::string name = d.real;
    size_t slash = name.find_last_of('/');
    if (slash != std::string::npos) name = name.substr(slash + 1);

    auto read1 = [](const std::string &p) {
        std::string s;
        read_small_file(p, s);
        return trim(s);
    };

    std::vector<std::string> bases = {"/sys/class/block/" + name + "/"};
    // partitions report under their parent disk too
    if (!name.empty() && std::isdigit((unsigned char)name.back())) {
        std::string parent = name;
        while (!parent.empty() && (std::isdigit((unsigned char)parent.back()) || parent.back() == 'p'))
            parent.pop_back();
        if (!parent.empty() && parent != name) bases.push_back("/sys/class/block/" + parent + "/");
    }
    for (const auto &b : bases) {
        if (d.model.empty()) d.model = read1(b + "device/model");
        if (d.serial.empty()) d.serial = read1(b + "device/serial");
        if (d.serial.empty()) d.serial = read1(b + "serial");
        std::string rot = read1(b + "queue/rotational");
        if (!rot.empty() && d.rotation.empty()) d.rotation = rot == "1" ? "spinning" : "solid state";
        // holders = device-mapper / md layers stacked on top
        std::string holders_dir = b + "holders";
        std::ifstream h(holders_dir);
        if (h) {
            std::string entry;
            while (h >> entry) d.holders.push_back(entry);
        }
    }
}

static void compute_density(int fd, DiskInfo &d) {
    if (d.size == 0) return;
    const size_t blk = 4096;
    const int samples = 48;
    uint64_t step = std::max<uint64_t>(blk, d.size / samples);
    uint8_t buf[blk];
    uint64_t nz = 0, total = 0;
    for (int i = 0; i < samples; ++i) {
        uint64_t off = (uint64_t)i * step;
        if (off + blk > d.size) off = d.size > blk ? d.size - blk : 0;
        if (!pread_all(fd, off, buf, blk)) continue;
        for (size_t k = 0; k < blk; ++k) nz += buf[k] != 0;
        total += blk;
    }
    if (total) d.density = (double)nz / (double)total;
}

static bool inspect(const std::string &path, DiskInfo &d, std::string &err) {
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
        err = std::string("cannot stat: ") + std::strerror(errno);
        return false;
    }
    if (S_ISDIR(st.st_mode)) {
        err = "that is a directory";
        return false;
    }
    d.path = path;
    d.real = canon(path);
    d.is_block = S_ISBLK(st.st_mode);

    int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        err = std::string("cannot open: ") + std::strerror(errno);
        return false;
    }

    if (d.is_block) {
#if defined(__linux__)
        unsigned long long sz = 0;
        if (ioctl(fd, BLKGETSIZE64, &sz) == 0) d.size = sz;
#endif
    } else {
        off_t end = lseek(fd, 0, SEEK_END);
        if (end > 0) d.size = (uint64_t)end;
    }
    if (d.size == 0) { close(fd); err = "size is zero"; return false; }

    inspect_sysfs(d);
    inspect_mounts(d);

    for (const auto &m : d.mounts) {
        if (canon(m) == d.real) { d.busy = true; break; }
        std::string c = canon(m);
        if (c.rfind(d.real, 0) == 0 && !d.real.empty()) {
            char next = c.size() > d.real.size() ? c[d.real.size()] : 0;
            if (std::isdigit((unsigned char)next) || next == 'p') d.busy = true;
        }
    }
    for (const auto &s : d.swaps)
        if (canon(s) == d.real) d.busy = true;
    if (!d.holders.empty()) d.busy = true;

    inspect_table(fd, d);
    compute_density(fd, d);
    close(fd);
    return true;
}

// ------------------------------------------------------------------ printing

static void print_report(const DiskInfo &d) {
    std::cout << C_B << d.path << C_R << "  " << C_D << "(" << human(d.size) << ", "
              << (d.is_block ? "block device" : "regular file") << ")" << C_R << "\n";
    if (!d.model.empty()) std::cout << "  model      : " << d.model << "\n";
    if (!d.serial.empty()) std::cout << "  serial     : " << d.serial << "\n";
    if (!d.rotation.empty()) std::cout << "  media      : " << d.rotation << "\n";
    std::cout << "  mounted    : ";
    if (d.busy) {
        std::cout << C_RED << "YES" << C_R << "  ";
        for (size_t i = 0; i < d.mounts.size() && i < 4; ++i) std::cout << d.mounts[i] << " ";
        for (size_t i = 0; i < d.holders.size() && i < 4; ++i) std::cout << "holder:" << d.holders[i] << " ";
        std::cout << "\n";
    } else {
        std::cout << "no\n";
    }

    std::cout << "  table      : " << d.table << "\n";
    if (!d.parts.empty()) {
        std::cout << "  partitions :\n";
        for (const auto &p : d.parts) {
            std::cout << "    #" << p.index << "  " << human(p.size) << "  "
                      << (p.fs.empty() ? "unformatted" : p.fs);
            if (!p.type.empty() && p.type != "gpt" && p.type != "unknown") std::cout << " [" << p.type << "]";
            if (!p.label.empty()) std::cout << "  \"" << p.label << "\"";
            std::cout << "\n";
        }
    } else {
        std::cout << "  partitions : none (no partition table)\n";
    }

    if (d.density >= 0) {
        std::cout << "  content    : ~" << (int)(d.density * 100.0 + 0.5)
                  << "% of sampled bytes are non-zero\n";
    }

    // the fsck-but-a-villain verdict
    int fs_count = 0;
    for (const auto &p : d.parts) if (!p.fs.empty()) fs_count++;
    std::cout << "  verdict    : ";
    if (d.busy) std::cout << C_RED << "in use — refusing to touch this without a fight" << C_R << "\n";
    else if (fs_count)
        std::printf("%d filesystem(s) and roughly %.1f%% of the disk currently hold something "
                    "someone might miss\n",
                    fs_count, (d.density < 0 ? 0 : d.density) * 100);
    else if (d.density > 0.01)
        std::cout << "no recognisable filesystem, but the disk is full of something\n";
    else
        std::cout << "looks empty-ish; no filesystem signatures found\n";
    std::cout << "\n";
}

// ------------------------------------------------------------------- prompts

static bool ask_yn(const std::string &prompt) {
    std::cout << prompt << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) return false;
    std::string t = trim(line);
    for (auto &c : t) c = (char)std::tolower((unsigned char)c);
    return t == "y" || t == "yes";
}

// Typing the magic word is a spelling test. Typing "destroy" is a commitment.
static bool ask_exact(const std::string &prompt, const std::string &want) {
    std::cout << prompt << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) return false;
    return trim(line) == want;
}

static bool ask_one_of(const std::string &prompt, const std::string &a, const std::string &b) {
    std::cout << prompt << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) return false;
    std::string t = trim(line);
    return t == a || t == b;
}

// --------------------------------------------------------------------- wipe

volatile sig_atomic_t g_stop = 0;
// Ctrl-C: the only mercy this program knows.
static void on_sigint(int) { g_stop = 1; }

static bool urandom_bytes(uint8_t *buf, size_t n) {
    static int ur = -1;
    if (ur < 0) ur = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    if (ur < 0) return false;
    size_t done = 0;
    while (done < n) {
        ssize_t r = read(ur, buf + done, n - done);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        done += (size_t)r;
    }
    return true;
}

// xoshiro256** — /dev/urandom once for the seed, then all the bytes we need
// in-process. Reading 8 MiB at a time from /dev/urandom per chunk was the
// first thing to fall over on slow/entropy-poor systems.
// Think of /dev/urandom as the responsible adult and xoshiro as the toddler
// with the permanent marker. We only need the adult once.
struct Xoshiro {
    uint64_t s[4] = {0, 0, 0, 0};
    static uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
    uint64_t next() {
        uint64_t result = rotl(s[1] * 5, 7) * 9;
        uint64_t t = s[1] << 17;
        s[2] ^= s[0];
        s[3] ^= s[1];
        s[1] ^= s[2];
        s[0] ^= s[3];
        s[2] ^= t;
        s[3] = rotl(s[3], 45);
        return result;
    }
    void seed() {
        if (!urandom_bytes((uint8_t *)s, sizeof s)) {
            uint64_t x = (uint64_t)std::chrono::steady_clock::now().time_since_epoch().count() ^
                         ((uint64_t)getpid() << 32) ^ (uintptr_t)&s;
            for (int i = 0; i < 4; ++i) {
                x ^= x << 13;
                x ^= x >> 7;
                x ^= x << 17;
                s[i] = x;
            }
        }
        if (!(s[0] | s[1] | s[2] | s[3])) s[0] = 0x9E3779B97F4A7C15ULL;
    }
    // Deterministic seed for worker threads (splitmix64).
    void seed(uint64_t x) {
        for (int i = 0; i < 4; ++i) {
            x += 0x9E3779B97F4A7C15ULL;
            uint64_t z = x;
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            s[i] = z ^ (z >> 31);
        }
        if (!(s[0] | s[1] | s[2] | s[3])) s[0] = 0x9E3779B97F4A7C15ULL;
    }
};

static void rng_fill(Xoshiro &r, uint8_t *dst, size_t n) {
    size_t i = 0;
    for (; i + 8 <= n; i += 8) {
        uint64_t v = r.next();
        std::memcpy(dst + i, &v, 8);
    }
    if (i < n) {
        uint64_t v = r.next();
        std::memcpy(dst + i, &v, n - i);
    }
}

static bool write_all(int fd, const uint8_t *buf, size_t n, uint64_t off) {
    size_t done = 0;
    while (done < n) {
        ssize_t w = pwrite(fd, buf + done, n - done, (off_t)(off + done));
        if (w < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (w == 0) return false;
        done += (size_t)w;
    }
    return true;
}

// One worker thread writes one contiguous shard. Disjoint offsets on the same
// fd are safe with pwrite, and on NVMe the queues are what make it fast.
struct WipeState {
    int fd = -1;
    size_t chunk = 8u << 20;
    std::atomic<uint64_t> written{0};
    std::atomic<bool> io_error{false};
    std::atomic<bool> direct_rejected{false};
    std::atomic<int> active{0};
};

struct WipeJob {
    WipeState *st = nullptr;
    uint64_t begin = 0, end = 0, seed = 0;
};

static void wipe_worker(WipeJob job) {
    uint8_t *buf = nullptr;
    if (posix_memalign((void **)&buf, 4096, job.st->chunk) != 0 || !buf) {
        job.st->io_error = true;
        job.st->active.fetch_sub(1);
        return;
    }
    Xoshiro rng;
    rng.seed(job.seed);
    for (uint64_t off = job.begin; off < job.end;) {
        if (g_stop || job.st->io_error) break;
        size_t n = (size_t)std::min<uint64_t>(job.st->chunk, job.end - off);
        rng_fill(rng, buf, n);
        if (!write_all(job.st->fd, buf, n, off)) {
            if (errno == EINVAL || errno == EOPNOTSUPP || errno == ENOTSUP)
                job.st->direct_rejected = true;
            else
                job.st->io_error = true;
            break;
        }
        job.st->written.fetch_add(n, std::memory_order_relaxed);
        off += n;
    }
    std::free(buf);
    job.st->active.fetch_sub(1);
}

// ---------------------------------------------------------------------- main

// --------------------------------------------------- mount-and-corrupt mode
// "Just the files": mount each filesystem read-write under /run/media and run
// the ordinary discombobulate over every regular file inside it.

static int run_cmd(const std::vector<std::string> &args) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (const auto &a : args) argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static bool path_exists(const std::string &p) {
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

static bool is_partition_path(const std::string &real) {
    std::string n = real.substr(real.find_last_of('/') + 1);
    return path_exists("/sys/class/block/" + n + "/partition");
}

static std::string partition_device(const std::string &disk, unsigned index) {
    if (!disk.empty() && std::isdigit((unsigned char)disk.back()))
        return disk + "p" + std::to_string(index);
    return disk + std::to_string(index);
}

struct MountTarget {
    std::string dev, fs, label;
    unsigned index = 0;
};

static std::vector<MountTarget> mount_targets(const DiskInfo &d) {
    std::vector<MountTarget> out;
    if (is_partition_path(d.real) || d.parts.empty()) {
        out.push_back({d.real, "", "", 0});
        return out;
    }
    for (const auto &p : d.parts) {
        if (p.fs == "swap" || p.fs == "iso9660" || p.fs.rfind("LUKS", 0) == 0) continue;
        std::string dev = partition_device(d.real, p.index);
        if (!path_exists(dev)) continue;
        out.push_back({dev, p.fs, p.label, p.index});
    }
    return out;
}

static std::string make_mount_base() {
    std::error_code ec;
    std::string base = "/run/media/discombobulate-" + std::to_string(getpid());
    std::filesystem::create_directories(base, ec);
    if (!ec) return base;
    base = "/tmp/discombobulate-" + std::to_string(getpid());
    std::filesystem::create_directories(base, ec);
    return ec ? std::string() : base;
}

static bool do_mount(const std::string &dev, const std::string &mp, bool ro) {
    return run_cmd({"mount", "-o", ro ? "ro,noatime" : "rw,noatime", dev, mp}) == 0;
}

static void do_umount(const std::string &mp) {
    sync();
    if (run_cmd({"umount", mp}) != 0) run_cmd({"umount", "-l", mp});
}

struct TreeProgress {
    uint64_t files = 0;
    uint64_t bytes = 0;
    std::chrono::steady_clock::time_point last = std::chrono::steady_clock::now();
};

static void tree_progress_cb(const std::string &path, bool ok, const CorruptStats &st, void *user) {
    auto *p = (TreeProgress *)user;
    p->files++;
    if (ok) p->bytes += st.size;
    auto now = std::chrono::steady_clock::now();
    if (isatty(STDOUT_FILENO) && std::chrono::duration<double>(now - p->last).count() > 0.1) {
        p->last = now;
        std::string shown = path;
        if (shown.size() > 46) shown = "…" + shown.substr(shown.size() - 45);
        std::printf("\r  %llu file(s), %s  %-48s", (unsigned long long)p->files,
                    human(p->bytes).c_str(), shown.c_str());
        std::fflush(stdout);
    }
}

static int run_files_mode(const DiskInfo &d, const DiskOptions &opt, bool dry) {
    (void)opt;
    auto targets = mount_targets(d);
    if (targets.empty()) {
        std::cerr << C_RED << "error:" << C_R << " no mountable partitions found on " << d.real
                  << " (LUKS and swap are skipped)\n";
        return 3;
    }
    std::string base = make_mount_base();
    if (base.empty()) {
        std::cerr << C_RED << "error:" << C_R << " cannot create a mount point under /run/media or /tmp\n";
        return 3;
    }

    CorruptOptions co;
    co.mode = "auto";
    co.keep = -1;

    std::mt19937_64 rng(std::random_device{}());
    uint64_t files = 0, bytes = 0, failed = 0;
    int mounted = 0;

    for (const auto &t : targets) {
        std::string mp = base + "/" + (t.index ? std::to_string(t.index) : std::string("dev"));
        std::error_code ec;
        std::filesystem::create_directories(mp, ec);
        if (ec) {
            std::cerr << C_YEL << "  skip:" << C_R << " cannot create " << mp << "\n";
            continue;
        }

        std::cout << "  mounting   : " << t.dev << (t.fs.empty() ? "" : " (" + t.fs + ")")
                  << " -> " << mp << (dry ? " read-only" : "") << "\n";
        if (!do_mount(t.dev, mp, dry)) {
            std::cerr << C_RED << "  mount failed:" << C_R << " " << t.dev << "\n";
            std::filesystem::remove(mp, ec);
            continue;
        }
        mounted++;

        TreeProgress prog;
        TreeResult r = corrupt_tree(mp, co, rng, tree_progress_cb, &prog, &g_stop, dry);
        if (isatty(STDOUT_FILENO)) std::printf("\n");
        files += r.files;
        bytes += r.bytes;
        failed += r.failed;

        do_umount(mp);
        std::filesystem::remove(mp, ec);

        std::cout << "  " << (dry ? "found" : "discombobulated") << " " << r.files << " file(s), "
                  << human(r.bytes) << " on " << t.dev;
        if (r.failed) std::cout << "  (" << r.failed << " failed)";
        std::cout << "\n";
        if (r.interrupted) {
            std::cout << C_YEL << "  interrupted; unmounted cleanly.\n" << C_R;
            break;
        }
    }

    std::error_code ec;
    std::filesystem::remove(base, ec);

    if (mounted == 0) {
        std::cerr << C_RED << "error:" << C_R << " could not mount anything; nothing was changed\n";
        return 3;
    }

    if (dry) {
        std::cout << C_D << "  dry run: would discombobulate " << files << " file(s), " << human(bytes)
                  << C_R << "\n";
    } else {
        std::cout << C_B << "  files-only done." << C_R << "  " << files << " file(s), " << human(bytes)
                  << " rewritten";
        if (failed) std::cout << ", " << failed << " failure(s)";
        std::cout << ".\n" << C_D
                  << "  partition table: untouched. filesystem headers: untouched. files: discombobulated.\n"
                  << C_R;
    }
    return 0;
}

} // namespace

int run_diskcombobulate(const std::string &path, const DiskOptions &opt) {
    init_color();

    DiskInfo d;
    std::string err;
    if (!inspect(path, d, err)) {
        std::cerr << C_RED << "error:" << C_R << " " << path << ": " << err << "\n";
        return 2;
    }

    print_report(d);

    // ------------------------------------------------------------------ checks
    if (!d.is_block && !opt.allow_file) {
        std::cerr << C_RED << "refusing:" << C_R << " " << path
                  << " is not a block device. If you really mean this regular file, pass --file.\n";
        return 3;
    }
    if (d.busy) {
        std::cerr << C_RED << "refusing:" << C_R << " something is mounted or stacked on " << d.real
                  << ". Unmount it first; I am not fighting the kernel.\n";
        return 3;
    }
    if (opt.allow_file && !d.is_block) {
        std::cout << C_YEL << "  note:" << C_R << " " << path
                  << " is a regular file, not a device. Wiping it anyway because you said --file.\n\n";
    }
    if (opt.passes < 1 || opt.passes > 7) {
        std::cerr << C_RED << "error:" << C_R << " --passes must be 1..7\n";
        return 2;
    }

    // -------------------------------------------------- scope: what should go?
    int scope = opt.scope;
    if (scope == 0) {
        if (opt.force || opt.dry_run || !isatty(STDIN_FILENO)) {
            scope = 1; // non-interactive default: the lot
        } else {
            std::cout << "  What should go?\n"
                      << "    1) the whole disk  — partition table, filesystems, everything\n"
                      << "    2) just the files   — mount each filesystem and discombobulate the files\n"
                      << "  choose [1/2, empty aborts]: " << std::flush;
            std::string line;
            if (!std::getline(std::cin, line)) {
                std::cout << "\n" << C_D << "  aborted, nothing written.\n" << C_R;
                return 0;
            }
            std::string t = trim(line);
            for (auto &c : t) c = (char)std::tolower((unsigned char)c);
            if (t == "2" || t == "files" || t == "just the files") scope = 2;
            else if (t == "1" || t == "whole" || t == "disk" || t == "whole disk") scope = 1;
            else {
                std::cout << C_D << "  no valid choice. aborted, nothing written.\n" << C_R;
                return 0;
            }
            std::cout << "\n";
        }
    }

    uint64_t bytes = d.size * (uint64_t)opt.passes;
    std::cout << "  scope      : "
              << (scope == 2 ? "just the files — mount, then discombobulate every file" : "the whole disk")
              << "\n";
    if (scope == 2) {
        std::cout << "  plan       : mount each filesystem read-write and run the normal "
                     "discombobulate on every file\n\n";
    } else {
        std::cout << "  plan       : " << opt.passes << " random pass(es), " << human(bytes)
                  << " written, then the partition table is gone too\n\n";
    }

    if (opt.dry_run) {
        if (scope == 2) return run_files_mode(d, opt, true);
        std::cout << C_D << "  dry run, nothing written";
        if (opt.scope == 0)
            std::cout << "  (scope defaulted to the whole disk; use --files-only for file mode)";
        std::cout << C_R << "\n";
        return 0;
    }

    // ---------------------------------------------------------------- warnings
    if (!opt.force) {
        std::cout << C_RED << C_B << "  WARNING 1/4" << C_R << "  "
                  << (scope == 2 ? "Every file on " : "Everything on ") << C_B << path << C_R
                  << " will be overwritten with random bytes.\n"
                  << "               There is no undo. No backup. No recovery service. No god.\n";
        if (scope == 2)
            std::cout << "               (the partition table stays; every file gets the normal treatment)\n";
        if (!ask_yn("               Continue? [y/N] ")) {
            std::cout << C_D << "  aborted. " << path << " is fine.\n" << C_R;
            return 0;
        }

        std::cout << "\n" << C_RED << C_B << "  WARNING 2/4" << C_R << "  What is about to die:\n";
        if (d.parts.empty()) std::cout << "               the entire raw device, table and all\n";
        for (const auto &p : d.parts) {
            std::cout << "               partition #" << p.index << "  " << human(p.size) << "  "
                      << (p.fs.empty() ? "unformatted" : p.fs);
            if (!p.label.empty()) std::cout << " \"" << p.label << "\"";
            std::cout << "\n";
        }
        if (d.density >= 0)
            std::printf("               %.1f%% of sampled bytes currently hold data\n", d.density * 100);
        if (scope == 2)
            std::cout << "               files on each filesystem above will be rewritten in place\n";
        if (!ask_yn("               Still sure? [y/N] ")) {
            std::cout << C_D << "  aborted. " << path << " is fine.\n" << C_R;
            return 0;
        }

        std::cout << "\n" << C_RED << C_B << "  WARNING 3/4" << C_R
                  << "  Prove you know which disk this is. Type it exactly:\n";
        std::cout << "               " << d.real << "\n";
        if (!ask_one_of("               > ", d.real, d.path)) {
            std::cout << C_D << "  wrong or empty. aborted, nothing written.\n" << C_R;
            return 0;
        }

        std::cout << "\n" << C_RED << C_B << "  WARNING 4/4" << C_R
                  << "  Last one. Type " << C_B << "OBLITERATE" << C_R << " in capitals to start wiping:\n";
        if (!ask_exact("               > ", "OBLITERATE")) {
            std::cout << C_D << "  aborted, nothing written.\n" << C_R;
            return 0;
        }
    } else {
        std::cout << C_YEL << "  all four warnings skipped (--force).\n" << C_R;
    }

    // -------------------------------------------------------------------- wipe
    if (scope == 2) return run_files_mode(d, opt, false);

    // Prefer O_DIRECT: buffered writes let dirty pages pile up until the kernel
    // throttles the writer, which is exactly the "fast for a while, then crawls"
    // behaviour. If the device or filesystem refuses, fall back to buffered.
    auto open_dev = [&](bool dir) {
        return open(path.c_str(), O_WRONLY | O_EXCL | O_CLOEXEC | (dir ? O_DIRECT : 0));
    };
    bool direct = std::getenv("DISCO_BUFFERED") == nullptr;
    int fd = direct ? open_dev(true) : -1;
    if (fd < 0) {
        direct = false;
        fd = open_dev(false);
    }
    if (fd < 0) {
        std::cerr << C_RED << "error:" << C_R << " cannot open for writing: " << std::strerror(errno) << "\n";
        if (errno == EBUSY)
            std::cerr << "       (EBUSY usually means it is mounted or otherwise in use)\n";
        return 3;
    }

    // re-check size, in case the device was swapped under us
    uint64_t size = d.size;
#if defined(__linux__)
    if (d.is_block) {
        unsigned long long sz = 0;
        if (ioctl(fd, BLKGETSIZE64, &sz) == 0 && sz > 0) size = sz;
    }
#endif

    const size_t MAX_CHUNK = 32u << 20;
    unsigned hw = std::thread::hardware_concurrency();
    if (hw == 0) hw = 2;
    size_t want_threads = opt.threads > 0
                              ? (size_t)opt.threads
                              : (d.rotation == "spinning" ? 1 : std::min<size_t>(4, hw));
    want_threads = std::clamp<size_t>(want_threads, 1, 32);

    size_t chunk = MAX_CHUNK / want_threads;
    chunk = std::clamp<size_t>(chunk, 4u << 20, MAX_CHUNK) & ~(size_t)4095;

    // O_DIRECT needs 4096-aligned offsets/lengths; the last few bytes of a device
    // that isn't a multiple of 4096 go through a second, buffered descriptor.
    uint64_t body = direct ? (size & ~(uint64_t)4095) : size;
    int tail_fd = (direct && body < size) ? open(path.c_str(), O_WRONLY | O_CLOEXEC) : -1;

    struct sigaction sa, old_int, old_term;
    std::memset(&sa, 0, sizeof sa);
    sa.sa_handler = on_sigint;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, &old_int);
    sigaction(SIGTERM, &sa, &old_term);

    // Probe O_DIRECT with one aligned 4 KiB write instead of discovering halfway
    // through that the filesystem rejects it. Offset 0 is fair game: it is either
    // about to be wiped or is in the snapshot that gets restored.
    // Yes, we test whether writing works by writing. Very scientific.
    if (direct && body >= 4096) {
        alignas(4096) uint8_t probe[4096];
        Xoshiro pr;
        pr.seed();
        rng_fill(pr, probe, sizeof probe);
        if (!write_all(fd, probe, sizeof probe, 0)) {
            if (errno == EINVAL || errno == EOPNOTSUPP || errno == ENOTSUP) {
                close(fd);
                direct = false;
                body = size;
                fd = open_dev(false);
                if (fd < 0) {
                    std::cerr << C_RED << "error:" << C_R << " cannot reopen: " << std::strerror(errno) << "\n";
                    return 3;
                }
                tail_fd = -1;
            } else {
                std::cerr << C_RED << "error:" << C_R << " write probe failed: " << std::strerror(errno) << "\n";
                close(fd);
                return 4;
            }
        }
    }

    std::cout << "  io mode    : " << (direct ? "O_DIRECT (page cache bypassed)" : "buffered")
              << C_D << "  " << want_threads << " thread(s) × " << human(chunk) << " writes" << C_R << "\n";

    uint64_t total_written = 0;
    auto t0 = std::chrono::steady_clock::now();
    bool io_error = false;
    int pass_used = 0;
    std::mt19937_64 seed_src(std::random_device{}());

    std::cout << "\n";
    int pass = 1;
    while (pass <= opt.passes && !g_stop) {
        pass_used = pass;
        if (!isatty(STDOUT_FILENO))
            std::cout << "  pass " << pass << "/" << opt.passes << " ...\n";

        WipeState st;
        st.fd = fd;
        st.chunk = chunk;

        size_t nt = want_threads;
        uint64_t shard = body;
        if (body == 0) {
            nt = 0;
        } else {
            nt = (size_t)std::min<uint64_t>(nt, std::max<uint64_t>(1, body / chunk));
            shard = (body / nt) & ~(uint64_t)4095;
            if (shard == 0) shard = body;
        }

        uint64_t seed_base = seed_src();
        std::vector<std::thread> pool;
        for (size_t i = 0; i < nt; ++i) {
            uint64_t b = (uint64_t)i * shard;
            uint64_t e = (i + 1 == nt) ? body : (uint64_t)(i + 1) * shard;
            if (b >= body) break;
            if (e > body) e = body;
            st.active.fetch_add(1);
            pool.emplace_back(wipe_worker, WipeJob{&st, b, e, seed_base + i * 7919 + (uint64_t)pass});
        }

        while (st.active.load() > 0) {
            if (isatty(STDOUT_FILENO)) {
                uint64_t w = total_written + st.written.load();
                double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
                double mbs = secs > 0 ? (double)w / 1048576.0 / secs : 0;
                double pct = (double)w / (double)(size * opt.passes) * 100.0;
                if (pct > 100.0) pct = 100.0;
                std::printf("\r  pass %d/%d  %5.1f%%  %s  %.0f MiB/s   ", pass, opt.passes, pct,
                            human(w).c_str(), mbs);
                std::fflush(stdout);
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
        for (auto &t : pool) t.join();

        if (st.direct_rejected.load() && direct) {
            close(fd);
            direct = false;
            body = size;
            fd = open_dev(false);
            if (fd < 0) {
                io_error = true;
                break;
            }
            tail_fd = -1;
            std::cout << C_YEL << "  O_DIRECT rejected mid-run; retrying this pass buffered" << C_R << "\n";
            continue;
        }
        if (st.io_error.load() || g_stop) {
            io_error = st.io_error.load();
            break;
        }

        total_written += st.written.load();

        if (direct && tail_fd >= 0 && body < size) {
            size_t tl = (size_t)(size - body);
            alignas(4096) uint8_t tail[4096];
            Xoshiro tr;
            tr.seed(seed_base ^ 0x5DEECE66DULL);
            rng_fill(tr, tail, tl);
            if (!write_all(tail_fd, tail, tl, body)) {
                io_error = true;
                break;
            }
            total_written += tl;
        }

        fsync(fd);
        if (isatty(STDOUT_FILENO)) std::printf("\n");
        ++pass;
    }
    if (!isatty(STDOUT_FILENO)) std::cout << "  wrote " << human(total_written) << "\n";

    sigaction(SIGINT, &old_int, nullptr);
    sigaction(SIGTERM, &old_term, nullptr);

    fsync(fd);
    close(fd);
    if (tail_fd >= 0) close(tail_fd);

    std::cout << "\n\n";
    if (io_error) {
        std::cerr << C_RED << "  I/O error after " << human(total_written) << ". The disk is now in an even worse state"
                  << " than a clean wipe would leave it.\n" << C_R;
        return 4;
    }
    if (g_stop) {
        std::cout << C_YEL << "  interrupted after " << human(total_written) << " (" << pass_used << "/" << opt.passes
                  << " passes). " << path << " is partially destroyed. Good luck.\n" << C_R;
        return 0;
    }

    double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    double avg = secs > 0 ? (double)total_written / 1048576.0 / secs : 0;
    std::cout << C_B << "  diskcombobulated." << C_R << "  " << human(total_written) << " of random across "
              << opt.passes << " pass(es)";
    std::printf(" at %.0f MiB/s.\n", avg);
    std::cout << C_D << (scope == 2
                             ? "  partition table: intact. filesystem heads: intact. files: gone.\n"
                               "  the disk still looks partitioned and fsck still recognises the crime scene.\n"
                             : "  partition table: gone. filesystems: gone. contents: /dev/urandom-ish.\n")
              << C_R;
    return 0;
}
