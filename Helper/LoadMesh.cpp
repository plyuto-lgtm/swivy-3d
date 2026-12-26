// Small mesh formats: 3DS, OFF, AMF, LightWave, MagicaVoxel and Draco.
#include "Parse.h"
#include "Parallel.h"
#include "Zip.h"
#include "../Vendor/src/pugixml/pugixml.hpp"
#include <draco/compression/decode.h>
#include <functional>
#include <set>
#include <unordered_map>

std::vector<std::array<uint32_t, 3>> triangulate(const Array<Vec3> &pos, const std::vector<uint32_t> &c) {
  std::vector<std::array<uint32_t, 3>> out;
  const uint32_t n = uint32_t(c.size());
  if (n < 3) return out;
  auto fan = [&] { for (uint32_t k = 2; k < n; k++) out.push_back({0, k - 1, k}); };
  Vec3 normal;
  for (uint32_t k = 2; k < n; k++) normal = normal + cross(pos[c[k - 1]] - pos[c[0]], pos[c[k]] - pos[c[0]]);
  auto turn = [&](uint32_t a, uint32_t b, uint32_t d) { return dot(cross(pos[c[b]] - pos[c[a]], pos[c[d]] - pos[c[b]]), normal); };
  bool convex = true;
  for (uint32_t k = 0; k < n && convex; k++) convex = turn(k, (k + 1) % n, (k + 2) % n) >= 0;
  if (convex || n > 2000) { fan(); return out; }
  std::vector<uint32_t> left(n);
  for (uint32_t k = 0; k < n; k++) left[k] = k;
  while (left.size() > 3) {
    const size_t m = left.size();
    size_t ear = m;
    for (size_t k = 0; k < m && ear == m; k++) {
      const uint32_t a = left[(k + m - 1) % m], b = left[k], d = left[(k + 1) % m];
      if (turn(a, b, d) <= 0) continue;
      bool free = true;
      for (uint32_t q : left) {
        if (q == a || q == b || q == d) continue;
        const Vec3 p = pos[c[q]];
        auto side = [&](uint32_t u, uint32_t v) { return dot(cross(pos[c[v]] - pos[c[u]], p - pos[c[u]]), normal) >= 0; };
        if (side(a, b) && side(b, d) && side(d, a)) { free = false; break; }
      }
      if (free) ear = k;
    }
    if (ear == m) break;  // crosses itself
    out.push_back({left[(ear + m - 1) % m], left[ear], left[(ear + 1) % m]});
    left.erase(left.begin() + long(ear));
  }
  for (size_t k = 2; k < left.size(); k++) out.push_back({left[0], left[k - 1], left[k]});
  return out;
}

void addPolygon(const Array<Vec3> &pos, const std::vector<uint32_t> &c, Array<uint32_t> &idx) {
  for (uint32_t i : c) if (i >= pos.size()) return;
  if (c.size() == 3) { idx.insert(idx.end(), c.begin(), c.end()); return; }
  for (auto &t : triangulate(pos, c)) for (uint32_t k : t) idx.push_back(c[k]);
}

namespace {
/// Keeps only the points that these triangles use.
Mesh pick(const Mesh &from, const std::vector<uint32_t> &idx) {
  Mesh s;
  std::unordered_map<uint32_t, uint32_t> at;
  for (uint32_t i : idx) {
    auto [it, fresh] = at.try_emplace(i, uint32_t(s.pos.size()));
    if (fresh) { s.pos.push_back(from.pos[i]); if (!from.uv[0].empty()) s.uv[0].push_back(from.uv[0][i]); }
    s.idx.push_back(it->second);
  }
  return s;
}

/// The next number in a line. False at the end of the line.
bool next(const char *&p, const char *end, double &v) {
  while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == ',')) p++;
  if (p >= end || *p == '\n' || *p == '#' || !(digit(*p) || *p == '-' || *p == '+' || *p == '.')) return false;
  const char *q = p;
  v = number(p);
  return p > q;
}
}  // namespace

// MARK: 3DS

