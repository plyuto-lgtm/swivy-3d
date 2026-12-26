// Scene formats made of nodes: VRML 1 and 2, X3D and Open Inventor.
#include "Parse.h"
#include "Parallel.h"
#include "Zip.h"
#include "../Vendor/src/pugixml/pugixml.hpp"
#include <functional>
#include <memory>
#include <strings.h>

namespace {
struct Node;
using Ref = std::shared_ptr<Node>;
struct Field { std::vector<double> n; std::vector<std::string> words; };
struct Node {
  std::string type, name;
  std::map<std::string, Field> fields;
  std::vector<Ref> kids;
  const Field *get(const char *k) const { auto i = fields.find(k); return i == fields.end() ? nullptr : &i->second; }
  const std::vector<double> &list(const char *k) const { static const std::vector<double> none; const Field *f = get(k); return f ? f->n : none; }
  double num(const char *k, double other) const { auto &v = list(k); return v.empty() ? other : v[0]; }
  Vec3 vec(const char *k, Vec3 other) const { auto &v = list(k); return v.size() < 3 ? other : Vec3{float(v[0]), float(v[1]), float(v[2])}; }
  std::string word(const char *k) const { const Field *f = get(k); return f && !f->words.empty() ? f->words[0] : ""; }
  bool flag(const char *k, bool other) const { const std::string w = word(k); return w.empty() ? other : !strcasecmp(w.c_str(), "true"); }
  const Node *kid(std::initializer_list<const char *> types) const { for (auto &c : kids) for (auto t : types) if (c->type == t) return c.get(); return nullptr; }
};

// MARK: Reading text

struct Reader {
  const char *p, *end;
  std::map<std::string, Ref> known;

