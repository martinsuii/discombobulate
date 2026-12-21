// discombobulate — keeps a file's header intact and scrambles everything after it.
// Two "are you sure?" prompts stand between you and the button.
//
//   ./discombobulate some.png
//
// Options:
//   -n, --keep N        keep N bytes as header (overrides detection)
//       --no-header     don't keep any header, scramble the whole file
//       --mode MODE     auto | text | binary   (default: auto)
//       --seed N        deterministic scrambling
//       --no-backup     don't write <file>.bak first (you were warned)
//       --dry-run       say what would happen and exit
//       --fun           leave the bytes alone: decode the image/video/animation,
//                       run every frame through a psychedelic pixel filter, and
//                       write it back in the same format (GIF/BMP built in;
//                       PNG/JPEG/WebP with libs; video and other formats via ffmpeg)
//   -d, --diskcombobulate <device>
//                       the finale: inspect a disk's partition table and
//                       filesystems, then overwrite all of it with random bytes.
//                       Mounted disks are refused. Four warnings; no backup.
//       --passes N      random passes for -d (default 2)
//       --file          let -d touch a regular file (for testing)
//   -y, --force         skip both confirmation prompts (for scripts/cowards)
//   -f                  shorthand for --no-backup -y: no backup, no prompts
//   -h, --help

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <random>
#include <string>
#include <vector>

#include "fun.hpp"
#include "disk.hpp"
#include "corrupt.hpp"
#include "banner.hpp"
#include "taglines.hpp"

#if defined(_WIN32)
#include <io.h>
#define ISATTY _isatty
#define FILENO _fileno
#else
#include <unistd.h>
#define ISATTY isatty
#define FILENO fileno
#endif

namespace fs = std::filesystem;
using Bytes = std::vector<uint8_t>;

// ---------------------------------------------------------------- small utils

static const char *C_RESET = "";
static const char *C_BOLD = "";
static const char *C_DIM = "";
static const char *C_RED = "";
static const char *C_YEL = "";

static void init_color(bool on) {
    if (!on) return;
    C_RESET = "\033[0m";
    C_BOLD = "\033[1m";
    C_DIM = "\033[2m";
    C_RED = "\033[31m";
    C_YEL = "\033[33m";
}

static std::string human(uint64_t n) {
    static const char *u[] = {"B", "KiB", "MiB", "GiB", "TiB"};
    double v = (double)n;
    int i = 0;
    while (v >= 1024.0 && i < 4) { v /= 1024.0; ++i; }
    char buf[64];
    if (i == 0) snprintf(buf, sizeof buf, "%llu B", (unsigned long long)n);
    else snprintf(buf, sizeof buf, "%.1f %s", v, u[i]);
    return buf;
}

static fs::path backup_path_for(const fs::path &p) {
    fs::path cand = p;
    cand += ".bak";
    if (!fs::exists(cand)) return cand;
    // A thousand backups ought to be enough for anybody. (Famous last words.)
    for (int i = 1; i < 1000; ++i) {
        fs::path c = p;
        c += ".bak." + std::to_string(i);
        if (!fs::exists(c)) return c;
    }
    return p; // give up, caller checks
}

// ---------------------------------------------------------------------- prompts

static bool ask(const std::string &prompt) {
    std::cout << prompt << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) return false;
    while (!line.empty() && isspace((unsigned char)line.back())) line.pop_back();
    while (!line.empty() && isspace((unsigned char)line.front())) line.erase(line.begin());
    for (auto &c : line) c = (char)std::tolower((unsigned char)c);
    // Only "y" and "yes" count. "yeah", "sure", and "I have a backup" do not.
    return line == "y" || line == "yes";
}

// Two gates. Returns true only if the user really meant it.
static bool ask_permission(const std::string &name, bool backup, bool force) {
    // Gate one: the polite question. Gate two: the typing test.
    if (force) return true;
    std::cout << C_YEL << "\n  About to overwrite " << name << " with the above." << C_RESET << "\n";
    if (!ask("  Are you sure? [y/N] ")) {
        std::cout << C_DIM << "  fine, spared." << C_RESET << "\n\n";
        return false;
    }
    std::cout << C_RED << "  This is the part where people regret things." << C_RESET << "\n";
    std::string word = backup ? "yes" : "destroy";
    std::cout << "  " << (backup ? "A backup will be written next to it."
                                 : "No backup. None. Gone.")
              << " Type " << C_BOLD << word << C_RESET << " to proceed: " << std::flush;
    std::string line;
    if (!std::getline(std::cin, line)) {
        std::cout << "\n" << C_DIM << "  aborted." << C_RESET << "\n\n";
        return false;
    }
    while (!line.empty() && isspace((unsigned char)line.back())) line.pop_back();
    while (!line.empty() && isspace((unsigned char)line.front())) line.erase(line.begin());
    if (line != word) {
        std::cout << C_DIM << "  nope." << C_RESET << "\n\n";
        return false;
    }
    return true;
}

// ------------------------------------------------------------------------- main