Model load3DS(const std::string &path) {
  Mapped f(path);
  Bytes all(f.data, f.size);
  if (all.le<uint16_t>() != 0x4D4D) throw std::runtime_error("This 3DS file is damaged.");
  all.p = f.data;
  Model m;
  m.up = "z";
  Colors color{m, {}};
  std::map<std::string, int> materials;
  struct Part { std::string material; std::vector<uint16_t> faces; };
  struct Object { std::string name; Mesh mesh; std::vector<uint32_t> idx; std::vector<Part> parts; };
  std::vector<Object> objects;
  // Every chunk: id, length with this header, content.
  std::function<void(Bytes &, const std::function<void(uint16_t, Bytes &)> &)> chunks = [&](Bytes &b, const auto &use) {
    while (b.left() >= 6) {
      const uint16_t id = b.le<uint16_t>();
      const uint32_t n = b.le<uint32_t>();
      if (n < 6) return;
      Bytes c = b.part(std::min<size_t>(n - 6, b.left()));
      use(id, c);
    }
  };
  auto rgb = [&](Bytes &b, std::array<float, 3> &out) {
    chunks(b, [&](uint16_t id, Bytes &c) {
      if (id == 0x0011 || id == 0x0012) for (float &x : out) x = c.le<uint8_t>() / 255.f;
      if (id == 0x0010 || id == 0x0013) for (float &x : out) x = std::clamp(c.le<float>(), 0.f, 1.f);
    });
  };
  auto material = [&](Bytes &b) {
    Material x;
    std::array<float, 3> diffuse{kPlain, kPlain, kPlain};
    float clear = 0;
    std::string file;
    chunks(b, [&](uint16_t id, Bytes &c) {
      if (id == 0xA000) x.name = c.text();
      if (id == 0xA020) rgb(c, diffuse);
      if (id == 0xA050) chunks(c, [&](uint16_t k, Bytes &d) { if (k == 0x0030) clear = d.le<int16_t>() / 100.f; if (k == 0x0031) clear = d.le<float>(); });
      if (id == 0xA200) chunks(c, [&](uint16_t k, Bytes &d) { if (k == 0xA300) file = d.text(); });
    });
    x.base = {srgbToLinear(diffuse[0]), srgbToLinear(diffuse[1]), srgbToLinear(diffuse[2]), std::clamp(1 - clear, 0.05f, 1.f)};
    if (x.base[3] < 0.999f) x.alpha = "blend";
    if (std::string image = resolveTexture(path, file); !image.empty()) {
      x.baseTex.image = int(m.images.size());
      m.images.push_back({{}, image});
      x.base = {1, 1, 1, x.base[3]};
    }
    materials[x.name] = int(m.materials.size());
    m.materials.push_back(x);
    m.original = true;
  };
  auto object = [&](Bytes &b) {
    Object o;
    o.name = b.text();
    chunks(b, [&](uint16_t id, Bytes &c) {
      if (id != 0x4100) return;
      chunks(c, [&](uint16_t k, Bytes &d) {
        if (k == 0x4110) for (size_t n = d.le<uint16_t>(); n--;) { const float x = d.le<float>(), y = d.le<float>(), z = d.le<float>(); o.mesh.pos.push_back({x, y, z}); }
        if (k == 0x4140) for (size_t n = d.le<uint16_t>(); n--;) { const float u = d.le<float>(), v = d.le<float>(); o.mesh.uv[0].push_back({u, 1 - v}); }
        if (k != 0x4120) return;
        for (size_t n = d.le<uint16_t>(); n--; d.le<uint16_t>()) for (int q = 0; q < 3; q++) o.idx.push_back(d.le<uint16_t>());
        chunks(d, [&](uint16_t s, Bytes &e) {
          if (s != 0x4130) return;
          Part p{e.text(), {}};
          for (size_t n = e.le<uint16_t>(); n--;) p.faces.push_back(e.le<uint16_t>());
          o.parts.push_back(std::move(p));
        });
      });
    });
    if (o.mesh.uv[0].size() != o.mesh.pos.size()) o.mesh.uv[0].clear();
    if (!o.idx.empty()) objects.push_back(std::move(o));
  };
  chunks(all, [&](uint16_t id, Bytes &b) {
    if (id != 0x4D4D) return;
    chunks(b, [&](uint16_t id, Bytes &c) {
      if (id == 0x3D3D) chunks(c, [&](uint16_t id, Bytes &d) { if (id == 0xAFFF) material(d); if (id == 0x4000) object(d); });
    });
  });
  for (Object &o : objects) {
    const int layer = int(m.layers.size());
    m.layers.push_back({o.name});
    const size_t n = o.idx.size() / 3;
    std::vector<int> of(n, -1);
    for (const Part &p : o.parts)
      if (auto it = materials.find(p.material); it != materials.end()) for (uint16_t k : p.faces) if (k < n) of[k] = it->second;
    std::map<int, std::vector<uint32_t>> groups;
    for (size_t k = 0; k < n; k++) {
      const uint32_t *t = &o.idx[k * 3];
      if (t[0] < o.mesh.pos.size() && t[1] < o.mesh.pos.size() && t[2] < o.mesh.pos.size()) { auto &g = groups[of[k]]; g.insert(g.end(), t, t + 3); }
    }
    for (auto &[mat, idx] : groups) {
      Mesh s = pick(o.mesh, idx);
      s.layer = layer;
      s.material = mat < 0 ? color(kPlain, kPlain, kPlain) : mat;
      if (m.materials[size_t(s.material)].baseTex.image < 0) s.uv[0].clear();
      m.meshes.push_back(std::move(s));
    }
  }
  return m;
}