  char peek() {
    while (p < end) {
      if (*p == '#') while (p < end && *p != '\n' && *p != '\r') p++;
      else if (isspace(static_cast<unsigned char>(*p)) || *p == ',' || !*p) p++;
      else return *p;
    }
    return 0;
  }
  static bool stop(char c) { return isspace(static_cast<unsigned char>(c)) || strchr("{}[],\"#", c); }
  std::string word() {
    peek();
    const char *from = p;
    while (p < end && !stop(*p)) p++;
    if (p == from && p < end) p++;  // never stay at the same place
    return std::string(from, p);
  }
  std::string text() {
    std::string s;
    for (p++; p < end && *p != '"'; p++) { if (*p == '\\' && p + 1 < end) p++; s += *p; }
    if (p < end) p++;
    return s;
  }
  bool numeric(char c) const { return digit(c) || ((c == '-' || c == '+' || c == '.') && p + 1 < end && (digit(p[1]) || p[1] == '.')); }
  void skipBlock() {  // from { or [ to its partner
    int depth = 0;
    while (char c = peek()) {
      if (c == '"') { text(); continue; }
      if (c == '{' || c == '[') depth++;
      if (c == '}' || c == ']') depth--;
      p++;
      if (depth <= 0) return;
    }
  }
  /// A node after its type. Also DEF and USE.
  Ref node(std::string type, int depth) {
    if (depth > 400) throw std::runtime_error("This file could not be read. It may be damaged.");
    if (type == "USE") { auto i = known.find(word()); return i == known.end() ? nullptr : i->second; }
    std::string name;
    if (type == "DEF") { name = word(); type = word(); }
    Ref n = std::make_shared<Node>();
    n->type = type;
    n->name = name;
    if (peek() == '{') {
      if (type == "Script") skipBlock();
      else { p++; body(*n, depth); }
    }
    if (!name.empty()) known[name] = n;
    return n;
  }
  bool statement(const std::string &w) {
    if (w == "PROTO") { word(); skipBlock(); if (peek() == '{') skipBlock(); return true; }
    if (w == "EXTERNPROTO") { word(); skipBlock(); if (peek() == '[') skipBlock(); else if (peek() == '"') text(); return true; }
    if (w == "ROUTE") { word(); word(); word(); return true; }
    if (w == "PROFILE" || w == "COMPONENT" || w == "META" || w == "UNIT" || w == "IMPORT" || w == "EXPORT") { while (p < end && *p != '\n' && *p != '\r') p++; return true; }
    return false;
  }
  void body(Node &n, int depth) {
    while (char c = peek()) {
      if (c == '}') { p++; return; }
      if (strchr("{[]\"", c)) { if (c == '"') text(); else if (c == ']') p++; else skipBlock(); continue; }
      const std::string w = word();
      if (statement(w)) continue;
      if (w == "DEF" || w == "USE" || peek() == '{') { if (Ref k = node(w, depth + 1)) n.kids.push_back(k); continue; }
      value(n, w, depth);
    }
  }
  void value(Node &n, const std::string &field, int depth) {
    Field &f = n.fields[field];
    auto one = [&] {
      const char c = peek();
      if (c == '"') f.words.push_back(text());
      else if (numeric(c)) { const char *q = p; f.n.push_back(number(p)); if (p == q) p++; }
      else {
        const std::string w = word();
        if (w == "IS") { word(); return; }
        if (w == "DEF" || w == "USE" || (peek() == '{' && w != "NULL")) { if (Ref k = node(w, depth + 1)) n.kids.push_back(k); }
        else f.words.push_back(w);
      }
    };
    char c = peek();
    if (c == '[') {
      p++;
      while ((c = peek()) && c != ']') { if (c == '}' || c == '{' || c == '[') return; one(); }
      if (c) p++;
    } else if (numeric(c)) while (numeric(peek())) one();
    else if (c && c != '}' && c != ']') one();
  }
};

// MARK: Reading XML

Ref fromXML(pugi::xml_node x, std::map<std::string, Ref> &known, int depth) {
  if (depth > 400) throw std::runtime_error("This file could not be read. It may be damaged.");
  if (const char *use = x.attribute("USE").value(); *use) { auto i = known.find(use); return i == known.end() ? nullptr : i->second; }
  Ref n = std::make_shared<Node>();
  const char *colon = strrchr(x.name(), ':');
  n->type = colon ? colon + 1 : x.name();
  n->name = x.attribute("DEF").value();
  for (auto a : x.attributes()) {
    Field &f = n->fields[a.name()];
    const char *s = a.value(), *q = s;
    while (*q) {
      while (*q && (isspace(static_cast<unsigned char>(*q)) || *q == ',')) q++;
      if (!digit(*q) && *q != '-' && *q != '+' && *q != '.') break;
      const char *from = q;
      f.n.push_back(number(q));
      if (q == from) break;
    }
    if (*q || f.n.empty()) {  // not a list of numbers
      f.n.clear();
      std::string t = s;
      if (size_t b = t.find('"'); b != std::string::npos) t = t.substr(b + 1, t.find('"', b + 1) - b - 1);
      f.words.push_back(t);
    }
  }
  for (auto c : x.children()) if (c.type() == pugi::node_element) if (Ref k = fromXML(c, known, depth + 1)) n->kids.push_back(k);
  if (!n->name.empty()) known[n->name] = n;
  return n;
}

// MARK: Shapes

using RGBA = std::array<float, 4>;
RGBA shade(const std::vector<double> &c, size_t at, double alpha = 1) {
  auto k = [&](size_t i) { return srgbToLinear(float(std::clamp(at + i < c.size() ? c[at + i] : 0.8, 0.0, 1.0))); };
  return {k(0), k(1), k(2), float(alpha)};
}
Mat4 moved(Vec3 v) { Mat4 t; t.m[12] = v.x; t.m[13] = v.y; t.m[14] = v.z; return t; }
Mat4 scaled(Vec3 v) { Mat4 t; t.m[0] = v.x; t.m[5] = v.y; t.m[10] = v.z; return t; }
Mat4 turned(const std::vector<double> &r, double sign = 1) {
  Mat4 t;
  if (r.size() < 4) return t;
  const double n = std::sqrt(r[0] * r[0] + r[1] * r[1] + r[2] * r[2]);
  if (!(n > 0)) return t;
  const double x = r[0] / n, y = r[1] / n, z = r[2] / n, c = std::cos(r[3] * sign), s = std::sin(r[3] * sign), k = 1 - c;
  t.m[0] = c + x * x * k; t.m[1] = y * x * k + z * s; t.m[2] = z * x * k - y * s;
  t.m[4] = x * y * k - z * s; t.m[5] = c + y * y * k; t.m[6] = z * y * k + x * s;
  t.m[8] = x * z * k + y * s; t.m[9] = y * z * k - x * s; t.m[10] = c + z * z * k;
  return t;
}
Mat4 transform(const Node &n, const char *scale) {
  const Vec3 c = n.vec("center", {0, 0, 0});
  return moved(n.vec("translation", {0, 0, 0})) * moved(c) * turned(n.list("rotation")) * turned(n.list("scaleOrientation")) * scaled(n.vec(scale, {1, 1, 1})) *
         turned(n.list("scaleOrientation"), -1) * moved(c * -1);
}
Array<Vec3> points(const std::vector<double> &v) {
  Array<Vec3> out(v.size() / 3);
  for (size_t i = 0; i < out.size(); i++) out[i] = {float(v[i * 3]), float(v[i * 3 + 1]), float(v[i * 3 + 2])};
  return out;
}

/// Polygons in the way VRML writes them: point numbers, and -1 after every polygon.
struct Faces {
  std::vector<double> index;
  std::vector<RGBA> colors;
  std::vector<double> colorIndex;
  bool perCorner = true, ccw = true;
  std::vector<std::array<float, 2>> uv;
  std::vector<double> uvIndex;
};

struct Builder {
  Model m;
  Colors color{m, {}};
  size_t visits = 0, corners = 0;
  bool missing = false;

