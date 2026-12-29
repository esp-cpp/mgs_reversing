// The PlayStation games' frames in the firmware's colours: BGR555 (VRAM's, the
// mask bit ignored) to RGB565, green's top bit repeated into the new low one.
// For MGS's core and TPM's (tab5-emu's components/tpm/sdk): each converts what it
// shows, on the CPU that draws.
//
// Eight pixels a step on the P4's vector unit (PIE: bgr555.S), if it gives the
// plain loop's result for every value there is. That is looked at once: its
// instructions are documented thinly, and a wrong one would be in every frame.
#include "tab5-emu.hpp"

#include <cstdio>

#if CONFIG_IDF_TARGET_ESP32P4
extern "C" void psx_bgr555_to_rgb565_pie(const uint16_t *src, uint16_t *dst, size_t groups);
#endif

namespace {
void convert_plain(const uint16_t *src, uint16_t *dst, size_t n) {
  // (two at a time, where they line up)
  if (((reinterpret_cast<uintptr_t>(src) | reinterpret_cast<uintptr_t>(dst)) & 3) == 0) {
    const auto *s = reinterpret_cast<const uint32_t *>(src);
    auto *d = reinterpret_cast<uint32_t *>(dst);
    for (size_t i = n / 2; i; i--) {
      const uint32_t v = *s++;
      *d++ = (v & 0x001F001Fu) << 11 | (v & 0x03E003E0u) << 1 | (v >> 4 & 0x00200020u) | (v >> 10 & 0x001F001Fu);
    }
    src += n & ~size_t{1};
    dst += n & ~size_t{1};
    n &= 1;
  }
  for (size_t i = 0; i < n; i++) {
    const unsigned v = src[i], r = v & 0x1F, g = (v >> 5) & 0x1F, b = (v >> 10) & 0x1F;
    dst[i] = static_cast<uint16_t>((r << 11) | (((g << 1) | (g >> 4)) << 5) | b);
  }
}

#if CONFIG_IDF_TARGET_ESP32P4
bool vector_is_exact() {
  constexpr unsigned kValues = 65536, kPart = 1024;
  auto *src = static_cast<uint16_t *>(emu::sdk::memory::alloc(3 * kPart * 2, emu::sdk::memory::Kind::Psram, 16));
  if (!src) {
    return false;
  }
  uint16_t *const plain = src + kPart, *const vector = plain + kPart;
  bool same = true;
  for (unsigned at = 0; same && at < kValues; at += kPart) {
    for (unsigned i = 0; i < kPart; i++) {
      src[i] = static_cast<uint16_t>(at + i);
    }
    convert_plain(src, plain, kPart);
    psx_bgr555_to_rgb565_pie(src, vector, kPart / 8);
    same = memcmp(plain, vector, kPart * 2) == 0;
  }
  emu::sdk::memory::free(src);
  printf("[video] colours: %s\n", same ? "on the vector unit" : "the vector unit differs, plain code");
  return same;
}
#endif
} // namespace

void Tab5Emu::bgr555_to_rgb565(const uint16_t *src, uint16_t *dst, size_t n) {
#if CONFIG_IDF_TARGET_ESP32P4
  static const bool vector = vector_is_exact();
  const auto s = reinterpret_cast<uintptr_t>(src), d = reinterpret_cast<uintptr_t>(dst);
  // (both on 16 bytes: it loads and stores no other way)
  const size_t groups = vector && ((s | d) & 15) == 0 ? n / 8 : 0;
  if (groups) {
    psx_bgr555_to_rgb565_pie(src, dst, groups);
    src += groups * 8;
    dst += groups * 8;
    n -= groups * 8;
  }
#endif
  convert_plain(src, dst, n);
}