// MARK: OFF

Model loadOFF(const std::string &path) {
  Mapped f(path);
  const std::string text(reinterpret_cast<const char *>(f.data), f.size);
  const char *p = text.c_str(), *end = p + text.size();
  // Lines with nothing but a comment don't count.
  auto line = [&] {
    while (p < end) {
      while (p < end && isspace(static_cast<unsigned char>(*p))) p++;
      if (p >= end || *p != '#') return;
      while (p < end && *p != '\n') p++;
    }
  };
  auto skip = [&] { while (p < end && *p != '\n') p++; };
  auto bad = [] { return std::runtime_error("This OFF file is damaged."); };
  line();
  // The first word may name extra numbers per point: ST (texture), C (color), N (normal).
  std::string head;
  while (p < end && isalpha(static_cast<unsigned char>(*p))) head += char(toupper(*p++));
  const size_t off = head.find("OFF");
  if (!head.empty() && off == std::string::npos) throw bad();
  const std::string extra = head.substr(0, off == std::string::npos ? 0 : off);
  if (const char *q = p; true) {
    while (q < end && (*q == ' ' || *q == '\t')) q++;
    if (!strncmp(q, "BINARY", 6)) throw std::runtime_error("Binary OFF files can’t be shown.");
  }
  if (extra.find('4') != std::string::npos) throw std::runtime_error("OFF files with four dimensions can’t be shown.");
  line();
  double nv = 0, nf = 0, v = 0;
  if (!next(p, end, nv) || !next(p, end, nf) || nv < 1 || nf < 0 || nv > double(f.size) || nf > double(f.size)) throw bad();
  skip();
  Model m;
  m.up = "z";
  Colors color{m, {}};
  Mesh base;
  const bool normals = extra.find('N') != std::string::npos, colors = extra.find('C') != std::string::npos;
  auto shade = [&](std::vector<double> &c) {  // 0 to 255 or 0 to 1
    const bool bytes = *std::max_element(c.begin(), c.begin() + 3) > 1;
    for (double &x : c) x = std::clamp(bytes ? x / 255 : x, 0.0, 1.0);
  };
  std::vector<double> row;
  auto read = [&] { row.clear(); line(); while (next(p, end, v)) row.push_back(v); skip(); };
  Origin origin;
  for (size_t i = 0; i < size_t(nv); i++) {
    read();
    if (row.size() < 3) throw bad();
    origin.first(row[0], row[1], row[2]);
    base.pos.push_back(origin(row[0], row[1], row[2]));
    const size_t at = normals ? 6 : 3;
    if (!colors || row.size() < at + 3) continue;
    std::vector<double> c(row.begin() + long(at), row.begin() + long(at + 3));
    shade(c);
    base.col.resize(i, {1, 1, 1, 1});
    base.col.push_back({srgbToLinear(float(c[0])), srgbToLinear(float(c[1])), srgbToLinear(float(c[2])), 1});
    m.original = true;
    if (i % 65536 == 0) progress(0.4 * double(i) / nv);
  }
  if (!base.col.empty()) base.col.resize(base.pos.size(), {1, 1, 1, 1});
  std::map<int, Array<uint32_t>> groups;
  std::vector<uint32_t> corners;
  for (size_t i = 0; i < size_t(nf); i++) {
    read();
    if (row.empty()) break;
    const size_t n = row[0] > 0 && row[0] < double(row.size()) ? size_t(row[0]) : 0;
    if (n < 3) continue;
    corners.clear();
    for (size_t k = 1; k <= n; k++) corners.push_back(row[k] >= 0 && row[k] < nv ? uint32_t(row[k]) : UINT32_MAX);
    int mat = -1;
    if (base.col.empty() && row.size() >= n + 4) {
      std::vector<double> c(row.begin() + long(n + 1), row.begin() + long(n + 4));
      shade(c);
      mat = color(float(c[0]), float(c[1]), float(c[2]));
      m.original = true;
    }
    addPolygon(base.pos, corners, groups[mat]);
    if (i % 65536 == 0) progress(0.4 + 0.4 * double(i) / nf);
  }
  const float plain = base.col.empty() ? kPlain : 1;
  if (nf == 0) {
    base.points = true;
    for (uint32_t i = 0; i < base.pos.size(); i++) base.idx.push_back(i);
    base.material = color(plain, plain, plain);
    m.materials[size_t(base.material)].unlit = true;
    m.meshes.push_back(std::move(base));
    return m;
  }
  for (auto &[mat, idx] : groups) {
    if (idx.empty()) continue;
    Mesh s = groups.size() == 1 ? std::move(base) : pick(base, std::vector<uint32_t>(idx.begin(), idx.end()));
    if (s.idx.empty()) s.idx = std::move(idx);
    s.material = mat < 0 ? color(plain, plain, plain) : mat;
    m.meshes.push_back(std::move(s));
  }
  return m;
}