  void visit() { if (++visits > 3000000) throw std::runtime_error("This model is too large to show."); }
  void add(Mesh &&s, const Mat4 &t, int material, int layer) {
    if (s.idx.empty()) return;
    if ((corners += s.idx.size()) > 450000000) throw std::runtime_error("This model is too large to show.");
    Mesh out;
    out.points = s.points;
    out.layer = layer;
    out.material = material;
    append(out, s, t);
    m.meshes.push_back(std::move(out));
  }
  int white() { return color.linear({1, 1, 1, 1}); }

  void faces(const Array<Vec3> &pos, const Faces &f, const Mat4 &t, int material, int layer) {
    Mesh s;
    const bool own = !f.colors.empty() || !f.uv.empty();
    if (!own) s.pos = pos;
    std::vector<uint32_t> poly;
    size_t from = 0, face = 0;
    auto finish = [&](size_t end) {
      if (poly.size() >= 3) {
        if (!own) {
          if (!f.ccw) std::reverse(poly.begin(), poly.end());
          addPolygon(pos, poly, s.idx);
        } else if (std::all_of(poly.begin(), poly.end(), [&](uint32_t i) { return i < pos.size(); })) {
          const uint32_t base = uint32_t(s.pos.size());
          auto pick = [](const auto &list, const std::vector<double> &index, size_t at, size_t other, auto none) {
            const double i = index.empty() ? double(other) : at < index.size() ? index[at] : -1;
            return i >= 0 && i < double(list.size()) ? list[size_t(i)] : none;
          };
          for (size_t k = 0; k < poly.size(); k++) {
            s.pos.push_back(pos[poly[k]]);
            if (!f.colors.empty()) s.col.push_back(f.perCorner ? pick(f.colors, f.colorIndex, from + k, poly[k], RGBA{1, 1, 1, 1}) : pick(f.colors, f.colorIndex, face, face, RGBA{1, 1, 1, 1}));
            if (!f.uv.empty()) s.uv[0].push_back(pick(f.uv, f.uvIndex, from + k, poly[k], std::array<float, 2>{0, 0}));
          }
          for (auto tri : triangulate(pos, poly)) { if (!f.ccw) std::swap(tri[1], tri[2]); for (uint32_t k : tri) s.idx.push_back(base + k); }
        }
      }
      if (!poly.empty()) face++;
      poly.clear();
      from = end + 1;
    };
    for (size_t i = 0; i < f.index.size(); i++) {
      if (f.index[i] < 0) finish(i);
      else poly.push_back(f.index[i] < 4e9 ? uint32_t(f.index[i]) : UINT32_MAX);
    }
    finish(f.index.size());
    add(std::move(s), t, material, layer);
  }
  void cloud(Array<Vec3> pos, const std::vector<RGBA> &colors, const Mat4 &t, int layer) {
    Mesh s;
    s.points = true;
    s.pos = std::move(pos);
    if (colors.size() >= s.pos.size()) s.col.insert(s.col.end(), colors.begin(), colors.begin() + long(s.pos.size()));
    for (uint32_t i = 0; i < s.pos.size(); i++) s.idx.push_back(i);
    Material x;
    x.unlit = true;
    x.base = s.col.empty() ? RGBA{0.6f, 0.6f, 0.6f, 1} : RGBA{1, 1, 1, 1};
    m.materials.push_back(x);
    add(std::move(s), t, int(m.materials.size()) - 1, layer);
  }
  /// Turns a line of (radius, height) around Y, from top to bottom.
  static Mesh lathe(const std::vector<std::array<double, 2>> &line) {
    constexpr uint32_t kSides = 48;
    Mesh s;
    for (auto [r, y] : line) for (uint32_t k = 0; k < kSides; k++) { const double a = 2 * M_PI * k / kSides; s.pos.push_back({float(r * std::sin(a)), float(y), float(r * std::cos(a))}); }
    for (uint32_t i = 0; i + 1 < line.size(); i++) for (uint32_t k = 0; k < kSides; k++) {
      const uint32_t a = i * kSides + k, b = i * kSides + (k + 1) % kSides, c = a + kSides, d = b + kSides;
      if (line[i][0] > 0) for (uint32_t v : {a, c, b}) s.idx.push_back(v);
      if (line[i + 1][0] > 0) for (uint32_t v : {b, c, d}) s.idx.push_back(v);
    }
    return s;
  }
  static Mesh box(Vec3 v) {
    Mesh s;
    for (int i = 0; i < 8; i++) s.pos.push_back({(i & 1 ? .5f : -.5f) * v.x, (i & 2 ? .5f : -.5f) * v.y, (i & 4 ? .5f : -.5f) * v.z});
    for (uint32_t i : {0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5, 0, 1, 5, 0, 5, 4, 2, 6, 7, 2, 7, 3}) s.idx.push_back(i);
    return s;
  }
  /// The shapes that need no points. False: this is another node.
  bool simple(const Node &g, const Mat4 &t, int material, int layer) {
    auto part = [&](const char *k) { return g.flag(k, true); };
    if (g.type == "Box") add(box(g.vec("size", {2, 2, 2})), t, material, layer);
    else if (g.type == "Cube") add(box({float(g.num("width", 2)), float(g.num("height", 2)), float(g.num("depth", 2))}), t, material, layer);
    else if (g.type == "Sphere") {
      std::vector<std::array<double, 2>> line;
      const double r = g.num("radius", 1);
      for (int i = 0; i <= 24; i++) line.push_back({i % 24 ? r * std::sin(M_PI * i / 24) : 0, r * std::cos(M_PI * i / 24)});
      add(lathe(line), t, material, layer);
    } else if (g.type == "Cylinder" || g.type == "Cone") {
      const bool cone = g.type == "Cone";
      const double r = g.num(cone ? "bottomRadius" : "radius", 1), h = g.num("height", 2) / 2;
      if (!cone && part("top")) add(lathe({{0, h}, {r, h}}), t, material, layer);
      if (part("side")) add(lathe({{cone ? 0 : r, h}, {r, -h}}), t, material, layer);
      if (part("bottom")) add(lathe({{r, -h}, {0, -h}}), t, material, layer);
    } else return false;
    return true;
  }
};

// MARK: VRML 2 and X3D

struct Modern : Builder {
  std::string path;
  std::map<const Node *, int> materials;

