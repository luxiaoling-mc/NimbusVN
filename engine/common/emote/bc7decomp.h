#pragma once
// BC7/BPTC (DXGI_FORMAT_BC7_UNORM) software decoder for the shared E-mote
// core. Table-driven, warning-clean C++17, no implementation-defined
// bitfields, safe on unaligned input.
#include <cstddef>
#include <cstdint>

namespace nimbus::emote {

/// Decodes one 16-byte BC7 block into 16 RGBA8 pixels (4x4, row-major).
/// Reserved mode 8 (least significant byte 0x00) clears the output to
/// transparent black and returns false.
bool bc7_decode_block(const uint8_t block[16], uint8_t out_rgba[64]);

/// Decodes a BC7 image into RGBA8. Width and height must be non-zero
/// multiples of 4; `src_size` must cover (width/4) * (height/4) * 16 bytes.
/// `out_pitch` is the output byte stride between rows (0 = width * 4).
/// Reserved blocks decode to transparent black. Returns false only when the
/// arguments are invalid.
bool bc7_decode_image(const uint8_t* src, size_t src_size, int width, int height,
                      uint8_t* out_rgba, size_t out_pitch = 0);

} // namespace nimbus::emote
