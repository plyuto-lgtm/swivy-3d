// The 3D parts of DXF: faces, polygon meshes and blocks. Drawings and closed solids are left out.
#include "Parse.h"
#include <functional>
#include <cmath>

namespace {
struct Pair { int code; std::string value; double num() const { return strtod(value.c_str(), nullptr); } int whole() const { return atoi(value.c_str()); } };
struct Entity {
  std::string type;
  std::vector<Pair> data;
  std::vector<Entity> corners;  // the VERTEX entries of a POLYLINE
  double num(int code, double other = 0) const { for (auto &p : data) if (p.code == code) return p.num(); return other; }
  std::string text(int code) const { for (auto &p : data) if (p.code == code) return p.value; return ""; }
};
struct Block { double x = 0, y = 0, z = 0; std::vector<Entity> items; };

std::array<float, 3> indexed(int i) {
  static const float first[10][3] = {{.78f, .78f, .78f}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}, {0, 1, 1}, {0, 0, 1}, {1, 0, 1}, {.78f, .78f, .78f}, {.5f, .5f, .5f}, {.75f, .75f, .75f}};
  if (i < 0 || i > 255) i = 7;
  if (i < 10) return {first[i][0], first[i][1], first[i][2]};
  if (i >= 250) { const float g = 0.2f + 0.16f * float(i - 250); return {g, g, g}; }
  // 24 hues, each in 5 steps of dark and with half the color on odd numbers.
  static const float dark[] = {1, .65f, .5f, .3f, .15f};
  const float h = float(i / 10 - 1) / 4, v = dark[i % 10 / 2], s = i % 2 ? .5f : 1;
  auto k = [&](float n) { const float q = std::fmod(n + h, 6.f); return v * (1 - s * std::clamp(std::min(q, 4 - q), 0.f, 1.f)); };
  return {k(5), k(3), k(1)};
}
}  // namespace