  int material(const Node *a) {
    if (!a) return color(0.8f, 0.8f, 0.8f);
    auto [it, fresh] = materials.try_emplace(a, 0);
    if (!fresh) return it->second;
    Material x;
    x.name = a->name;
    x.base = {srgbToLinear(0.8f), srgbToLinear(0.8f), srgbToLinear(0.8f), 1};
    if (auto k = a->kid({"Material", "TwoSidedMaterial", "PhysicalMaterial", "UnlitMaterial"})) {
      const double alpha = std::clamp(1 - k->num("transparency", 0), 0.05, 1.0);
      const char *base = k->type == "PhysicalMaterial" ? "baseColor" : k->type == "UnlitMaterial" ? "emissiveColor" : "diffuseColor";
      if (k->list(base).size() >= 3) x.base = shade(k->list(base), 0, alpha);
      x.base[3] = float(alpha);
      if (alpha < 0.999) x.alpha = "blend";
      if (k->type == "PhysicalMaterial") { x.metallic = float(k->num("metallic", 1)); x.roughness = float(k->num("roughness", 1)); }
      if (auto &e = k->list("emissiveColor"); e.size() >= 3 && k->type != "UnlitMaterial") {
        const RGBA c = shade(e, 0);
        x.emissive = {c[0], c[1], c[2]};
      }
      m.original = true;
    }
    if (auto k = a->kid({"ImageTexture"})) if (const Field *u = k->get("url")) for (const std::string &w : u->words)
      if (std::string file = resolveTexture(path, w); !file.empty()) {
        x.baseTex.image = int(m.images.size());
        m.images.push_back({{}, file});
        x.base = {1, 1, 1, x.base[3]};
        m.original = true;
        break;
      }
    m.materials.push_back(x);
    return it->second = int(m.materials.size()) - 1;
  }

