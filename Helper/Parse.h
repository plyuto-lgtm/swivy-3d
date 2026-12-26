// Small tools for the simple formats.
#pragma once
#include "Model.h"
#include <algorithm>

/// Reads numbers from a block of bytes and stops at its end.
struct Bytes {
  const uint8_t *p, *end;
  Bytes(const uint8_t *p, size_t n) : p(p), end(p + n) {}
  size_t left() const { return size_t(end - p); }
  const uint8_t *take(size_t n) {
    if (n > left()) throw std::runtime_error("This file is cut off.");
    const uint8_t *q = p;
    p += n;
    return q;
  }
  Bytes part(size_t n) { return Bytes(take(n), n); }
  template <class T> T le() { T v; memcpy(&v, take(sizeof v), sizeof v); return v; }
  template <class T> T be() { uint8_t b[sizeof(T)]; memcpy(b, take(sizeof b), sizeof b); std::reverse(b, b + sizeof b); T v; memcpy(&v, b, sizeof v); return v; }
  std::string text() { std::string s; while (char c = char(le<uint8_t>())) s += c; return s; }
};

/// One material per color.
struct Colors {
  Model &m;
  std::map<std::array<float, 4>, int> known;
  /// Takes the color as it is on screen.
  int operator()(float r, float g, float b, float a = 1) { return linear({srgbToLinear(r), srgbToLinear(g), srgbToLinear(b), a}); }
  int linear(std::array<float, 4> c) {
    auto [it, fresh] = known.try_emplace(c, int(m.materials.size()));
    if (fresh) {
      Material x;
      x.base = c;
      if (c[3] < 0.999f) x.alpha = "blend";
      m.materials.push_back(x);
    }
    return it->second;
  }
};
constexpr float kPlain = 0.78f;  // for files without colors

/// Adds a polygon as triangles. Also works for polygons with inner corners.
void addPolygon(const Array<Vec3> &pos, const std::vector<uint32_t> &corners, Array<uint32_t> &idx);
/// Same, but says which corners of the polygon make the triangles.
std::vector<std::array<uint32_t, 3>> triangulate(const Array<Vec3> &pos, const std::vector<uint32_t> &corners);