// MARK: AMF

Model loadAMF(const std::string &path) {
  Mapped f(path);
  std::vector<uint8_t> unpacked;
  if (isZip(f.data, f.size)) {
    Zip zip(path, "This AMF file is damaged.");
    if (!zip.readEnding({".amf", ".xml"}, unpacked)) throw std::runtime_error("This AMF file has no model inside.");
  }
  pugi::xml_document d;
  if (!(unpacked.empty() ? d.load_buffer(f.data, f.size) : d.load_buffer_inplace(unpacked.data(), unpacked.size()))) throw std::runtime_error("This AMF file is damaged.");
  auto root = d.child("amf");
  if (!root) throw std::runtime_error("This AMF file is damaged.");
  Model m;
  m.up = "z";
  const std::string unit = root.attribute("unit").value();
  m.metersPerUnit = unit == "inch" ? 0.0254 : unit == "feet" || unit == "foot" ? 0.3048 : unit == "meter" ? 1 : unit == "micron" ? 1e-6 : 0.001;
  Colors color{m, {}};
  auto read = [](pugi::xml_node n) {
    auto part = [&](const char *k) { return std::clamp(n.child(k).text().as_float(), 0.f, 1.f); };
    return std::array<float, 4>{srgbToLinear(part("r")), srgbToLinear(part("g")), srgbToLinear(part("b")), n.child("a") ? part("a") : 1};
  };
  auto name = [](pugi::xml_node n) {
    for (auto x : n.children("metadata")) if (!strcmp(x.attribute("type").value(), "name")) return std::string(x.text().get());
    return std::string();
  };
  std::map<std::string, std::array<float, 4>> materials;
  for (auto x : root.children("material")) if (x.child("color")) materials[x.attribute("id").value()] = read(x.child("color"));
  std::map<std::string, pugi::xml_node> items;
  std::set<std::string> placed;
  for (auto x : root.children()) if (!strcmp(x.name(), "object") || !strcmp(x.name(), "constellation")) items[x.attribute("id").value()] = x;
  for (auto x : root.children("constellation")) for (auto i : x.children("instance")) placed.insert(i.attribute("objectid").value());

  size_t visits = 0;
  std::function<void(pugi::xml_node, Mat4, int, int)> visit = [&](pugi::xml_node o, Mat4 t, int parent, int depth) {
    if (depth > 32) return;
    if (++visits > 100000) throw std::runtime_error("This model is too large to show.");
    const int layer = int(m.layers.size());
    m.layers.push_back({name(o), parent});
    for (auto i : o.children("instance")) {
      auto it = items.find(i.attribute("objectid").value());
      if (it == items.end()) continue;
      auto num = [&](const char *k) { return i.child(k).text().as_double(); };
      // Turns around X, then Y, then Z, and moves last.
      const double x = num("rx") * M_PI / 180, y = num("ry") * M_PI / 180, z = num("rz") * M_PI / 180;
      Mat4 rx, ry, rz, move;
      rx.m[5] = rx.m[10] = cos(x); rx.m[6] = sin(x); rx.m[9] = -sin(x);
      ry.m[0] = ry.m[10] = cos(y); ry.m[8] = sin(y); ry.m[2] = -sin(y);
      rz.m[0] = rz.m[5] = cos(z); rz.m[1] = sin(z); rz.m[4] = -sin(z);
      move.m[12] = num("deltax"); move.m[13] = num("deltay"); move.m[14] = num("deltaz");
      visit(it->second, t * move * rz * ry * rx, layer, depth + 1);
    }
    for (auto mesh : o.children("mesh")) {
      Mesh base;
      bool points = false;
      for (auto v : mesh.child("vertices").children("vertex")) {
        auto c = v.child("coordinates");
        base.pos.push_back({c.child("x").text().as_float(), c.child("y").text().as_float(), c.child("z").text().as_float()});
        std::array<float, 4> k{1, 1, 1, 1};
        if (v.child("color")) { k = read(v.child("color")); k[3] = 1; points = true; }
        base.col.push_back(k);
      }
      if (!points) base.col.clear();
      for (auto volume : mesh.children("volume")) {
        std::array<float, 4> own{0, 0, 0, -1};
        if (auto it = materials.find(volume.attribute("materialid").value()); it != materials.end()) own = it->second;
        if (o.child("color")) own = read(o.child("color"));
        if (volume.child("color")) own = read(volume.child("color"));
        std::map<int, Array<uint32_t>> groups;
        for (auto tr : volume.children("triangle")) {
          const uint32_t v[3] = {tr.child("v1").text().as_uint(UINT32_MAX), tr.child("v2").text().as_uint(UINT32_MAX), tr.child("v3").text().as_uint(UINT32_MAX)};
          if (v[0] >= base.pos.size() || v[1] >= base.pos.size() || v[2] >= base.pos.size()) continue;
          const auto c = tr.child("color") ? read(tr.child("color")) : own;
          const bool plain = c[3] < 0;
          if (!plain || points) m.original = true;
          auto &g = groups[plain ? (points ? color(1, 1, 1) : color(kPlain, kPlain, kPlain)) : color.linear(c)];
          g.insert(g.end(), v, v + 3);
        }
        for (auto &[mat, idx] : groups) {
          Mesh s, out;
          std::unordered_map<uint32_t, uint32_t> at;
          for (uint32_t i : idx) {
            auto [it, fresh] = at.try_emplace(i, uint32_t(s.pos.size()));
            if (fresh) { s.pos.push_back(base.pos[i]); if (points) s.col.push_back(base.col[i]); }
            s.idx.push_back(it->second);
          }
          out.layer = layer;
          out.material = mat;
          append(out, s, t);
          m.meshes.push_back(std::move(out));
        }
      }
    }
  };
  for (auto x : root.children())
    if ((!strcmp(x.name(), "object") || !strcmp(x.name(), "constellation")) && !placed.count(x.attribute("id").value())) visit(x, Mat4(), -1, 0);
  return m;
}