  void shape(const Node &n, const Mat4 &t, int layer) {
    const int mat = material(n.kid({"Appearance"}));
    for (auto &k : n.kids) {
      const Node &g = *k;
      if (g.type == "Appearance" || g.type.rfind("Metadata", 0) == 0) continue;
      if (simple(g, t, mat, layer)) continue;
      const Node *c = g.kid({"Coordinate", "CoordinateDouble"}), *tint = g.kid({"Color", "ColorRGBA"}), *uv = g.kid({"TextureCoordinate"});
      Array<Vec3> pos = c ? points(c->list("point")) : Array<Vec3>();
      Faces f;
      if (tint) { const size_t step = tint->type == "Color" ? 3 : 4; auto &v = tint->list("color"); for (size_t i = 0; i + step <= v.size(); i += step) f.colors.push_back(shade(v, i)); }
      if (g.type == "PointSet") { if (!f.colors.empty()) m.original = true; cloud(std::move(pos), f.colors, t, layer); continue; }
      f.ccw = g.flag("ccw", true);
      f.perCorner = g.flag("colorPerVertex", true);
      auto run = [&](const std::vector<double> &index, size_t n) {  // polygons of n points
        const size_t all = index.empty() ? pos.size() : index.size();
        for (size_t i = 0; i + n <= all; i += n) { for (size_t k = 0; k < n; k++) f.index.push_back(index.empty() ? double(i + k) : index[i + k]); f.index.push_back(-1); }
      };
      auto strips = [&](bool fan) {
        std::vector<double> in = g.list("index"), one;
        if (g.type == "TriangleStripSet" || g.type == "TriangleFanSet") {
          double at = 0;
          for (double n : g.list(fan ? "fanCount" : "stripCount")) { for (double k = 0; k < n && at < double(pos.size()); k++) in.push_back(at++); in.push_back(-1); }
        }
        in.push_back(-1);
        for (double i : in) {
          if (i < 0) { one.clear(); continue; }
          one.push_back(i);
          const size_t n = one.size();
          if (n < 3) continue;
          for (double v : {fan ? one[0] : one[n - 3 + (n % 2 ? 0 : 1)], fan ? one[n - 2] : one[n - 3 + (n % 2 ? 1 : 0)], i, -1.0}) f.index.push_back(v);
        }
      };
      if (g.type == "IndexedFaceSet") { f.index = g.list("coordIndex"); f.colorIndex = g.list("colorIndex"); f.uvIndex = g.list("texCoordIndex"); }
      else if (g.type == "IndexedTriangleSet" || g.type == "TriangleSet") run(g.list("index"), 3);
      else if (g.type == "IndexedQuadSet" || g.type == "QuadSet") run(g.list("index"), 4);
      else if (g.type == "IndexedTriangleStripSet" || g.type == "TriangleStripSet") strips(false);
      else if (g.type == "IndexedTriangleFanSet" || g.type == "TriangleFanSet") strips(true);
      else if (g.type == "ElevationGrid") {
        const double nx = g.num("xDimension", 0), nz = g.num("zDimension", 0), dx = g.num("xSpacing", 1), dz = g.num("zSpacing", 1);
        auto &h = g.list("height");
        if (nx < 2 || nz < 2 || nx * nz > double(h.size())) continue;
        const size_t w = size_t(nx), d = size_t(nz);
        for (size_t j = 0; j < d; j++) for (size_t i = 0; i < w; i++) pos.push_back({float(double(i) * dx), float(h[j * w + i]), float(double(j) * dz)});
        for (size_t j = 0; j + 1 < d; j++) for (size_t i = 0; i + 1 < w; i++)
          for (double v : {double(j * w + i), double((j + 1) * w + i), double((j + 1) * w + i + 1), double(j * w + i + 1), -1.0}) f.index.push_back(v);
      } else { missing |= g.type == "Extrusion" || g.type.rfind("Nurbs", 0) == 0; continue; }
      if (uv && m.materials[size_t(mat)].baseTex.image >= 0) { auto &v = uv->list("point"); for (size_t i = 0; i + 1 < v.size(); i += 2) f.uv.push_back({float(v[i]), 1 - float(v[i + 1])}); }
      if (!f.colors.empty()) m.original = true;
      faces(pos, f, t, f.colors.empty() ? mat : white(), layer);
    }
  }

