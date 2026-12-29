// The SHA-256 block step on the processor's own SHA instructions, several times
// faster than the portable one in sha256.hpp. x86-64 only; the caller asks
// sha256_instructions_available() first, since older processors lack them.
#pragma once

#if defined(__x86_64__) || (defined(_M_X64) && !defined(_M_ARM64EC))
#define MW3_SHA256_X86 1

#include <cstddef>
#include <cstdint>

#include <immintrin.h>
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#if defined(_MSC_VER) && defined(__clang__)
// clang-cl's immintrin.h leaves these out unless the whole build targets them.
#include <smmintrin.h>
#include <tmmintrin.h>
#include <shaintrin.h>
#endif

// Only this one function may use the instructions, so the rest of the game still
// starts on a processor without them. MSVC needs no such mark.
#if defined(__clang__) || defined(__GNUC__)
#define MW3_SHA256_TARGET __attribute__((target("sha,sse4.1,ssse3")))
#else
#define MW3_SHA256_TARGET
#endif

namespace platform::integrity {

inline bool sha256_instructions_available() {
  static const bool available = [] {
    std::uint32_t highest_leaf = 0, features_ecx = 0, extended_ebx = 0;
#if defined(_MSC_VER)
    int registers[4] = {};
    __cpuid(registers, 0);
    highest_leaf = static_cast<std::uint32_t>(registers[0]);
    if (highest_leaf < 7) return false;
    __cpuid(registers, 1);
    features_ecx = static_cast<std::uint32_t>(registers[2]);
    __cpuidex(registers, 7, 0);
    extended_ebx = static_cast<std::uint32_t>(registers[1]);
#else
    unsigned eax = 0, ebx = 0, ecx = 0, edx = 0;
    highest_leaf = __get_cpuid_max(0, nullptr);
    if (highest_leaf < 7) return false;
    __cpuid(1, eax, ebx, ecx, edx);
    features_ecx = ecx;
    __cpuid_count(7, 0, eax, ebx, ecx, edx);
    extended_ebx = ebx;
#endif
    const bool has_ssse3 = (features_ecx >> 9) & 1;
    const bool has_sse41 = (features_ecx >> 19) & 1;
    const bool has_sha = (extended_ebx >> 29) & 1;
    return has_ssse3 && has_sse41 && has_sha;
  }();
  return available;
}

// Same result as the portable step for block_count 64-byte blocks. The
// instructions want the state's eight words as (a b e f) and (c d g h).
MW3_SHA256_TARGET inline void sha256_blocks_x86(std::uint32_t state[8], const std::uint32_t k[64],
                                                const std::uint8_t* blocks,
                                                std::size_t block_count) {
  const __m128i big_endian_words =
      _mm_set_epi64x(0x0c0d0e0f08090a0bLL, 0x0405060700010203LL);
  const __m128i dcba = _mm_loadu_si128(reinterpret_cast<const __m128i*>(state));
  const __m128i hgfe = _mm_loadu_si128(reinterpret_cast<const __m128i*>(state + 4));
  const __m128i cdab = _mm_shuffle_epi32(dcba, 0xb1);
  const __m128i efgh = _mm_shuffle_epi32(hgfe, 0x1b);
  __m128i abef = _mm_alignr_epi8(cdab, efgh, 8);
  __m128i cdgh = _mm_blend_epi16(efgh, cdab, 0xf0);

  for (; block_count != 0; --block_count, blocks += 64) {
    const __m128i abef_before = abef;
    const __m128i cdgh_before = cdgh;
    // The last sixteen message words, four in each; round_group % 4 is the oldest.
    __m128i words[4];
    for (int round_group = 0; round_group < 16; ++round_group) {
      __m128i& current = words[round_group % 4];
      if (round_group < 4) {
        const auto* source = reinterpret_cast<const __m128i*>(blocks + 16 * round_group);
        current = _mm_shuffle_epi8(_mm_loadu_si128(source), big_endian_words);
      } else {
        const __m128i back_3 = words[(round_group + 1) % 4];
        const __m128i back_2 = words[(round_group + 2) % 4];
        const __m128i back_1 = words[(round_group + 3) % 4];
        const __m128i partial = _mm_add_epi32(_mm_sha256msg1_epu32(current, back_3),
                                              _mm_alignr_epi8(back_1, back_2, 4));
        current = _mm_sha256msg2_epu32(partial, back_1);
      }
      const auto* constants = reinterpret_cast<const __m128i*>(k + 4 * round_group);
      const __m128i sum = _mm_add_epi32(current, _mm_loadu_si128(constants));
      cdgh = _mm_sha256rnds2_epu32(cdgh, abef, sum);
      abef = _mm_sha256rnds2_epu32(abef, cdgh, _mm_shuffle_epi32(sum, 0x0e));
    }
    abef = _mm_add_epi32(abef, abef_before);
    cdgh = _mm_add_epi32(cdgh, cdgh_before);
  }

  const __m128i feba = _mm_shuffle_epi32(abef, 0x1b);
  const __m128i dchg = _mm_shuffle_epi32(cdgh, 0xb1);
  _mm_storeu_si128(reinterpret_cast<__m128i*>(state), _mm_blend_epi16(feba, dchg, 0xf0));
  _mm_storeu_si128(reinterpret_cast<__m128i*>(state + 4), _mm_alignr_epi8(dchg, feba, 8));
}

}  // namespace platform::integrity

#undef MW3_SHA256_TARGET
#endif