// MARK: LightWave

Model loadLWO(const std::string &path) {
  Mapped f(path);
  Bytes b(f.data, f.size);
  auto tag = [](Bytes &b) { const uint8_t *p = b.take(4); return std::string(p, p + 4); };
  if (tag(b) != "FORM") throw std::runtime_error("This LightWave file is damaged.");
  b.be<uint32_t>();
  const std::string kind = tag(b);
  if (kind != "LWO2" && kind != "LWO3" && kind != "LWOB") throw std::runtime_error("This LightWave file is damaged.");
  const bool old = kind == "LWOB";
  // Text is padded to an even length.
  auto text = [](Bytes &b) { const uint8_t *from = b.p; std::string s = b.text(); if ((b.p - from) % 2 && b.left()) b.take(1); return s; };
  auto index = [](Bytes &b) -> uint32_t {
    const uint32_t a = b.be<uint16_t>();
    return a < 0xFF00 ? a : (a & 0xFF) << 16 | b.be<uint16_t>();
  };
  struct Polygon { std::vector<uint32_t> corners; int surface = -1; };
  struct Part { std::string name; Array<Vec3> pos; std::vector<Polygon> polygons; size_t from = 0; };
  std::vector<Part> parts(1);
  std::vector<std::string> tags;
  std::map<std::string, std::array<float, 4>> surfaces;
  while (b.left() >= 8) {
    const std::string id = tag(b);
    const uint32_t n = b.be<uint32_t>();
    Bytes c = b.part(std::min<size_t>(n, b.left()));
    if (n % 2 && b.left()) b.take(1);
    Part &part = parts.back();
    if (id == "LAYR") {
      c.take(4 + 12);
      Part next;
      next.name = text(c);
      if (part.pos.empty()) part = std::move(next); else parts.push_back(std::move(next));
    } else if (id == "PNTS") {
      // LightWave is left-handed, so Z changes its side.
      while (c.left() >= 12) { const float x = c.be<float>(), y = c.be<float>(), z = c.be<float>(); part.pos.push_back({x, y, -z}); }
    } else if (id == "POLS") {
      const bool faces = old || [&] { const std::string t = tag(c); return t == "FACE" || t == "PTCH" || t == "SUBD"; }();
      part.from = part.polygons.size();
      while (faces && c.left() >= 2) {
        Polygon p;
        for (uint32_t k = c.be<uint16_t>() & (old ? 0xFFFF : 0x3FF); k--;) p.corners.push_back(old ? c.be<uint16_t>() : index(c));
        if (old) {
          int s = c.be<int16_t>();
          if (s < 0) { c.be<uint16_t>(); s = -s; }  // details on top of the face
          p.surface = s - 1;
        }
        std::reverse(p.corners.begin(), p.corners.end());  // clockwise in the file
        part.polygons.push_back(std::move(p));
      }
    } else if (id == "TAGS" || id == "SRFS") {
      while (c.left()) tags.push_back(text(c));
    } else if (id == "PTAG") {
      if (tag(c) != "SURF") continue;
      while (c.left() >= 4) { const size_t k = part.from + index(c); const int s = c.be<uint16_t>(); if (k < part.polygons.size()) part.polygons[k].surface = s; }
    } else if (id == "SURF") {
      const std::string name = text(c);
      if (!old) text(c);
      std::array<float, 4> k{kPlain, kPlain, kPlain, 1};
      while (c.left() >= 6) {
        const std::string sub = tag(c);
        const uint16_t size = c.be<uint16_t>();
        Bytes s = c.part(std::min<size_t>(size, c.left()));
        if (size % 2 && c.left()) c.take(1);
        if (sub == "COLR") for (int q = 0; q < 3; q++) k[size_t(q)] = std::clamp(old ? s.le<uint8_t>() / 255.f : s.be<float>(), 0.f, 1.f);
        if (sub == "TRAN") k[3] = std::clamp(1 - (old ? s.be<uint16_t>() / 256.f : s.be<float>()), 0.05f, 1.f);
      }
      surfaces[name] = k;
    }
  }
  Model m;
  m.metersPerUnit = 1;
  Colors color{m, {}};
  for (Part &p : parts) {
    const int layer = int(m.layers.size());
    m.layers.push_back({p.name});
    std::map<int, Array<uint32_t>> groups;
    for (const Polygon &g : p.polygons) {
      int mat = -1;
      if (g.surface >= 0 && size_t(g.surface) < tags.size())
        if (auto it = surfaces.find(tags[size_t(g.surface)]); it != surfaces.end()) { mat = color(it->second[0], it->second[1], it->second[2], it->second[3]); m.original = true; }
      addPolygon(p.pos, g.corners, groups[mat < 0 ? color(kPlain, kPlain, kPlain) : mat]);
    }
    Mesh base;
    base.pos = std::move(p.pos);
    for (auto &[mat, idx] : groups) {
      Mesh s = pick(base, std::vector<uint32_t>(idx.begin(), idx.end()));
      s.layer = layer;
      s.material = mat;
      m.meshes.push_back(std::move(s));
    }
  }
  return m;
}