  void walk(const Node &n, const Mat4 &t, int parent, int depth) {
    visit();
    if (depth > 800) return;
    if (n.type == "Shape") {
      m.layers.push_back({n.name, parent});
      shape(n, t, int(m.layers.size()) - 1);
      return;
    }
    // These hold shapes that are not a part of the picture.
    if (n.type == "ProtoDeclare" || n.type == "Appearance" || n.type == "head") return;
    if (n.type == "Inline") { missing = true; return; }
    if (n.kids.empty()) return;
    m.layers.push_back({n.name, parent});
    const int layer = int(m.layers.size()) - 1;
    const Mat4 here = n.type == "Transform" || n.type == "HAnimJoint" || n.type == "HAnimHumanoid" ? t * transform(n, "scale") : t;
    if (n.type == "Switch" || n.type == "LOD") {
      const double k = n.type == "LOD" ? 0 : n.num("whichChoice", -1);
      if (k >= 0 && k < double(n.kids.size())) walk(*n.kids[size_t(k)], here, layer, depth + 1);
      return;
    }
    for (auto &c : n.kids) walk(*c, here, layer, depth + 1);
  }
};

// MARK: VRML 1 and Open Inventor

struct Classic : Builder {
  // Here every node changes how the nodes after it look.
  struct State {
    std::shared_ptr<Array<Vec3>> pos = std::make_shared<Array<Vec3>>();
    std::vector<RGBA> colors{{srgbToLinear(0.8f), srgbToLinear(0.8f), srgbToLinear(0.8f), 1}};
    std::string binding;
    bool ccw = true;
    Mat4 t;
  };
  void setColors(State &s, const std::vector<double> &c, const std::vector<double> &clear) {
    if (c.size() < 3) return;
    s.colors.clear();
    for (size_t i = 0; i + 2 < c.size(); i += 3) s.colors.push_back(shade(c, i, std::clamp(1 - (clear.empty() ? 0 : clear[std::min(i / 3, clear.size() - 1)]), 0.05, 1.0)));
    m.original = true;
  }
  void walk(const Node &n, State &s, int parent, int depth) {
    visit();
    if (depth > 800) return;
    const std::string &k = n.type;
    auto group = [&](State &in) {
      m.layers.push_back({n.name, parent});
      const int layer = int(m.layers.size()) - 1;
      for (auto &c : n.kids) walk(*c, in, layer, depth + 1);
    };
    if (k == "Separator" || k == "WWWAnchor" || k == "LOD" || k == "LevelOfDetail" || k == "Annotation" || k == "Selection") {
      State in = s;
      if (k != "LOD" && k != "LevelOfDetail") group(in);
      else if (!n.kids.empty()) walk(*n.kids[0], in, parent, depth + 1);
    } else if (k == "TransformSeparator") { const Mat4 t = s.t; group(s); s.t = t; }
    else if (k == "Switch") {
      const double i = n.num("whichChild", -1);
      if (i == -3) group(s);
      else if (i >= 0 && i < double(n.kids.size())) walk(*n.kids[size_t(i)], s, parent, depth + 1);
    } else if (k == "Coordinate3") *(s.pos = std::make_shared<Array<Vec3>>()) = points(n.list("point"));
    else if (k == "Material" || k == "BaseColor") setColors(s, n.list(k == "Material" ? "diffuseColor" : "rgb"), n.list("transparency"));
    else if (k == "MaterialBinding") s.binding = n.word("value");
    else if (k == "ShapeHints") s.ccw = n.word("vertexOrdering") != "CLOCKWISE";
    else if (k == "Transform") s.t = s.t * transform(n, "scaleFactor");
    else if (k == "Translation") s.t = s.t * moved(n.vec("translation", {0, 0, 0}));
    else if (k == "Rotation") s.t = s.t * turned(n.list("rotation"));
    else if (k == "Scale") s.t = s.t * scaled(n.vec("scaleFactor", {1, 1, 1}));
    else if (k == "MatrixTransform") { if (auto &v = n.list("matrix"); v.size() >= 16) { Mat4 t; std::copy_n(v.begin(), 16, t.m); s.t = s.t * t; } }
    else if (k == "RotationXYZ") { const std::string a = n.word("axis"); s.t = s.t * turned({a == "Y" || a == "Z" ? 0. : 1., a == "Y" ? 1. : 0., a == "Z" ? 1. : 0., n.num("angle", 0)}); }
    else if (k == "Group" || k == "Scene" || k == "File") group(s);
    else shape(n, s, parent);
  }
  void shape(const Node &n, const State &s, int parent) {
    const std::string &k = n.type;
    const bool set = k == "IndexedFaceSet" || k == "IndexedTriangleStripSet" || k == "FaceSet" || k == "PointSet";
    if (!set && k != "Cube" && k != "Sphere" && k != "Cylinder" && k != "Cone") return;
    m.layers.push_back({n.name, parent});
    const int layer = int(m.layers.size()) - 1, mat = color.linear(s.colors[0]);
    if (!set) { simple(n, s.t, mat, layer); return; }
    Array<Vec3> pos = *s.pos;
    std::vector<RGBA> colors = s.colors;
    std::string binding = s.binding;
    if (const Node *v = n.kid({"VertexProperty"})) {
      if (v->get("vertex")) pos = points(v->list("vertex"));
      if (!v->word("materialBinding").empty()) binding = v->word("materialBinding");
      if (const auto &c = v->list("orderedRGBA"); !c.empty()) {
        colors.clear();
        for (double d : c) { const uint32_t q = uint32_t(d); colors.push_back({srgbToLinear(float(q >> 24) / 255), srgbToLinear(float(q >> 16 & 255) / 255), srgbToLinear(float(q >> 8 & 255) / 255), 1}); }
        m.original = true;
      }
    }
    const size_t first = size_t(std::max(0.0, n.num("startIndex", 0)));
    if (k == "PointSet") { cloud(std::move(pos), colors.size() > 1 ? colors : std::vector<RGBA>(), s.t, layer); return; }
    Faces f;
    f.ccw = s.ccw;
    const std::vector<double> &in = n.list("coordIndex");
    if (k == "IndexedFaceSet") f.index = in;
    else if (k == "FaceSet") {
      double at = double(first);
      for (double c : n.list("numVertices")) { for (double q = 0; q < c && at < double(pos.size()); q++) f.index.push_back(at++); f.index.push_back(-1); }
    } else {
      std::vector<double> one;
      for (double i : in) {
        if (i < 0) { one.clear(); continue; }
        one.push_back(i);
        if (const size_t c = one.size(); c >= 3) for (double v : {one[c - 3 + (c % 2 ? 0 : 1)], one[c - 3 + (c % 2 ? 1 : 0)], i, -1.0}) f.index.push_back(v);
      }
    }
    if (colors.size() > 1 && !binding.empty() && binding != "OVERALL" && binding != "DEFAULT" && k == "IndexedFaceSet") {
      f.colors = colors;
      f.perCorner = binding.rfind("PER_VERTEX", 0) == 0;
      if (binding.find("INDEXED") != std::string::npos) if (auto &i = n.list("materialIndex"); i.size() > 1) f.colorIndex = i;
    }
    faces(pos, f, s.t, f.colors.empty() ? color.linear(colors[0]) : white(), layer);
  }
};
}  // namespace