static void usage(const char *argv0) {
    std::cout <<
        "usage: " << argv0 << " [options] <file>...\n"
        "\n"
        "Keeps the header, discombobulates the rest. Asks twice.\n"
        "\n"
        "  -n, --keep N     keep N header bytes (overrides detection)\n"
        "      --no-header  keep no header (scramble everything)\n"
        "      --mode MODE  auto | text | binary  (default auto)\n"
        "      --seed N     deterministic scrambling\n"
        "      --no-backup  do not write <file>.bak first\n"
        "      --dry-run    report only\n"
        "      --fun        don't corrupt: run an image/video/animation through a\n"
        "                   psychedelic pixel filter (GIF/BMP built in, video and\n"
        "                   more formats via ffmpeg), same two prompts\n"
        "  -d, --diskcombobulate <device>\n"
        "                   stop flirting with files and destroy a whole disk:\n"
        "                   inspects the partition table and filesystems, then\n"
        "                   overwrites the lot with random bytes. Four warnings.\n"
        "       --passes N  random passes over the disk (default 2, max 7)\n"
        "       --threads N concurrent write shards (default: 4 on flash, 1 on HDD)\n"
        "       --files-only\n"
        "                   mount each filesystem and run the normal discombobulate\n"
        "                   on every file (asks interactively if neither is given)\n"
        "       --whole-disk\n"
        "                   take the lot: table, filesystems and files (default in scripts)\n"
        "       --file      allow a regular file instead of a block device (tests)\n"
        "  -y, --force      skip both prompts (and all four disk warnings)\n"
        "  -f               no backup and no prompts (--no-backup -y)\n"
        "  -h, --help       this\n";
}

