// A memory of 2D curves that were already made. `repair` fills it on many threads before the real repair starts.
// The key holds everything that the result depends on, so an answer from here is the same as a new one.
#pragma once
#include <Geom2d_Curve.hxx>
#include <Geom_Curve.hxx>
#include <Geom_Surface.hxx>
#include <array>
#include <mutex>
#include <unordered_map>

struct Projections {
  // surface, curve, range, two tolerances, precision, mode, and the ends of the curve before this one
  using Key = std::array<uint64_t, 21>;
  struct Hash { size_t operator()(const Key &k) const { uint64_t h = 0; for (uint64_t v : k) h = (h ^ v) * 0x9E3779B97F4A7C15 + (h >> 29); return h; } };
  struct Result {
    occ::handle<Geom_Surface> surface;  // these two stay alive, so nothing new gets their address
    occ::handle<Geom_Curve> curve;
    occ::handle<Geom2d_Curve> made;
    bool ok;
    int status, ends;
    std::array<double, 10> end;
  };
  std::unordered_map<Key, Result, Hash> known;

  // The same for single points that took long: surface, 3D point, two tolerances, and where the search started
  using Point = std::array<uint64_t, 8>;
  struct PointHash { size_t operator()(const Point &k) const { uint64_t h = 0; for (uint64_t v : k) h = (h ^ v) * 0x9E3779B97F4A7C15 + (h >> 29); return h; } };
  std::unordered_map<Point, std::array<double, 3>, PointHash> points;
  std::mutex lock;

  static thread_local Projections *current, *inside;
};
