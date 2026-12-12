// fun.hpp — the pixel-mangling half of discombobulate.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct FunResult {
    bool ok = false;
    std::string error;
    std::string format;             // "PNG", "JPEG", "BMP"
    std::vector<uint8_t> bytes;     // re-encoded image
    unsigned width = 0, height = 0;
    std::vector<std::string> effects;
};

// True if the tool was built with image support.
bool fun_available();

// Runs the whole pipeline: decode -> drug -> encode in the original format.
// Accepts PNG, JPEG, WebP (if built with libwebp) and 24/32-bit BMP.
FunResult make_drugs(const std::vector<uint8_t> &input, uint64_t seed);
