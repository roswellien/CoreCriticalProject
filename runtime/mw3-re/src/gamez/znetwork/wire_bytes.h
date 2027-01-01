#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

// Little-endian fields for our own messages, one after the other (no structs on
// the wire). Not the original game's; its messages have their own layouts.
namespace znet {

struct WireWriter {
  std::vector<uint8_t> b;
  void u8(uint8_t v) { b.push_back(v); }
  void u16(uint16_t v) { u8(v & 0xff), u8(v >> 8); }
  void u32(uint32_t v) { u16(v & 0xffff), u16(v >> 16); }
  void u64(uint64_t v) { u32(static_cast<uint32_t>(v)), u32(static_cast<uint32_t>(v >> 32)); }
  void f32(float v) {
    uint32_t bits = 0;
    static_assert(sizeof(bits) == sizeof(v), "32-bit IEEE-754 float required");
    std::memcpy(&bits, &v, sizeof(bits));
    u32(bits);
  }
  void bytes(const void* p, size_t n) {
    u32(static_cast<uint32_t>(n));
    b.insert(b.end(), static_cast<const uint8_t*>(p), static_cast<const uint8_t*>(p) + n);
  }
  void str(const std::string& s) { bytes(s.data(), s.size()); }
};

// Reading past the end sets `bad` and gives zeros.
struct WireReader {
  const uint8_t* p;
  size_t n, at = 0;
  bool bad = false;
  WireReader(const uint8_t* d, size_t size) : p(d), n(size) {}
  size_t remaining() const { return bad ? 0 : n - at; }
  bool need(size_t k) {
    if (bad || k > n - at) bad = true;
    return !bad;
  }
  uint8_t u8() { return need(1) ? p[at++] : 0; }
  uint16_t u16() {
    const uint16_t lo = u8();
    return static_cast<uint16_t>(lo | u8() << 8);
  }
  uint32_t u32() {
    const uint32_t lo = u16();
    return lo | static_cast<uint32_t>(u16()) << 16;
  }
  uint64_t u64() {
    const uint64_t lo = u32();
    return lo | static_cast<uint64_t>(u32()) << 32;
  }
  float f32() {
    const uint32_t bits = u32();
    float v = 0.0f;
    std::memcpy(&v, &bits, sizeof(v));
    return v;
  }
  std::vector<uint8_t> bytes() {
    const uint32_t k = u32();
    if (!need(k)) return {};
    std::vector<uint8_t> v(p + at, p + at + k);
    at += k;
    return v;
  }
  std::string str() {
    const std::vector<uint8_t> v = bytes();
    return std::string(v.begin(), v.end());
  }
};

}  // namespace znet
