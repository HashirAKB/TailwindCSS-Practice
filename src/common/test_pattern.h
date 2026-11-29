#pragma once
#include <cstdint>

namespace vtc {

// Draws text into the luma plane of an NV12 frame (chroma untouched). Returns text width in px.
uint32_t draw_text_nv12(uint8_t* nv12, uint32_t w, uint32_t h, int x, int y, int scale, const char* text,
                        uint8_t luma);
uint32_t text_width(int scale, const char* text);

// Moving colour bars + "FRAME n" counter. Deterministic for a given (w,h,frame).
void render_test_pattern(uint8_t* nv12, uint32_t w, uint32_t h, int64_t frame);

// "VIRTUAL TRAINING CAMERA / NO SIGNAL" card with a moving dot. Deterministic for (w,h,frame).
void render_no_signal(uint8_t* nv12, uint32_t w, uint32_t h, int64_t frame);

}  // namespace vtc