// MARK: MagicaVoxel

Model loadVOX(const std::string &path) {
  Mapped f(path);
  Bytes b(f.data, f.size);
  auto tag = [](Bytes &b) { const uint8_t *p = b.take(4); return std::string(p, p + 4); };
  if (tag(b) != "VOX ") throw std::runtime_error("This VOX file is not a MagicaVoxel model.");
  b.le<uint32_t>();
  using Dict = std::map<std::string, std::string>;
  auto text = [](Bytes &b) { const uint32_t n = b.le<uint32_t>(); const uint8_t *p = b.take(n); return std::string(p, p + n); };
  auto dict = [&](Bytes &b) { Dict d; for (uint32_t n = b.le<uint32_t>(); n--;) { std::string k = text(b); d[k] = text(b); } return d; };
  struct Voxels { int size[3]; std::vector<uint8_t> at; };
  struct Node { char kind = 0; Dict info, frame; std::vector<int> children; };
  std::vector<Voxels> models;
  std::map<int, Node> nodes;
  // The palette that MagicaVoxel uses when the file has none: a color cube, then ramps of red, green, blue and gray.
  std::vector<std::array<uint8_t, 4>> palette{{0, 0, 0, 0}};
  for (int r = 5; r >= 0; r--) for (int g = 5; g >= 0; g--) for (int l = 5; l >= 0; l--) if (r + g + l) palette.push_back({uint8_t(r * 51), uint8_t(g * 51), uint8_t(l * 51), 255});
  for (int k = 0; k < 4; k++) for (int v : {238, 221, 187, 170, 136, 119, 85, 68, 34, 17}) palette.push_back({uint8_t(k == 0 || k == 3 ? v : 0), uint8_t(k == 1 || k == 3 ? v : 0), uint8_t(k == 2 || k == 3 ? v : 0), 255});
  palette.resize(256);
  while (b.left() >= 12) {
    const std::string id = tag(b);
    const uint32_t n = b.le<uint32_t>();
    b.le<uint32_t>();  // size of the chunks inside, which simply come next
    Bytes c = b.part(n);
    if (id == "SIZE") {
      Voxels v;
      for (int &x : v.size) { x = c.le<int>(); if (x < 1 || x > 2048) throw std::runtime_error("This VOX file is damaged."); }
      if (double(v.size[0]) * v.size[1] * v.size[2] > 1e9) throw std::runtime_error("This model is too large to show.");
      v.at.resize(size_t(v.size[0]) * size_t(v.size[1]) * size_t(v.size[2]));
      models.push_back(std::move(v));
    } else if (id == "XYZI" && !models.empty()) {
      Voxels &v = models.back();
      for (uint32_t k = c.le<uint32_t>(); k--;) {
        const uint8_t *p = c.take(4);
        if (p[0] < v.size[0] && p[1] < v.size[1] && p[2] < v.size[2]) v.at[size_t(p[0]) + size_t(v.size[0]) * (p[1] + size_t(v.size[1]) * p[2])] = p[3];
      }
    } else if (id == "RGBA") {
      for (size_t k = 1; k < 256; k++) memcpy(&palette[k], c.take(4), 4);
    } else if (id == "nTRN") {
      Node &x = nodes[c.le<int>()];
      x.kind = 'T';
      x.info = dict(c);
      x.children = {c.le<int>()};
      c.take(8);
      if (c.le<int>() > 0) x.frame = dict(c);
    } else if (id == "nGRP") {
      Node &x = nodes[c.le<int>()];
      x.kind = 'G';
      x.info = dict(c);
      for (uint32_t k = c.le<uint32_t>(); k--;) x.children.push_back(c.le<int>());
    } else if (id == "nSHP") {
      Node &x = nodes[c.le<int>()];
      x.kind = 'S';
      x.info = dict(c);
      if (c.le<uint32_t>() > 0) x.children = {c.le<int>()};
    }
  }
  // Only faces next to empty space, joined into bars of one color.
  std::vector<Mesh> meshes(models.size());
  par(models.size(), 1, [&](size_t, size_t from, size_t to) {
    for (size_t i = from; i < to; i++) {
      const Voxels &v = models[i];
      Mesh &x = meshes[i];
      auto at = [&](const int *p) { for (int k = 0; k < 3; k++) if (p[k] < 0 || p[k] >= v.size[k]) return uint8_t(0); return v.at[size_t(p[0]) + size_t(v.size[0]) * (size_t(p[1]) + size_t(v.size[1]) * size_t(p[2]))]; };
      for (int axis = 0; axis < 3; axis++) for (int side = 0; side < 2; side++) {
        const int run = (axis + 1) % 3, row = (axis + 2) % 3;
        auto face = [&](const int *p) { const uint8_t c = at(p); int q[3] = {p[0], p[1], p[2]}; q[axis] += side ? 1 : -1; return c && !at(q) ? c : uint8_t(0); };
        int p[3];
        for (p[axis] = 0; p[axis] < v.size[axis]; p[axis]++) for (p[row] = 0; p[row] < v.size[row]; p[row]++) for (p[run] = 0; p[run] < v.size[run];) {
          const uint8_t c = face(p);
          const int start = p[run]++;
          if (!c) continue;
          while (p[run] < v.size[run] && face(p) == c) p[run]++;
          const uint32_t base = uint32_t(x.pos.size());
          for (int k = 0; k < 4; k++) {
            float q[3], n[3] = {0, 0, 0};
            q[axis] = float(p[axis] + side); q[run] = float(k == 1 || k == 2 ? p[run] : start); q[row] = float(p[row] + (k >= 2));
            for (int s = 0; s < 3; s++) q[s] -= float(v.size[s] / 2);  // the middle of the model
            n[axis] = side ? 1 : -1;
            x.pos.push_back({q[0], q[1], q[2]});
            x.nrm.push_back({n[0], n[1], n[2]});
            const auto &l = palette[c];
            x.col.push_back({srgbToLinear(l[0] / 255.f), srgbToLinear(l[1] / 255.f), srgbToLinear(l[2] / 255.f), 1});
          }
          for (uint32_t k : side ? std::array<uint32_t, 6>{0, 1, 2, 0, 2, 3} : std::array<uint32_t, 6>{0, 2, 1, 0, 3, 2}) x.idx.push_back(base + k);
        }
      }
    }
  });
  progress(0.7);
  Model m;
  m.up = "z";
  m.original = true;
  m.materials.push_back({});
  m.materials[0].base = {1, 1, 1, 1};
  m.materials[0].roughness = 0.7f;
  auto place = [&](int model, const Mat4 &t, int layer) {
    if (model < 0 || size_t(model) >= meshes.size() || meshes[size_t(model)].pos.empty()) return;
    Mesh out;
    out.layer = layer;
    append(out, meshes[size_t(model)], t);
    m.meshes.push_back(std::move(out));
  };
  size_t visits = 0;
  std::function<void(int, Mat4, std::string, int, int)> visit = [&](int id, Mat4 t, std::string name, int parent, int depth) {
    auto it = nodes.find(id);
    if (it == nodes.end() || depth > 64 || ++visits > 100000) return;
    const Node &n = it->second;
    auto get = [](const Dict &d, const char *k) { auto i = d.find(k); return i == d.end() ? std::string() : i->second; };
    if (get(n.info, "_hidden") == "1") return;
    if (n.kind == 'T') {
      Mat4 own;
      if (std::string r = get(n.frame, "_r"); !r.empty()) {
        // Bits 0-1 and 2-3: where the first two rows have their number. Bits 4-6: its sign.
        const int bits = atoi(r.c_str()), a = bits & 3, c = bits >> 2 & 3, column[3] = {a, c, 3 - a - c};
        if (a < 3 && c < 3 && a != c) for (int row = 0; row < 3; row++) for (int k = 0; k < 3; k++) own.m[k * 4 + row] = column[row] == k ? (bits >> (4 + row) & 1 ? -1 : 1) : 0;
      }
      int x = 0, y = 0, z = 0;
      sscanf(get(n.frame, "_t").c_str(), "%d %d %d", &x, &y, &z);
      own.m[12] = x; own.m[13] = y; own.m[14] = z;
      if (std::string s = get(n.info, "_name"); !s.empty()) name = s;
      for (int c : n.children) visit(c, t * own, name, parent, depth + 1);
      return;
    }
    const int layer = int(m.layers.size());
    m.layers.push_back({name, parent});
    if (n.kind == 'S') for (int c : n.children) place(c, t, layer);
    else for (int c : n.children) visit(c, t, "", layer, depth + 1);
  };
  if (nodes.count(0)) visit(0, Mat4(), "", -1, 0);
  if (m.meshes.empty()) for (size_t i = 0; i < meshes.size(); i++) { m.layers.push_back({}); place(int(i), Mat4(), int(m.layers.size()) - 1); }
  return m;
}