Model loadScene(const std::string &path) {
  Mapped f(path);
  std::vector<uint8_t> unpacked;
  if (isGzip(f.data, f.size)) unpacked = gunzip(f.data, f.size);
  const uint8_t *data = unpacked.empty() ? f.data : unpacked.data();
  const size_t size = unpacked.empty() ? f.size : unpacked.size();
  size_t at = size >= 3 && !memcmp(data, "\xEF\xBB\xBF", 3) ? 3 : 0;
  while (at < size && isspace(data[at])) at++;
  progress(0.1);
  auto done = [](Builder &b) {
    if (b.missing) b.m.notice = "Some parts could not be shown.";
    return std::move(b.m);
  };
  Ref root;
  std::string head;
  if (at < size && data[at] == '<') {
    pugi::xml_document d;
    if (!d.load_buffer(data, size)) throw std::runtime_error("This X3D file is damaged.");
    auto scene = d.child("X3D").child("Scene");
    if (!scene) throw std::runtime_error("This X3D file has no scene inside.");
    std::map<std::string, Ref> known;
    root = fromXML(scene, known, 0);
  } else {
    // A copy, because the text needs an end for the numbers.
    const std::string text(reinterpret_cast<const char *>(data) + at, size - at);
    head = text.substr(0, text.find_first_of("\r\n"));
    const bool known = head.rfind("#VRML", 0) == 0 || head.rfind("#X3D", 0) == 0 || head.rfind("#Inventor", 0) == 0;
    if (!known) throw std::runtime_error("This file is not a VRML, X3D or Inventor model.");
    if (head.rfind("#Inventor", 0) == 0 && head.find("ascii") == std::string::npos) throw std::runtime_error("Binary Inventor files can’t be shown.");
    Reader r{text.c_str(), text.c_str() + text.size(), {}};
    root = std::make_shared<Node>();
    root->type = "Scene";
    while (r.peek()) r.body(*root, 0);
  }
  progress(0.5);
  if (head.rfind("#VRML V1", 0) == 0 || head.rfind("#Inventor", 0) == 0) {
    Classic b;
    Classic::State s;
    b.walk(*root, s, -1, 0);
    return done(b);
  }
  Modern b;
  b.path = path;
  b.walk(*root, Mat4(), -1, 0);
  return done(b);
}