int main(int argc, char **argv) {
    bool color = ISATTY(FILENO(stdout)) && !std::getenv("NO_COLOR");
    init_color(color);

    std::vector<std::string> files;
    std::string mode = "auto";
    long long keep = -1;
    bool no_header = false, backup = true, dry = false, force = false, fun = false;
    bool disk_mode = false, allow_file = false;
    int passes = 2;
    int scope = 0; // 0 ask, 1 whole disk, 2 files only
    int threads = 0;
    bool have_seed = false;
    uint64_t seed = 0;

    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        auto need = [&](const char *what) -> std::string {
            if (i + 1 >= argc) {
                std::cerr << C_RED << "error:" << C_RESET << " " << a << " needs " << what << "\n";
                std::exit(2);
            }
            return argv[++i];
        };
        if (a == "-h" || a == "--help") {
            print_discombobulate_banner(false);
            usage(argv[0]);
            return 0;
        }
        else if (a == "-n" || a == "--keep") { keep = std::stoll(need("a byte count")); }
        else if (a == "--no-header") no_header = true;
        else if (a == "--mode") mode = need("a mode");
        else if (a == "--seed") { seed = std::stoull(need("a number")); have_seed = true; }
        else if (a == "--no-backup") backup = false;
        else if (a == "--dry-run") dry = true;
        else if (a == "--fun") fun = true;
        else if (a == "-d" || a == "--diskcombobulate") disk_mode = true;
        else if (a == "--passes") passes = std::stoi(need("a pass count"));
        else if (a == "--threads") threads = std::stoi(need("a thread count"));
        else if (a == "--file") allow_file = true;
        else if (a == "--files-only" || a == "--files") scope = 2;
        else if (a == "--whole-disk") scope = 1;
        else if (a == "-y" || a == "--force") force = true;
        else if (a == "-f") { backup = false; force = true; }
        else if (!a.empty() && a[0] == '-') {
            std::cerr << C_RED << "error:" << C_RESET << " unknown option " << a << "\n";
            return 2;
        } else files.push_back(a);
    }

    if (files.empty()) { usage(argv[0]); return 2; }
    print_discombobulate_banner(disk_mode);
    if (disk_mode) {
        if (files.size() != 1) {
            std::cerr << C_RED << "error:" << C_RESET << " --diskcombobulate takes exactly one device\n";
            return 2;
        }
        DiskOptions dobj;
        dobj.force = force;
        dobj.dry_run = dry;
        dobj.allow_file = allow_file;
        dobj.passes = passes;
        dobj.scope = scope;
        dobj.threads = threads;
        return run_diskcombobulate(files[0], dobj);
    }
    if (allow_file || passes != 2 || scope != 0 || threads != 0) {
        std::cerr << C_YEL << "warning:" << C_RESET
                  << " --file/--passes/--threads/--files-only/--whole-disk only mean something with -d\n";
    }
    if (mode != "auto" && mode != "text" && mode != "binary") {
        std::cerr << C_RED << "error:" << C_RESET << " bad --mode (auto|text|binary)\n";
        return 2;
    }

    // --seed makes the universe deterministic. Without it, chaos gets a vote.
    std::mt19937_64 rng(have_seed ? seed : (uint64_t)std::random_device{}());

    int done = 0;
    for (const auto &name : files) {
        fs::path path(name);
        std::error_code ec;
        // Directories are not files, no matter how much you dislike them.
        if (!fs::exists(path, ec) || fs::is_directory(path, ec)) {
            std::cerr << C_RED << "skip" << C_RESET << " " << name << ": not a regular file\n";
            continue;
        }

        Bytes data;
        if (!read_file(path, data)) {
            std::cerr << C_RED << "skip" << C_RESET << " " << name << ": cannot read\n";
            continue;
        }

        if (fun) {
            // The only drugs here are pixels. No actual substances were harmed.
            uint64_t fseed = rng();
            FunResult fr = make_drugs(data, fseed, name);
            if (!fr.ok) {
                std::cerr << C_RED << "skip" << C_RESET << " " << name << ": " << fr.error << "\n";
                continue;
            }

            std::cout << C_BOLD << name << C_RESET << "  " << C_DIM << "(" << human(data.size()) << ", "
                      << fr.format << " " << fr.width << "×" << fr.height;
            if (fr.frames > 1) std::cout << ", " << fr.frames << " frames";
            std::cout << ", fun)" << C_RESET << "\n";
            std::cout << "  effects     : ";
            for (size_t i = 0; i < fr.effects.size(); ++i)
                std::cout << (i ? " → " : "") << fr.effects[i];
            std::cout << "\n  result      : " << human(fr.bytes.size()) << "\n";

            if (dry) {
                std::cout << C_DIM << "  dry run, nothing written" << C_RESET << "\n\n";
                continue;
            }
            if (!ask_permission(name, backup, force)) continue;

            if (backup) {
                fs::path bp = backup_path_for(path);
                if (bp == path || !write_file(bp, data)) {
                    std::cerr << C_RED << "  error:" << C_RESET << " could not write backup, refusing to touch the original\n\n";
                    continue;
                }
                std::cout << C_DIM << "  backup: " << bp.string() << C_RESET << "\n";
            }
            if (!write_file(path, fr.bytes)) {
                std::cerr << C_RED << "  error:" << C_RESET << " write failed\n\n";
                continue;
            }
            std::cout << C_BOLD << "  altered." << C_RESET << C_DIM << "  (was it good drugs?)" << C_RESET << "\n\n";
            done++;
            continue;
        }

        // Keep the original around only when a backup is actually going to be written.
        Bytes backup_data;
        if (backup) backup_data = data;

        CorruptOptions co;
        co.keep = keep;
        co.no_header = no_header;
        co.mode = mode;

        CorruptStats st;
        std::mt19937_64 local = rng;
        bool changed = corrupt_bytes(data, co, local, st);
        rng = local;

        std::cout << C_BOLD << name << C_RESET << "  " << C_DIM << "(" << human(st.size) << ", "
                  << (st.kind == "unknown" ? "opaque" : st.kind) << ", " << st.mode_used << ")" << C_RESET << "\n";
        std::cout << "  header kept : " << st.header << " B";
        if (st.header) {
            std::cout << C_DIM << "  [";
            size_t show = std::min<size_t>(st.header, 12);
            for (size_t k = 0; k < show; ++k) {
                char buf[8];
                unsigned char c = data[k];
                if (std::isprint(c)) snprintf(buf, sizeof buf, "%c", c);
                else snprintf(buf, sizeof buf, "\\x%02X", c);
                std::cout << buf;
            }
            if (st.header > show) std::cout << "…";
            std::cout << "]" << C_RESET;
        }
        std::cout << "\n  content     : " << human(st.size - st.header) << " → "
                  << (st.mode_used == "text" ? std::to_string(st.words) + " words shuffled, "
                                               + std::to_string(st.bytes_touched) + " letter swaps"
                                             : std::to_string(st.chunks) + " chunks shuffled, "
                                               + std::to_string(st.reversed) + " reversed, "
                                               + std::to_string(st.bytes_touched) + " bytes mangled")
                  << "\n";

        if (!changed) {
            std::cout << C_YEL << "  (nothing changed — file is too small or already a mess)" << C_RESET << "\n\n";
            continue;
        }

        if (dry) {
            std::cout << C_DIM << "  dry run, nothing written" << C_RESET << "\n\n";
            continue;
        }

        if (!ask_permission(name, backup, force)) continue;

        if (backup) {
            fs::path bp = backup_path_for(path);
            if (bp == path || !write_file(bp, backup_data)) {
                std::cerr << C_RED << "  error:" << C_RESET << " could not write backup, refusing to touch the original\n\n";
                continue;
            }
            std::cout << C_DIM << "  backup: " << bp.string() << C_RESET << "\n";
        }

        if (!write_file(path, data)) {
            std::cerr << C_RED << "  error:" << C_RESET << " write failed\n\n";
            continue;
        }
        std::cout << C_BOLD << "  discombobulated." << C_RESET << "\n\n";
        done++;
    }

    if (done) std::cout << C_DIM << done << (fun ? " image(s) altered." : " file(s) discombobulated.")
                         << C_RESET << "\n";
    return 0;
}