// MARK: Draco

Model loadDraco(const std::string &path) {
  Mapped f(path);
  draco::DecoderBuffer b;
  b.Init(reinterpret_cast<const char *>(f.data), f.size);
  draco::Decoder dec;
  auto type = draco::Decoder::GetEncodedGeometryType(&b);
  if (!type.ok()) throw std::runtime_error("This Draco file is damaged.");
  std::unique_ptr<draco::PointCloud> cloud;
  const draco::Mesh *faces = nullptr;
  if (type.value() == draco::TRIANGULAR_MESH) {
    auto r = dec.DecodeMeshFromBuffer(&b);
    if (!r.ok()) throw std::runtime_error("This Draco file is damaged.");
    auto mesh = std::move(r).value();
    faces = mesh.get();
    cloud = std::move(mesh);
  } else {
    auto r = dec.DecodePointCloudFromBuffer(&b);
    if (!r.ok()) throw std::runtime_error("This Draco file is damaged.");
    cloud = std::move(r).value();
  }
  progress(0.5);
  Model m;
  Mesh x;
  auto read = [&](draco::GeometryAttribute::Type t, int n, auto use) {
    const draco::PointAttribute *a = cloud->GetNamedAttribute(t);
    if (!a || a->num_components() < n) return false;
    for (draco::PointIndex i(0); i < cloud->num_points(); ++i) {
      float v[4] = {0, 0, 0, 1};
      a->ConvertValue<float>(a->mapped_index(i), int8_t(std::min<int>(4, a->num_components())), v);
      use(v);
    }
    return true;
  };
  if (!read(draco::GeometryAttribute::POSITION, 3, [&](float *v) { x.pos.push_back({v[0], v[1], v[2]}); })) throw std::runtime_error("This Draco file has no positions.");
  if (faces) read(draco::GeometryAttribute::NORMAL, 3, [&](float *v) { x.nrm.push_back({v[0], v[1], v[2]}); });
  m.original = read(draco::GeometryAttribute::COLOR, 3, [&](float *v) { x.col.push_back({srgbToLinear(v[0]), srgbToLinear(v[1]), srgbToLinear(v[2]), 1}); });
  Colors color{m, {}};
  const float plain = m.original ? 1 : kPlain;
  x.material = color(plain, plain, plain);
  if (faces) for (draco::FaceIndex i(0); i < faces->num_faces(); ++i) for (int k = 0; k < 3; k++) x.idx.push_back(faces->face(i)[size_t(k)].value());
  if (x.idx.empty()) {
    x.points = true;
    x.nrm.clear();
    m.materials[0].unlit = true;
    for (uint32_t i = 0; i < x.pos.size(); i++) x.idx.push_back(i);
  }
  m.meshes.push_back(std::move(x));
  return m;
}
