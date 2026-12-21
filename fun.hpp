// fun.hpp — the pixel-mangling half of discombobulate.
// Warning: pixels were harmed in the making of these functions.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

struct FunResult {
    bool ok = false;
    std::string error;
    std::string format;             // "PNG", "JPEG", "GIF", "MP4", ...
    std::vector<uint8_t> bytes;     // re-encoded media
    unsigned width = 0, height = 0;
    unsigned frames = 0;
    std::vector<std::string> effects;
};

// True if --fun can attempt something (GIF/BMP always; ffmpeg adds the rest).
bool fun_available();

// Runs the whole pipeline: decode -> drug -> encode in the original format.
// Built in: GIF (animated too), BMP, plus PNG/JPEG/WebP when compiled with
// libpng/libjpeg/libwebp. Videos and other image formats use ffmpeg/ffprobe
// at runtime (PATH or DISCO_FFMPEG/DISCO_FFPROBE). `source_path` is the
// original filename (used for extension/container hints and audio muxing).
FunResult make_drugs(const std::vector<uint8_t> &input, uint64_t seed,
                     const std::string &source_path = "");
