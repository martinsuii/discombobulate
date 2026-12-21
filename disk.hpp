// disk.hpp — diskcombobulate: fsck's villainous twin.
// There is no undo button. There is barely a cancel button.
#pragma once

#include <cstdint>
#include <string>

struct DiskOptions {
    bool force = false;      // skip all four warnings (scripts, lunatics)
    bool dry_run = false;    // inspect only
    bool allow_file = false; // permit a regular file instead of a block device
    int passes = 2;          // random passes over the whole device
    int scope = 0;           // 0 = ask, 1 = whole disk, 2 = files only (keep the heads)
    int threads = 0;         // 0 = auto (4 on flash, 1 on spinning rust)
};

// Returns a process exit code: 0 wiped/aborted-by-user, 2 bad usage,
// 3 unsafe (mounted, not a device, unwritable, ...), 4 I/O error mid-wipe.
int run_diskcombobulate(const std::string &path, const DiskOptions &opt);
