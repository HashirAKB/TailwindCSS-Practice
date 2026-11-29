#pragma once
#include <cstdint>

namespace vtc {

// Bilinear stretch of an NV12 frame (tightly packed: stride == width).
void scale_nv12(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst, uint32_t dw, uint32_t dh);

// Same, but keeps aspect ratio and fills the rest with black.
void scale_nv12_letterbox(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst, uint32_t dw,
                          uint32_t dh);

void fill_black_nv12(uint8_t* dst, uint32_t w, uint32_t h);

}  // namespace vtc