Model loadDXF(const std::string &path) {
  Mapped f(path);
  if (f.size > 22 && !memcmp(f.data, "AutoCAD Binary DXF", 18)) throw std::runtime_error("Binary DXF files can’t be shown.");
  const char *p = reinterpret_cast<const char *>(f.data), *end = p + f.size;
  auto line = [&](std::string &out) {
    if (p >= end) return false;
    const char *e = static_cast<const char *>(memchr(p, '\n', size_t(end - p)));
    if (!e) e = end;
    const char *a = p, *b = e;
    while (a < b && isspace(static_cast<unsigned char>(*a))) a++;
    while (b > a && isspace(static_cast<unsigned char>(b[-1]))) b--;
    out.assign(a, b);
    p = e < end ? e + 1 : end;
    return true;
  };
  std::string code, value, section;
  std::map<std::string, Block> blocks;
  std::map<std::string, std::array<float, 3>> layerColor;
  Block model, *into = nullptr;
  std::string variable;
  double unit = 0;
  Entity now;
  auto store = [&] {
    if (now.type == "LAYER") {
      const double c = now.num(420, -1);
      layerColor[now.text(2)] = c >= 0 ? std::array<float, 3>{float(int(c) >> 16 & 255) / 255, float(int(c) >> 8 & 255) / 255, float(int(c) & 255) / 255} : indexed(std::abs(int(now.num(62, 7))));
    } else if (now.type == "BLOCK") {
      into = &blocks[now.text(2)];
      into->x = now.num(10); into->y = now.num(20); into->z = now.num(30);
    } else if (now.type == "ENDBLK") into = nullptr;
    else if (Block *b = section == "ENTITIES" ? &model : section == "BLOCKS" ? into : nullptr) {
      if (now.type == "VERTEX") { if (!b->items.empty() && b->items.back().type == "POLYLINE") b->items.back().corners.push_back(std::move(now)); }
      else if (now.type == "3DFACE" || now.type == "SOLID" || now.type == "TRACE" || now.type == "POLYLINE" || now.type == "MESH" || now.type == "INSERT") b->items.push_back(std::move(now));
    }
    now = {};
  };
  size_t n = 0;
  bool valid = false, named = false;
  while (line(code) && line(value)) {
    if (++n % 200000 == 0) progress(0.6 * double(p - reinterpret_cast<const char *>(f.data)) / double(f.size));
    char *stop;
    const int c = int(strtol(code.c_str(), &stop, 10));
    if (stop == code.c_str() || *stop) { if (n == 1) break; throw std::runtime_error("This DXF file is damaged."); }
    if (c == 0) {
      store();
      if (value == "ENDSEC") section.clear();
      else if (value == "EOF") break;
      named = value == "SECTION";
      now.type = value;
      continue;
    }
    if (named && c == 2) { section = value; named = false; valid = true; continue; }
    if (section == "HEADER") { if (c == 9) variable = value; else if (variable == "$INSUNITS" && c == 70) unit = atoi(value.c_str()); continue; }
    if (section == "ENTITIES" || section == "BLOCKS" || section == "TABLES") now.data.push_back({c, value});
  }
  store();
  if (!valid) throw std::runtime_error("This DXF file is damaged.");

  Model m;
  m.up = "z";
  static const double meters[] = {0, .0254, .3048, 1609.344, .001, .01, 1, 1000, 2.54e-8, 2.54e-5, .9144, 1e-10, 1e-9, 1e-6, .1};
  if (unit > 0 && unit < 15) m.metersPerUnit = meters[int(unit)];
  Colors color{m, {}};
  std::map<std::string, int> layers;
  std::map<std::pair<int, int>, Mesh> meshes;  // by layer and material
  size_t visits = 0;
  Origin origin;
  // `by`: the color of the block that holds these entities.
  std::function<void(const Block &, const Mat4 &, std::array<float, 3>, const std::string &, int)> visit = [&](const Block &b, const Mat4 &t, std::array<float, 3> by, const std::string &outer, int depth) {
    if (depth > 32) return;
    for (const Entity &e : b.items) {
      if (++visits > 20000000) throw std::runtime_error("This model is too large to show.");
      std::string on = e.text(8);
      if (on == "0" && depth) on = outer;
      std::array<float, 3> c;
      const double rgb = e.num(420, -1), index = e.num(62, 256);
      if (rgb >= 0) c = {float(int(rgb) >> 16 & 255) / 255, float(int(rgb) >> 8 & 255) / 255, float(int(rgb) & 255) / 255};
      else if (index == 0) c = by;
      else if (index >= 256 || index < 0) { auto i = layerColor.find(on); c = i == layerColor.end() ? indexed(7) : i->second; }
      else c = indexed(int(index));
      if (e.type == "INSERT") {
        auto i = blocks.find(e.text(2));
        if (i == blocks.end()) continue;
        const double a = e.num(50) * M_PI / 180, nx = e.num(210), ny = e.num(220), nz = e.num(230, 1);
        Mat4 place, base;
        const double s[3] = {e.num(41, 1), e.num(42, 1), e.num(43, 1)};
        place.m[0] = cos(a) * s[0]; place.m[1] = sin(a) * s[0]; place.m[4] = -sin(a) * s[1]; place.m[5] = cos(a) * s[1]; place.m[10] = s[2];
        place.m[12] = e.num(10); place.m[13] = e.num(20); place.m[14] = e.num(30);
        base.m[12] = -i->second.x; base.m[13] = -i->second.y; base.m[14] = -i->second.z;
        if (nx || ny || nz != 1) {  // the block is drawn on its own plane
          Vec3 z = normalize({float(nx), float(ny), float(nz)});
          Vec3 x = normalize(std::fabs(z.x) < 1 / 64.f && std::fabs(z.y) < 1 / 64.f ? cross({0, 1, 0}, z) : cross({0, 0, 1}, z)), y = cross(z, x);
          Mat4 plane;
          plane.m[0] = x.x; plane.m[1] = x.y; plane.m[2] = x.z; plane.m[4] = y.x; plane.m[5] = y.y; plane.m[6] = y.z; plane.m[8] = z.x; plane.m[9] = z.y; plane.m[10] = z.z;
          place = plane * place;
        }
        // Rows and columns of the same block.
        const int columns = std::clamp(int(e.num(70, 1)), 1, 1000), rows = std::clamp(int(e.num(71, 1)), 1, 1000);
        for (int r = 0; r < rows; r++) for (int q = 0; q < columns; q++) {
          Mat4 step;
          step.m[12] = q * e.num(44) / (s[0] ? s[0] : 1); step.m[13] = r * e.num(45) / (s[1] ? s[1] : 1);
          visit(i->second, t * place * step * base, c, on, depth + 1);
        }
        continue;
      }
      Array<Vec3> pos;
      std::vector<std::vector<uint32_t>> faces;
      auto put = [&](double x, double y, double z) {
        const double *k = t.m;
        const double a = k[0] * x + k[4] * y + k[8] * z + k[12], b = k[1] * x + k[5] * y + k[9] * z + k[13], d = k[2] * x + k[6] * y + k[10] * z + k[14];
        origin.first(a, b, d);
        pos.push_back(origin(a, b, d));
      };
      if (e.type == "3DFACE") {
        for (int k = 0; k < 4; k++) put(e.num(10 + k, k == 3 ? e.num(12) : 0), e.num(20 + k, k == 3 ? e.num(22) : 0), e.num(30 + k, k == 3 ? e.num(32) : 0));
        faces = {{0, 1, 2}, {0, 2, 3}};
      } else if (e.type == "POLYLINE") {
        const int flags = int(e.num(70));
        if (flags & 64) {  // points first, then faces that name them
          for (const Entity &v : e.corners) if (int(v.num(70)) & 64) put(v.num(10), v.num(20), v.num(30));
          for (const Entity &v : e.corners) {
            if ((int(v.num(70)) & (64 | 128)) != 128) continue;
            std::vector<uint32_t> face;
            for (int k = 71; k <= 74; k++) if (int i = std::abs(int(v.num(k)))) face.push_back(uint32_t(i - 1));
            faces.push_back(face);
          }
        } else if (flags & 16) {
          std::vector<const Entity *> grid;
          for (const Entity &v : e.corners) if (!(int(v.num(70)) & 16)) grid.push_back(&v);
          size_t across = size_t(std::max(0.0, e.num(71))), along = size_t(std::max(0.0, e.num(72)));
          if (flags & 4) { across = size_t(std::max(0.0, e.num(73))); along = size_t(std::max(0.0, e.num(74))); grid.clear(); for (const Entity &v : e.corners) if (int(v.num(70)) & 8) grid.push_back(&v); }
          if (across < 2 || along < 2 || across > grid.size() || along > grid.size() || across * along > grid.size()) continue;
          for (auto v : grid) put(v->num(10), v->num(20), v->num(30));
          const size_t ma = across - (flags & 1 ? 0 : 1), na = along - (flags & 32 ? 0 : 1);
          for (size_t i = 0; i < ma; i++) for (size_t j = 0; j < na; j++) {
            const uint32_t a = uint32_t(i * along + j), b = uint32_t(i * along + (j + 1) % along), d = uint32_t((i + 1) % across * along + j), g = uint32_t((i + 1) % across * along + (j + 1) % along);
            faces.push_back({a, d, g}); faces.push_back({a, g, b});
          }
        }
      } else if (e.type == "MESH") {
        // 92: points, 93: numbers in the list of faces. The first one that follows each is the size.
        double x = 0, y = 0;
        bool points = false, list = false;
        size_t left = 0;
        std::vector<uint32_t> face;
        size_t want = 0;
        for (const Pair &v : e.data) {
          if (v.code == 92) points = true;
          else if (v.code == 93) { points = false; list = true; left = size_t(std::max(0, v.whole())); }
          else if (v.code == 94 || v.code == 95) list = false;
          else if (points && v.code == 10) x = v.num();
          else if (points && v.code == 20) y = v.num();
          else if (points && v.code == 30) put(x, y, v.num());
          else if (list && v.code == 90 && left) {
            left--;
            if (!want) { want = size_t(std::max(0, v.whole())); face.clear(); }
            else { face.push_back(uint32_t(v.whole())); if (!--want) faces.push_back(face); }
          }
        }
      }
      if (faces.empty()) continue;
      auto [l, fresh] = layers.try_emplace(on, int(m.layers.size()));
      if (fresh) m.layers.push_back({on});
      const int mat = color(c[0], c[1], c[2]);
      if (!layerColor.empty() || rgb >= 0 || index < 256) m.original = true;
      Mesh s;
      s.pos = pos;
      for (auto &q : faces) addPolygon(pos, q, s.idx);
      Mesh &to = meshes[{l->second, mat}];
      to.layer = l->second;
      to.material = mat;
      s.layer = l->second;
      append(to, s, Mat4());
    }
  };
  visit(model, Mat4(), indexed(7), "0", 0);
  for (auto &[k, s] : meshes) m.meshes.push_back(std::move(s));
  if (m.meshes.empty()) throw std::runtime_error("This DXF file has no 3D faces. It may be a flat drawing.");
  return m;
}
