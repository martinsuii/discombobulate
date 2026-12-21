// corrupt.hpp — file-level discombobulation, reusable.
// Header kept. Dignity optional.
#pragma once

#include <cstdint>
#include <filesystem>
#include <random>
#include <signal.h>
#include <string>
#include <vector>

using Bytes = std::vector<uint8_t>;

struct CorruptOptions {
    long long keep = -1;       // -1 = detect
    bool no_header = false;    // scramble everything
    std::string mode = "auto"; // auto | text | binary
};

struct CorruptStats {
    size_t header = 0;
    size_t chunks = 0;
    size_t reversed = 0;
    size_t bytes_touched = 0;
    size_t words = 0;
    size_t size = 0;
    std::string kind = "unknown";
    std::string mode_used = "auto";
};

struct TreeResult {
    uint64_t files = 0;
    uint64_t bytes = 0;
    uint64_t failed = 0;
    uint64_t skipped = 0;
    bool interrupted = false;
};

// path -> bytes / bytes -> path
bool read_file(const std::filesystem::path &p, Bytes &out);
bool write_file(const std::filesystem::path &p, const Bytes &b);

// Corrupts `data` in place (header kept, body scrambled). Returns false when the
// file is too small to bother with.
bool corrupt_bytes(Bytes &data, const CorruptOptions &opt, std::mt19937_64 &rng, CorruptStats &out);

// Read, corrupt, write back.
bool corrupt_path(const std::filesystem::path &p, const CorruptOptions &opt, std::mt19937_64 &rng,
                  CorruptStats &out, std::string &err);

// Called for every regular file the walker finds. `dry` passes empty stats.
using TreeCallback = void (*)(const std::string &path, bool ok, const CorruptStats &st, void *user);

// Walks `root` and corrupts (or, with dry=true, just counts) every regular file.
// Symlinks are skipped, permission errors are counted and ignored. `stop` may be
// null; when it becomes non-zero the walk ends and TreeResult::interrupted is set.
TreeResult corrupt_tree(const std::filesystem::path &root, const CorruptOptions &opt,
                        std::mt19937_64 &rng, TreeCallback cb, void *user,
                        const volatile sig_atomic_t *stop, bool dry);
