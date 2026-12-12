// taglines.hpp — the line under the logo.
//
// Every run gets one. They are on purpose the kind of comment a very tired
// developer leaves in a commit at 2am.
#pragma once

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <random>

#include "banner.hpp"

#if defined(_WIN32)
#include <io.h>
#define DISCO_ISATTY _isatty
#define DISCO_FILENO _fileno
#else
#include <unistd.h>
#define DISCO_ISATTY isatty
#define DISCO_FILENO fileno
#endif

inline const char *disco_tagline(std::mt19937_64 &rng, bool disk) {
    static const char *general[] = {
        "keeps the header, ruins the rest",
        "// TODO: add recovery",
        "it's not a bug, it's a feature",
        "works on my machine",
        "git commit -m \"fixed it\"",
        "tested in production",
        "I'll clean that up later",
        "the crash was intentional",
        "404: your data not found",
        "copy-paste driven development",
        "printf debugging is a valid strategy",
        "shipping it on a Friday",
        "yolo --no-verify",
        "TODO: error handling",
        "the deadline was yesterday anyway",
        "this is fine.",
        "the byte is mightier than the backup",
        "hold my coffee",
        "one does not simply recover these files",
        "the compiler made me do it",
        "documentation? the code is self-explanatory",
        "we have backups at home",
        "bug report: works as designed",
        "turning features into bugs since forever",
        "select * from data; drop table data;",
        "free disk space, one sector at a time",
    };
    static const char *disky[] = {
        "fsck with a crowbar",
        "rm -rf, but with paperwork",
        "your data is now a /dev/urandom tribute act",
        "defragmentation, the honest way",
        "the only filesystem check that writes back",
        "sudo make me a disaster",
        "a disk is just a really confident file",
    };

    const size_t ng = sizeof general / sizeof *general;
    const size_t nd = sizeof disky / sizeof *disky;
    size_t i = (size_t)(rng() % (disk ? ng + nd : ng));
    return i < ng ? general[i] : disky[i - ng];
}

// Prints the logo plus a tagline. Call once per run, before anything else.
inline void print_discombobulate_banner(bool disk_mode) {
    std::mt19937_64 rng(std::random_device{}());
    bool color = DISCO_ISATTY(DISCO_FILENO(stdout)) && !std::getenv("NO_COLOR");
    std::cout << (disk_mode ? BANNER_DISKCOMBOBULATE : BANNER_DISCOMBOBULATE);
    if (color) std::cout << "\033[2m";
    std::cout << "  — " << disco_tagline(rng, disk_mode);
    if (color) std::cout << "\033[0m";
    std::cout << "\n\n";
}
