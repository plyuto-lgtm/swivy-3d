// MaterialX: a material without a shape, so it is shown on a ball. Simple values and pictures go to the app as they
// are. Patterns made of many nodes are worked out here and become pictures.
#include "Parallel.h"
#include "../Vendor/src/pugixml/pugixml.hpp"
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include <set>
#include <simd/simd.h>

namespace {
using V = simd_float4;
using Xml = pugi::xml_node;

// MARK: Noise, the same numbers as in the MaterialX library
// It follows the MaterialX and Open Shading Language code, see Vendor/licenses/materialx-noise.txt.

uint32_t rot(uint32_t x, int k) { return x << k | x >> (32 - k); }
uint32_t mixed(uint32_t a, uint32_t b, uint32_t c) {
  c ^= b; c -= rot(b, 14); a ^= c; a -= rot(c, 11); b ^= a; b -= rot(a, 25); c ^= b; c -= rot(b, 16);
  a ^= c; a -= rot(c, 4); b ^= a; b -= rot(a, 14); c ^= b; c -= rot(b, 24);
  return c;
}
uint32_t hash(int x, int y) { const uint32_t s = 0xdeadbeef + (2 << 2) + 13; return mixed(s + uint32_t(x), s + uint32_t(y), s); }
uint32_t hash(int x, int y, int z) { const uint32_t s = 0xdeadbeef + (3 << 2) + 13; return mixed(s + uint32_t(x), s + uint32_t(y), s + uint32_t(z)); }
uint32_t hash(int x, int y, int z, int w) {
  uint32_t a = 0xdeadbeef + (4 << 2) + 13, b = a, c = a;
  a += uint32_t(x); b += uint32_t(y); c += uint32_t(z);
  a -= c; a ^= rot(c, 4); c += b; b -= a; b ^= rot(a, 6); a += c; c -= b; c ^= rot(b, 8); b += a;
  a -= c; a ^= rot(c, 16); c += b; b -= a; b ^= rot(a, 19); a += c; c -= b; c ^= rot(b, 4); b += a;
  return mixed(a + uint32_t(w), b, c);
}
float unit(uint32_t h) { return float(h) / float(0xffffffffu); }
int whole(float x) { return int(std::floor(std::clamp(x, -1e9f, 1e9f))); }
float fade(float t) { return t * t * t * (t * (t * 6 - 15) + 10); }
float slope(uint32_t h, float x, float y) {
  h &= 7;
  const float u = h < 4 ? x : y, v = 2 * (h < 4 ? y : x);
  return (h & 1 ? -u : u) + (h & 2 ? -v : v);
}
float slope(uint32_t h, float x, float y, float z) {
  h &= 15;
  const float u = h < 8 ? x : y, v = h < 4 ? y : h == 12 || h == 14 ? x : z;
  return (h & 1 ? -u : u) + (h & 2 ? -v : v);
}
/// `flat`: only x and y count. Every channel has its own pattern when `n` is more than 1.
V perlin(V p, bool flat, int n) {
  const int X = whole(p.x), Y = whole(p.y), Z = flat ? 0 : whole(p.z);
  const float x = p.x - float(X), y = p.y - float(Y), z = flat ? 0 : p.z - float(Z), u = fade(x), v = fade(y), w = fade(z);
  V out = 0;
  for (int k = 0; k < (flat ? 4 : 8); k++) {
    const int a = k & 1, b = k >> 1 & 1, c = k >> 2;
    const uint32_t h = flat ? hash(X + a, Y + b) : hash(X + a, Y + b, Z + c);
    const float weight = (a ? u : 1 - u) * (b ? v : 1 - v) * (c ? w : 1 - w);
    for (int i = 0; i < (n > 1 ? 3 : 1); i++) {
      const uint32_t q = n > 1 ? h >> (8 * i) & 255 : h;
      out[i] += weight * (flat ? slope(q, x - float(a), y - float(b)) : slope(q, x - float(a), y - float(b), z - float(c)));
    }
  }
  out *= flat ? 0.6616f : 0.9820f;
  return n > 1 ? out : V(out.x);
}
V fractal(V p, bool flat, int n, int octaves, float lacunarity, float diminish) {
  V out = 0;
  float a = 1;
  for (int i = 0; i < std::min(octaves, 12); i++) { out += a * perlin(p, flat, n); a *= diminish; p *= lacunarity; }
  return out;
}
V cells(V p, bool flat, int n) {
  const int x = whole(p.x), y = whole(p.y), z = whole(p.z);
  if (n == 1) return V(unit(flat ? hash(x, y) : hash(x, y, z)));
  V out = 1;
  for (int i = 0; i < 3; i++) out[i] = unit(flat ? hash(x, y, i) : hash(x, y, z, i));
  return out;
}
V worley(V p, bool flat, int n, float jitter) {
  const int X = whole(p.x), Y = whole(p.y), Z = flat ? 0 : whole(p.z);
  float best[3] = {1e6f, 1e6f, 1e6f};
  for (int i = -1; i <= 1; i++) for (int j = -1; j <= 1; j++) for (int k = flat ? 0 : -1; k <= (flat ? 0 : 1); k++) {
    float d = 0;
    for (int a = 0; a < (flat ? 2 : 3); a++) {
      const float r = unit(flat ? hash(X + i, Y + j, a) : hash(X + i, Y + j, Z + k, a));
      const float o = float(a == 0 ? i : a == 1 ? j : k) + 0.5f + (r - 0.5f) * jitter - (p[a] - float(a == 0 ? X : a == 1 ? Y : Z));
      d += o * o;
    }
    if (d < best[0]) { best[2] = best[1]; best[1] = best[0]; best[0] = d; } else if (d < best[1]) { best[2] = best[1]; best[1] = d; } else if (d < best[2]) best[2] = d;
  }
  const V out{std::sqrt(best[0]), std::sqrt(best[1]), std::sqrt(best[2]), 1};
  return n > 1 ? out : V(out.x);
}

// MARK: Colors

float grayOf(V c) { return 0.2722287f * c.x + 0.6740818f * c.y + 0.0536895f * c.z; }
V toHSV(V c) {
  const float hi = std::max({c.x, c.y, c.z}), lo = std::min({c.x, c.y, c.z}), d = hi - lo;
  float h = 0;
  if (d > 0) h = c.x >= hi ? (c.y - c.z) / d : c.y >= hi ? 2 + (c.z - c.x) / d : 4 + (c.x - c.y) / d;
  h /= 6;
  return {h < 0 ? h + 1 : h, hi > 0 ? d / hi : 0, hi, c.w};
}
V fromHSV(V c) {
  if (c.y <= 0) return {c.z, c.z, c.z, c.w};
  const float h = 6 * (c.x - std::floor(c.x)), f = h - std::floor(h), p = c.z * (1 - c.y), q = c.z * (1 - c.y * f), t = c.z * (1 - c.y * (1 - f));
  switch (int(h)) {
    case 0: return {c.z, t, p, c.w};
    case 1: return {q, c.z, p, c.w};
    case 2: return {p, c.z, t, c.w};
    case 3: return {p, q, c.z, c.w};
    case 4: return {t, p, c.z, c.w};
    default: return {c.z, p, q, c.w};
  }
}
V linear(V c) { for (int i = 0; i < 3; i++) c[i] = srgbToLinear(c[i]); return c; }

/// A picture as plain numbers. The first row is the top.
struct Picture {
  size_t w = 0, h = 0;
  std::vector<V> px;
  V at(float u, float v, bool clampU, bool clampV) const {
    auto wrap = [](float x, bool clamp) { return clamp ? std::clamp(x, 0.f, 1.f) : x - std::floor(x); };
    if (!std::isfinite(u + v)) return 0;
    const float x = wrap(u, clampU) * float(w) - 0.5f, y = wrap(1 - v, clampV) * float(h) - 0.5f;
    const float fx = x - std::floor(x), fy = y - std::floor(y);
    auto one = [&](int i, int j) {
      const int W = int(w), H = int(h);
      i = clampU ? std::clamp(i, 0, W - 1) : (i + W) % W; j = clampV ? std::clamp(j, 0, H - 1) : (j + H) % H;
      return px[size_t(j) * w + size_t(i)];
    };
    const int i = int(std::floor(x)), j = int(std::floor(y));
    return simd_mix(simd_mix(one(i, j), one(i + 1, j), V(fx)), simd_mix(one(i, j + 1), one(i + 1, j + 1), V(fx)), V(fy));
  }
};
template <class T> struct Hold { T v; Hold(T v) : v(v) {} ~Hold() { if (v) CFRelease(v); } Hold(const Hold &) = delete; operator T() const { return v; } };

std::shared_ptr<Picture> readPicture(const std::string &path, bool curve) {
  Hold<CFURLRef> url(CFURLCreateFromFileSystemRepresentation(nullptr, reinterpret_cast<const UInt8 *>(path.data()), CFIndex(path.size()), false));
  Hold<CGImageSourceRef> source(url ? CGImageSourceCreateWithURL(url, nullptr) : nullptr);
  Hold<CGImageRef> file(source ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr);
  if (!file) return nullptr;
  Hold<CGColorSpaceRef> flat(CGColorSpaceCreateWithName(kCGColorSpaceExtendedLinearSRGB)), srgb(CGColorSpaceCreateWithName(kCGColorSpaceSRGB));
  // The document says what the numbers mean, not the picture.
  Hold<CGImageRef> image(CGColorSpaceGetModel(CGImageGetColorSpace(file)) == kCGColorSpaceModelRGB ? CGImageCreateCopyWithColorSpace(file, curve ? srgb : flat) : nullptr);
  auto p = std::make_shared<Picture>();
  const size_t W = CGImageGetWidth(file), H = CGImageGetHeight(file), largest = std::max(W, H);
  if (!W || !H) return nullptr;
  p->w = largest > 2048 ? std::max<size_t>(1, W * 2048 / largest) : W;
  p->h = largest > 2048 ? std::max<size_t>(1, H * 2048 / largest) : H;
  p->px.assign(p->w * p->h, V(0));
  Hold<CGContextRef> ctx(CGBitmapContextCreate(p->px.data(), p->w, p->h, 32, p->w * 16, flat, uint32_t(kCGImageAlphaPremultipliedLast) | kCGBitmapFloatComponents | kCGBitmapByteOrder32Little));
  if (!ctx) return nullptr;
  CGContextDrawImage(ctx, CGRectMake(0, 0, double(p->w), double(p->h)), image ? image.v : file.v);
  // Gray pictures have their own curve. Taking it back gives the stored numbers.
  if (!image && !curve) for (V &c : p->px) for (int i = 0; i < 3; i++) c[i] = c[i] <= 0.0031308f ? c[i] * 12.92f : 1.055f * std::pow(c[i], 1 / 2.4f) - 0.055f;
  for (V &c : p->px) if (c.w > 0 && c.w < 1) { const float a = c.w; c /= a; c.w = a; }
  return p;
}

// MARK: Nodes

struct Spot { V uv, pos; };
/// One step. `run` gets one row of every input and writes one row.
struct Step {
  std::vector<int> in;
  int channels = 1;
  bool fixed = false;  // the same everywhere
  V value = 0;
  std::function<void(const V *const *, const Spot *, V *, size_t)> run;
};

struct Scope { Xml graph, call; const Scope *outer = nullptr; };

struct Reader {
  pugi::xml_document doc;
  std::vector<std::unique_ptr<pugi::xml_document>> included;
  Xml root;
  std::string path;
  std::vector<Step> steps;
  std::vector<std::unique_ptr<Scope>> scopes;
  std::map<std::tuple<void *, const Scope *, std::string>, int> known;
  std::map<std::pair<void *, const Scope *>, const Scope *> opened;
  std::map<std::pair<std::string, bool>, std::shared_ptr<Picture>> pictures;
  Scope top;
  bool missing = false, partial = false;
  int depth = 0;

  static std::string attr(Xml n, const char *a) { return n.attribute(a).value(); }
  static std::string plain(const std::string &s) { const size_t c = s.rfind(':'); return c == std::string::npos ? s : s.substr(c + 1); }
  static Xml named(Xml parent, const std::string &name) {
    if (name.empty()) return {};
    if (Xml n = parent.find_child_by_attribute("name", name.c_str())) return n;
    for (Xml c : parent.children()) if (plain(attr(c, "name")) == plain(name)) return c;
    return {};
  }
  static Xml input(Xml n, const std::string &name) {
    for (Xml c : n.children()) if (attr(c, "name") == name) { const std::string k = c.name(); if (k == "input" || k == "parameter" || k == "bindinput" || k == "token") return c; }
    return {};
  }
  static int channelsOf(const std::string &type) {
    return type == "color3" || type == "vector3" ? 3 : type == "color4" || type == "vector4" ? 4 : type == "vector2" ? 2 : 1;
  }
  static std::string inherited(Xml n, const char *a) { for (; n; n = n.parent()) if (n.attribute(a)) return n.attribute(a).value(); return ""; }

  int add(Step s) {
    if (steps.size() > 20000) throw std::runtime_error("This material is too large to show.");
    s.fixed = s.fixed || (s.run && !s.in.empty() && std::all_of(s.in.begin(), s.in.end(), [&](int i) { return steps[size_t(i)].fixed; }));
    if (s.fixed && s.run) {
      std::vector<const V *> in;
      for (int i : s.in) in.push_back(&steps[size_t(i)].value);
      const Spot p{};
      s.run(in.data(), &p, &s.value, 1);
      s.run = nullptr;
      s.in.clear();
    }
    steps.push_back(std::move(s));
    return int(steps.size()) - 1;
  }
  int constant(V v, int channels) { Step s; s.fixed = true; s.value = v; s.channels = channels; return add(std::move(s)); }
  template <class F> int each(std::vector<int> in, int channels, F f) {
    Step s;
    s.in = std::move(in);
    s.channels = channels;
    const size_t n = s.in.size();
    s.run = [f, n, channels](const V *const *a, const Spot *p, V *out, size_t count) {
      V v[12] = {};
      for (size_t i = 0; i < count; i++) {
        for (size_t k = 0; k < n; k++) v[k] = a[k][i];
        const V r = f(v, p[i]);
        out[i] = channels == 1 ? V(r.x) : r;
      }
    };
    return add(std::move(s));
  }
  static V parse(const std::string &text, int channels) {
    if (text == "true") return 1;
    V v = 0;
    int n = 0;
    for (const char *p = text.c_str(); *p && n < 4;) {
      char *e;
      const float f = std::strtof(p, &e);
      if (e == p) { p++; continue; }
      v[n++] = std::isfinite(f) ? f : 0;
      p = e;
    }
    if (n <= 1) return channels == 4 ? V{v.x, v.x, v.x, 1} : V(v.x);
    if (n == 3) v.w = 1;
    return v;
  }

  /// Follows an input to what it is connected to. Gives the input that has a plain value, or the node.
  struct Found { Xml in, node; std::string output; const Scope *scope = nullptr; };
  Found follow(Xml in, const Scope *s, int steps = 0) {
    if (!in || steps > 50) return {};
    std::string name = attr(in, "nodename"), graph = attr(in, "nodegraph"), out = attr(in, "output"), face = attr(in, "interfacename");
    if (!face.empty()) {
      if (s->call) if (Xml x = input(s->call, face)) return follow(x, s->outer, steps + 1);
      if (Xml x = input(s->graph, face)) return follow(x, s->outer ? s->outer : s, steps + 1);
      if (Xml def = named(root, attr(s->graph, "nodedef"))) if (Xml x = input(def, face)) return {x, {}, "", s};
      return in.attribute("value") ? Found{in, {}, "", s} : Found{};
    }
    if (!name.empty()) {
      Xml n = named(s->graph, name);
      if (!n) n = named(root, name);
      if (n && !strcmp(n.name(), "nodegraph")) graph = name; else return n ? Found{{}, n, out, s} : Found{};
    }
    if (!graph.empty()) {
      Xml g = named(root, graph);
      if (!g) return {};
      const Scope *&inner = opened[{g.internal_object(), nullptr}];
      if (!inner) { scopes.push_back(std::make_unique<Scope>(Scope{g, {}, &top})); inner = scopes.back().get(); }
      Xml o = out.empty() ? g.child("output") : named(g, out);
      return follow(o, inner, steps + 1);
    }
    if (!out.empty() && !in.attribute("value")) { Xml o = named(s->graph, out); if (!o) o = named(root, out); return o == in ? Found{} : follow(o, s, steps + 1); }
    return {in, {}, "", s};
  }

  std::string text(Xml n, const char *name, const Scope *s) {
    const Found f = follow(input(n, name), s);
    return f.in ? attr(f.in, "value") : "";
  }
  /// The step for an input, or -1 when the file does not have it.
  int get(Xml in, const Scope *s, int channels = 0) {
    const Found f = follow(in, s);
    int at = -1;
    if (f.node) at = node(f.node, f.output, f.scope);
    else if (f.in && f.in.attribute("value")) {
      const std::string type = attr(f.in, "type");
      const int n = type.empty() ? std::max(channels, 1) : channelsOf(type);
      V v = parse(attr(f.in, "value"), n);
      if (!type.compare(0, 5, "color") && inherited(f.in, "colorspace") == "srgb_texture") v = linear(v);
      at = constant(v, n);
    }
    const std::string part = attr(in, "channels");  // before 1.38 an input could pick channels
    return at >= 0 && !part.empty() ? pick(at, part, channelsOf(attr(in, "type"))) : at;
  }
  int get(Xml n, const char *name, const Scope *s, V other, int channels = 1) {
    const int i = get(input(n, name), s, channels);
    return i >= 0 ? i : constant(other, channels);
  }
  int pick(int from, const std::string &which, int channels) {
    std::array<int, 4> k{0, 0, 0, 0};
    for (size_t i = 0; i < 4 && !which.empty(); i++) {
      const char c = which[std::min(i, which.size() - 1)];
      k[i] = c == 'r' || c == 'x' ? 0 : c == 'g' || c == 'y' ? 1 : c == 'b' || c == 'z' ? 2 : c == 'a' || c == 'w' ? 3 : c == '1' ? 5 : 4;
    }
    return each({from}, channels, [k](V *v, const Spot &) { V o; for (int i = 0; i < 4; i++) o[i] = k[size_t(i)] == 4 ? 0 : k[size_t(i)] == 5 ? 1 : v[0][k[size_t(i)]]; return o; });
  }

  struct File { std::string path; bool curve = false; };
  File file(Xml n, const char *name, const Scope *s) {
    const Found f = follow(input(n, name), s);
    if (!f.in) return {};
    std::string prefix;
    for (Xml x = f.in; x; x = x.parent()) prefix = attr(x, "fileprefix") + prefix;
    File out;
    std::string ref = prefix + attr(f.in, "value");
    if (ref.empty()) return {};
    out.path = resolveTexture(path, ref);
    for (const char *mark : {"<UDIM>", "<UVTILE>"}) if (const size_t at = ref.find(mark); at != std::string::npos) { ref.replace(at, strlen(mark), *mark == '<' && mark[2] == 'D' ? "1001" : "u1_v1"); out.path = resolveTexture(path, ref); }
    missing |= out.path.empty();
    const std::string space = inherited(f.in, "colorspace");
    out.curve = channelsOf(attr(n, "type")) >= 3 && attr(n, "type").compare(0, 6, "vector") && (space.empty() || space == "srgb_texture");
    if (!strcmp(n.name(), "UsdUVTexture")) out.curve = text(n, "sourceColorSpace", s) == "sRGB" || (attr(n, "sourceColorSpace").empty() && space == "srgb_texture");
    return out;
  }
  static bool isPicture(const std::string &k) {
    return k == "image" || k == "tiledimage" || k == "UsdUVTexture" || k == "gltf_image" || k == "gltf_colorimage" || k == "triplanarprojection";
  }
  int texcoord() {
    static const auto f = [](V *, const Spot &p) { return p.uv; };
    return each({}, 2, f);
  }
  int coord(Xml n, const Scope *s) {
    for (const char *name : {"texcoord", "st"}) { const int i = get(input(n, name), s); if (i >= 0) return i; }
    return texcoord();
  }
  int place(Xml n, const Scope *s) {
    // First around the pivot, then size, turn and move.
    const bool gltf = !strncmp(n.name(), "gltf", 4);
    return each({coord(n, s), get(n, "pivot", s, gltf ? V{0, 1, 0, 0} : V(0), 2), get(n, "scale", s, 1, 2), get(n, "rotate", s, 0), get(n, "offset", s, 0, 2)}, 2, [gltf](V *v, const Spot &) {
      const float a = (gltf ? -1 : 1) * v[3].x * float(M_PI) / 180, c = std::cos(a), d = std::sin(a);
      V p = v[0] - v[1];
      if (gltf) p *= v[2]; else p /= simd_select(v[2], V(1), v[2] == 0);
      V r{c * p.x + d * p.y, -d * p.x + c * p.y, 0, 0};
      return gltf ? V{r.x + v[4].x, r.y - v[4].y, 0, 0} + v[1] : r - v[4] + v[1];
    });
  }
  int image(Xml n, const std::string &kind, const std::string &output, const Scope *s, int channels) {
    const File f = file(n, kind == "triplanarprojection" ? "filex" : "file", s);
    int uv = !strncmp(kind.c_str(), "gltf", 4) ? place(n, s) : coord(n, s);
    if (kind == "tiledimage") uv = each({uv, get(n, "uvtiling", s, 1, 2), get(n, "uvoffset", s, 0, 2)}, 2, [](V *v, const Spot &) { return v[0] * v[1] - v[2]; });
    const int other = get(n, kind == "UsdUVTexture" ? "fallback" : "default", s, kind == "UsdUVTexture" ? V{0, 0, 0, 1} : V(0), channels);
    if (f.path.empty()) return other;
    auto &p = pictures[{f.path, f.curve}];
    if (!p) p = readPicture(f.path, f.curve);
    if (!p) { missing = true; return other; }
    const bool clampU = text(n, "uaddressmode", s) == "clamp" || text(n, "wrapS", s) == "clamp", clampV = text(n, "vaddressmode", s) == "clamp" || text(n, "wrapT", s) == "clamp";
    const bool usd = kind == "UsdUVTexture", factor = kind == "gltf_colorimage" || kind == "gltf_image";
    const int all = usd || kind == "gltf_colorimage" ? 4 : channels;
    int out = each({uv, usd ? get(n, "scale", s, 1, 4) : factor ? get(n, kind == "gltf_image" ? "factor" : "color", s, 1, 4) : constant(1, 4), usd ? get(n, "bias", s, 0, 4) : constant(0, 4)}, all,
                   [p, clampU, clampV](V *v, const Spot &) { return p->at(v[0].x, v[0].y, clampU, clampV) * v[1] + v[2]; });
    if (usd && output != "rgb" && output != "rgba" && !output.empty()) out = pick(out, output, 1);
    if (kind == "gltf_colorimage" && output == "outa") out = pick(out, "a", 1);
    return out;
  }

  int node(Xml n, const std::string &output, const Scope *s) {
    const auto key = std::make_tuple(static_cast<void *>(n.internal_object()), s, output);
    if (const auto k = known.find(key); k != known.end()) return k->second;
    known[key] = -1;  // a circle ends here
    if (++depth > 200) throw std::runtime_error("This MaterialX file is damaged.");
    int out = make(n, output, s);
    depth--;
    return known[key] = out;
  }

  int make(Xml n, const std::string &output, const Scope *s) {
    const std::string kind = plain(n.name()), type = attr(n, "type");
    int channels = channelsOf(type);
    // Nodes that the file explains itself
    for (Xml g : root.children("nodegraph")) {
      const std::string def = attr(g, "nodedef");
      if (def.empty()) continue;
      const Xml d = named(root, def);
      if (plain(attr(d, "node")) != kind || (attr(n, "nodedef") != "" && attr(n, "nodedef") != def)) continue;
      Xml o = output.empty() ? g.child("output") : named(g, output);
      if (type != "multioutput" && !type.empty() && attr(o, "type") != type) continue;
      const Scope *&inner = opened[{n.internal_object(), s}];
      if (!inner) { scopes.push_back(std::make_unique<Scope>(Scope{g, n, s})); inner = scopes.back().get(); }
      return get(o, inner, channels);
    }
    if (isPicture(kind)) return image(n, kind, output, s, channels);
    auto in = [&](const char *name, V other = 0, int c = 0) { return get(n, name, s, other, c ? c : channels); };
    auto one = [&](const char *name, float other = 0) { return get(n, name, s, other, 1); };
#define EACH(list, ...) each(std::vector<int> list, channels, [=](V *v, const Spot &p) -> V { (void)p; __VA_ARGS__; })
    if (kind == "constant") return in("value");
    if (kind == "texcoord" || (kind == "geompropvalue" && channels == 2) || kind == "UsdPrimvarReader") return texcoord();
    if (kind == "position") return EACH({}, return p.pos);
    if (kind == "normal" || kind == "bitangent" || kind == "tangent") return EACH({}, V o = p.pos; o.w = 0; return o);
    if (kind == "geomcolor") return constant(1, channels);
    if (kind == "add") return EACH(({in("in1"), in("in2")}), return v[0] + v[1]);
    if (kind == "subtract") return EACH(({in("in1"), in("in2")}), return v[0] - v[1]);
    if (kind == "multiply") return EACH(({in("in1"), in("in2", 1)}), return v[0] * v[1]);
    if (kind == "divide") return EACH(({in("in1"), in("in2", 1)}), return v[0] / simd_select(v[1], V(1), v[1] == 0));
    if (kind == "modulo") return EACH(({in("in1"), in("in2", 1)}), const V d = simd_select(v[1], V(1), v[1] == 0); return v[0] - d * simd::floor(v[0] / d));
    if (kind == "power" || kind == "safepower") return EACH(({in("in1"), in("in2", 1)}), V o; for (int i = 0; i < 4; i++) { o[i] = std::copysign(std::pow(std::fabs(v[0][i]), v[1][i]), v[0][i]); } return o);
    if (kind == "min") return EACH(({in("in1"), in("in2")}), return simd_min(v[0], v[1]));
    if (kind == "max") return EACH(({in("in1"), in("in2")}), return simd_max(v[0], v[1]));
    if (kind == "invert") return EACH(({in("in"), in("amount", 1)}), return v[1] - v[0]);
    if (kind == "absval") return EACH(({in("in")}), return simd_abs(v[0]));
    if (kind == "sign") return EACH(({in("in")}), return simd_sign(v[0]));
    if (kind == "floor") return EACH(({in("in")}), return simd::floor(v[0]));
    if (kind == "ceil") return EACH(({in("in")}), return simd::ceil(v[0]));
    if (kind == "round") return EACH(({in("in")}), return simd::floor(v[0] + 0.5f));
    if (kind == "fract") return EACH(({in("in")}), return simd_fract(v[0]));
    if (kind == "normalize") return EACH(({in("in")}), const float l = channels == 2 ? std::hypot(v[0].x, v[0].y) : simd_length(v[0].xyz); return l > 0 ? v[0] / l : v[0]);
#define EACH1(name, other, expr) if (kind == name) return EACH(({in("in", other)}), V o; for (int i = 0; i < 4; i++) { const float x = v[0][i]; o[i] = expr; } return o)
    EACH1("sin", 0, std::sin(x));
    EACH1("cos", 0, std::cos(x));
    EACH1("tan", 0, std::tan(x));
    EACH1("asin", 0, std::asin(std::clamp(x, -1.f, 1.f)));
    EACH1("acos", 0, std::acos(std::clamp(x, -1.f, 1.f)));
    EACH1("sqrt", 0, std::sqrt(std::max(x, 0.f)));
    EACH1("ln", 1, std::log(std::max(x, 1e-20f)));
    EACH1("exp", 0, std::exp(x));
    EACH1("trianglewave", 0, 1 - std::fabs(2 * (x - std::floor(x)) - 1));
#undef EACH1
    if (kind == "atan2") return EACH(({in("iny"), in("inx", 1)}), V o; for (int i = 0; i < 4; i++) { o[i] = std::atan2(v[0][i], v[1][i]); } return o);
    if (kind == "clamp") return EACH(({in("in"), in("low"), in("high", 1)}), return simd_min(simd_max(v[0], v[1]), v[2]));
    if (kind == "mix") return EACH(({in("bg"), in("fg"), in("mix")}), return v[0] + (v[1] - v[0]) * v[2]);
    if (kind == "plus") return EACH(({in("bg"), in("fg"), one("mix", 1)}), return v[0] + v[1] * v[2].x);
    if (kind == "minus") return EACH(({in("bg"), in("fg"), one("mix", 1)}), return v[0] - v[1] * v[2].x);
    if (kind == "difference") return EACH(({in("bg"), in("fg"), one("mix", 1)}), return simd_mix(v[0], simd_abs(v[0] - v[1]), v[2]));
    if (kind == "screen") return EACH(({in("bg"), in("fg"), one("mix", 1)}), return simd_mix(v[0], 1 - (1 - v[0]) * (1 - v[1]), v[2]));
    if (kind == "overlay") return EACH(({in("bg"), in("fg"), one("mix", 1)}), return simd_mix(v[0], simd_select(1 - 2 * (1 - v[0]) * (1 - v[1]), 2 * v[0] * v[1], v[0] < 0.5f), v[2]));
    if (kind == "remap" || kind == "range") {
      const bool limit = kind == "range" && text(n, "doclamp", s) == "true";
      return EACH(({in("in"), in("inlow"), in("inhigh", 1), in("outlow"), in("outhigh", 1), in("gamma", 1)}), const V d = v[2] - v[1];
        V t = (v[0] - v[1]) / simd_select(d, V(1), d == 0);
        for (int i = 0; i < 4; i++) if (v[5][i] != 1 && v[5][i] > 0) t[i] = std::copysign(std::pow(std::fabs(t[i]), 1 / v[5][i]), t[i]);
        if (limit) t = simd_clamp(t, V(0), V(1));
        return v[3] + (v[4] - v[3]) * t);
    }
    if (kind == "smoothstep") return EACH(({in("in"), in("low"), in("high", 1)}), const V d = v[2] - v[1]; const V t = simd_clamp((v[0] - v[1]) / simd_select(d, V(1e-6f), d == 0), V(0), V(1)); return t * t * (3 - 2 * t));
    if (kind == "contrast") return EACH(({in("in"), in("amount", 1), in("pivot", 0.5f)}), return (v[0] - v[2]) * v[1] + v[2]);
    if (kind == "luminance") return EACH(({in("in")}), const float g = grayOf(v[0]); return V{g, g, g, v[0].w});
    if (kind == "saturate") return EACH(({in("in"), one("amount", 1)}), const float g = grayOf(v[0]); V o = g + (v[0] - g) * v[1].x; o.w = v[0].w; return o);
    if (kind == "rgbtohsv") return EACH(({in("in")}), return toHSV(v[0]));
    if (kind == "hsvtorgb") return EACH(({in("in")}), return fromHSV(v[0]));
    if (kind == "hsvadjust") return EACH(({in("in"), get(n, "amount", s, V{0, 1, 1, 0}, 3)}), V c = toHSV(v[0]); c.x += v[1].x; c.y *= v[1].y; c.z *= v[1].z; return fromHSV(c));
    if (kind == "ifgreater" || kind == "ifgreatereq" || kind == "ifequal") {
      const int how = kind == "ifgreater" ? 0 : kind == "ifequal" ? 2 : 1;
      return EACH(({one("value1", 1), one("value2"), in("in1"), in("in2")}), const float a = v[0].x, b = v[1].x; return (how == 0 ? a > b : how == 1 ? a >= b : a == b) ? v[2] : v[3]);
    }
    if (kind == "switch") return EACH(({one("which"), in("in1"), in("in2"), in("in3"), in("in4"), in("in5"), in("in6"), in("in7"), in("in8"), in("in9"), in("in10")}), return v[1 + std::clamp(whole(v[0].x), 0, 9)]);
    if (kind == "convert" || kind == "dot") {
      const int from = in("in");
      const bool full = steps[size_t(from)].channels == 3 && channels == 4;
      return EACH(({from}), V o = v[0]; if (full) o.w = 1; return o);
    }
    if (kind == "combine2" || kind == "combine3" || kind == "combine4") {
      const int a = in("in1", 0, 1), b = in("in2", 0, 1);
      const int first = steps[size_t(a)].channels;
      if (first == 1) return EACH(({a, b, in("in3", 0, 1), in("in4", 1, 1)}), return (V{v[0].x, v[1].x, v[2].x, v[3].x}));
      return EACH(({a, b}), V o = v[0]; for (int i = first; i < 4; i++) o[i] = v[1][i - first]; return o);
    }
    if (kind == "separate2" || kind == "separate3" || kind == "separate4") return pick(in("in", 0, 4), output.empty() ? "x" : output.substr(output.size() - 1), 1);
    if (kind == "extract") return EACH(({in("in", 0, 4), one("index")}), return V(v[0][std::clamp(whole(v[1].x), 0, 3)]));
    if (kind == "swizzle") return pick(in("in", 0, 4), text(n, "channels", s), channels);
    if (kind == "magnitude") return each({in("in", 0, 3)}, 1, [w = steps[size_t(in("in", 0, 3))].channels](V *v, const Spot &) { float d = 0; for (int i = 0; i < w; i++) d += v[0][i] * v[0][i]; return V(std::sqrt(d)); });
    if (kind == "dotproduct" || kind == "distance") {
      const int a = in("in1", 0, 3), b = in("in2", 0, 3), w = std::max(2, steps[size_t(a)].channels);
      const bool far = kind == "distance";
      return EACH(({a, b}), float d = 0; for (int i = 0; i < w; i++) d += far ? (v[0][i] - v[1][i]) * (v[0][i] - v[1][i]) : v[0][i] * v[1][i]; return V(far ? std::sqrt(d) : d));
    }
    if (kind == "crossproduct") return EACH(({in("in1"), in("in2")}), return simd_make_float4(simd_cross(v[0].xyz, v[1].xyz), 0));
    if (kind == "place2d") return place(n, s);
    if (kind == "rotate2d") return EACH(({in("in"), one("amount")}), const float a = v[1].x * float(M_PI) / 180, c = std::cos(a), d = std::sin(a); return (V{c * v[0].x + d * v[0].y, -d * v[0].x + c * v[0].y, 0, 0}));
    if (kind == "rotate3d") return EACH(({in("in"), one("amount"), get(n, "axis", s, V{0, 1, 0, 0}, 3)}), const float a = v[1].x * float(M_PI) / 180, c = std::cos(a);
      const simd_float3 k = simd_length(v[2].xyz) > 0 ? simd_normalize(v[2].xyz) : simd_make_float3(0, 1, 0), q = v[0].xyz;
      return simd_make_float4(q * c + simd_cross(k, q) * std::sin(a) + k * simd_dot(k, q) * (1 - c), 0));
    const bool flat = kind.size() > 2 && kind.substr(kind.size() - 2) == "2d";
    const std::string noise = kind.size() > 2 && (flat || kind.substr(kind.size() - 2) == "3d") ? kind.substr(0, kind.size() - 2) : "";
    if (noise == "noise" || noise == "fractal" || noise == "cellnoise" || noise == "worleynoise" || noise == "unifiednoise") {
      int at = flat ? coord(n, s) : get(input(n, "position"), s);
      if (at < 0) at = each({}, 3, [](V *, const Spot &p) { return p.pos; });
      if (noise == "noise") return EACH(({at, in("amplitude", 1), one("pivot")}), return perlin(v[0], flat, channels) * v[1] + v[2].x);
      if (noise == "fractal") return EACH(({at, in("amplitude", 1), one("octaves", 3), one("lacunarity", 2), one("diminish", 0.5f)}), return fractal(v[0], flat, channels, whole(v[2].x), v[3].x, v[4].x) * v[1]);
      if (noise == "cellnoise") return EACH(({at}), return cells(v[0], flat, channels));
      if (noise == "worleynoise") return EACH(({at, one("jitter", 1)}), return worley(v[0], flat, channels, v[1].x));
      return EACH(({at, get(n, "freq", s, 1, 3), get(n, "offset", s, 0, 3), one("type"), one("jitter", 1), one("octaves", 3), one("lacunarity", 2), one("diminish", 0.5f), one("outmin"), one("outmax", 1)}),
        const V q = v[0] * v[1] + v[2]; const int t = whole(v[3].x);
        const float r = t == 0 ? perlin(q, flat, 1).x * 0.5f + 0.5f : t == 1 ? cells(q, flat, 1).x : t == 2 ? worley(q, flat, 1, v[4].x).x : fractal(q, flat, 1, whole(v[5].x), v[6].x, v[7].x).x;
        return V(v[8].x + (v[9].x - v[8].x) * r));
    }
    if (kind == "ramplr") return EACH(({coord(n, s), in("valuel"), in("valuer")}), return simd_mix(v[1], v[2], V(std::clamp(v[0].x, 0.f, 1.f))));
    if (kind == "ramptb") return EACH(({coord(n, s), in("valuet"), in("valueb")}), return simd_mix(v[2], v[1], V(std::clamp(v[0].y, 0.f, 1.f))));
    if (kind == "ramp4") return EACH(({coord(n, s), in("valuetl"), in("valuetr"), in("valuebl"), in("valuebr")}), const V x(std::clamp(v[0].x, 0.f, 1.f)), y(std::clamp(v[0].y, 0.f, 1.f)); return simd_mix(simd_mix(v[3], v[4], x), simd_mix(v[1], v[2], x), y));
    if (kind == "splitlr") return EACH(({coord(n, s), in("valuel"), in("valuer"), one("center", 0.5f)}), return v[0].x < v[3].x ? v[1] : v[2]);
    if (kind == "splittb") return EACH(({coord(n, s), in("valuet"), in("valueb"), one("center", 0.5f)}), return v[0].y < v[3].x ? v[2] : v[1]);
    if (kind == "checkerboard") return EACH(({coord(n, s), in("color1", 1), in("color2"), get(n, "uvtiling", s, 8, 2), get(n, "uvoffset", s, 0, 2)}), const V q = v[0] * v[3] - v[4]; return (whole(q.x) + whole(q.y)) & 1 ? v[1] : v[2]);
#undef EACH
    // Not known: what goes in comes out.
    partial = true;
    for (const char *name : {"in", "in1", "fg", "bg", "value"}) { const int i = get(input(n, name), s); if (i >= 0) return i; }
    return constant(channels > 2 ? 0.5f : 0, channels);
  }

  void include(Xml into, const std::string &from, int level) {
    std::vector<std::string> files;
    for (Xml c : into.children()) if (plain(c.name()) == "include") files.push_back(attr(c, "href"));
    for (const std::string &f : files) {
      const std::string p = resolveTexture(from, f);
      if (p.empty() || level > 4 || included.size() > 50) continue;
      included.push_back(std::make_unique<pugi::xml_document>());
      if (!included.back()->load_file(p.c_str())) continue;
      const Xml other = included.back()->child("materialx");
      include(other, p, level + 1);
      for (Xml c : other.children()) if (!named(root, attr(c, "name"))) root.append_copy(c);
    }
  }
};

/// What the shaders call the same thing.
struct Words { const char *base, *color, *metal, *rough, *glow, *glowColor, *opacity, *normal, *glass, *occlusion; };
Words wordsOf(const std::string &kind) {
  if (kind == "open_pbr_surface") return {"base_weight", "base_color", "base_metalness", "specular_roughness", "emission_luminance", "emission_color", "geometry_opacity", "geometry_normal", "transmission_weight", ""};
  if (kind == "gltf_pbr") return {"", "base_color", "metallic", "roughness", "emissive_strength", "emissive", "alpha", "normal", "transmission", "occlusion"};
  if (kind == "UsdPreviewSurface") return {"", "diffuseColor", "metallic", "roughness", "", "emissiveColor", "opacity", "normal", "", "occlusion"};
  if (kind == "disney_principled") return {"", "baseColor", "metallic", "roughness", "", "", "", "normal", "specTrans", ""};
  if (kind == "surface_unlit") return {"emission", "emission_color", "", "", "", "", "opacity", "", "transmission", ""};
  return {"base", "base_color", "metalness", "specular_roughness", "emission", "emission_color", "opacity", "normal", "transmission", ""};
}
}  // namespace

Model loadMaterialX(const std::string &path) {
  Reader r;
  r.path = path;
  if (!r.doc.load_file(path.c_str()) || !(r.root = r.doc.child("materialx"))) throw std::runtime_error("This MaterialX file is damaged.");
  r.include(r.root, path, 0);
  r.top.graph = r.root;

  struct Ball { std::string name; Xml shader; const Scope *scope; };
  std::vector<Ball> balls;
  std::set<void *> used;
  auto add = [&](const std::string &name, Xml shader, const Scope *s) { if (shader) { used.insert(shader.internal_object()); balls.push_back({name, shader, s}); } };
  for (Xml n : r.root.children("surfacematerial")) { const auto f = r.follow(Reader::input(n, "surfaceshader"), &r.top); add(Reader::attr(n, "name"), f.node, f.scope); }
  for (Xml n : r.root.children("material")) for (Xml c : n.children("shaderref")) { add(Reader::attr(n, "name"), c, &r.top); break; }
  if (balls.empty()) for (Xml n : r.root.children()) if (Reader::attr(n, "type") == "surfaceshader" && !used.count(n.internal_object()) && strcmp(n.name(), "nodedef") && strcmp(n.name(), "output")) add(Reader::attr(n, "name"), n, &r.top);
  if (balls.empty()) throw std::runtime_error("This MaterialX file has no material to show.");
  if (balls.size() > 100) { balls.resize(100); r.partial = true; }

  Model m;
  m.up = "y";
  m.original = true;
  const size_t W = balls.size() > 4 ? 1024 : 2048, H = W / 2;
  // The picture goes around the ball twice from left to right, so it is not stretched.
  auto point = [&](double x, double y) {
    const double a = 2 * M_PI * x, b = M_PI * y;
    return Spot{{float(2 * x), float(1 - y), 0, 0}, {float(-std::cos(a) * std::sin(b)), float(std::cos(b)), float(std::sin(a) * std::sin(b)), 1}};
  };
  /// Works out a step for the whole ball.
  auto bake = [&](int step) {
    std::vector<int> order, slot(r.steps.size(), -1);
    std::vector<uint8_t> need(r.steps.size());
    need[size_t(step)] = 1;
    for (size_t i = size_t(step) + 1; i--;) if (need[i]) for (int k : r.steps[i].in) need[size_t(k)] = 1;
    for (size_t i = 0; i <= size_t(step); i++) if (need[i]) { slot[i] = int(order.size()); order.push_back(int(i)); }
    std::vector<V> out(W * H);
    par(H, 16, [&](size_t, size_t b, size_t e) {
      std::vector<V> room(order.size() * W);
      std::vector<Spot> p(W);
      std::vector<const V *> in;
      for (size_t k = 0; k < order.size(); k++) if (r.steps[size_t(order[k])].fixed) std::fill_n(&room[k * W], W, r.steps[size_t(order[k])].value);
      for (size_t y = b; y < e; y++) {
        for (size_t x = 0; x < W; x++) p[x] = point((double(x) + 0.5) / double(W), (double(y) + 0.5) / double(H));
        for (size_t k = 0; k < order.size(); k++) {
          const Step &s = r.steps[size_t(order[k])];
          if (s.fixed) continue;
          in.clear();
          for (int i : s.in) in.push_back(&room[size_t(slot[size_t(i)]) * W]);
          s.run(in.data(), p.data(), &room[k * W], W);
        }
        std::copy_n(&room[(order.size() - 1) * W], W, &out[y * W]);
      }
    });
    return out;
  };
  /// A plain BMP picture. It needs no time to pack.
  auto picture = [&](const std::vector<V> &px, bool curve) {
    const size_t row = (W * 3 + 3) & ~size_t(3);
    Image im;
    im.data.assign(54 + row * H, 0);
    uint8_t *d = im.data.data();
    auto put = [&](size_t at, uint32_t v) { memcpy(d + at, &v, 4); };
    d[0] = 'B'; d[1] = 'M'; put(2, uint32_t(im.data.size())); put(10, 54); put(14, 40); put(18, uint32_t(W)); put(22, uint32_t(H)); put(26, 1 | 24 << 16);
    par(H, 32, [&](size_t, size_t b, size_t e) {
      for (size_t y = b; y < e; y++) for (size_t x = 0; x < W; x++) for (int k = 0; k < 3; k++) {
        float v = std::clamp(px[y * W + x][k], 0.f, 1.f);
        if (!(v >= 0)) v = 0;
        if (curve) v = v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
        d[54 + (H - 1 - y) * row + x * 3 + size_t(2 - k)] = uint8_t(v * 255 + 0.5f);
      }
    });
    m.images.push_back(std::move(im));
    TexRef t;
    t.image = int(m.images.size()) - 1;
    t.transform = {0, 0, 0.5f, 1, 0};
    return t;
  };
  std::map<std::string, int> files;
  /// The picture file itself, when nothing else changes it.
  auto direct = [&](Xml in, const Scope *s, bool color, TexRef &t) {
    const auto f = r.follow(in, s);
    if (!f.node || !Reader::attr(in, "channels").empty()) return false;
    const std::string kind = f.node.name();
    if ((kind != "image" && kind != "tiledimage") || Reader::input(f.node, "texcoord")) return false;
    const auto file = r.file(f.node, "file", f.scope);
    if (file.path.empty() || file.curve != color) return false;
    const int a = r.get(f.node, "uvtiling", f.scope, 1, 2), b = r.get(f.node, "uvoffset", f.scope, 0, 2);
    if (!r.steps[size_t(a)].fixed || !r.steps[size_t(b)].fixed) return false;
    const V size = kind == "tiledimage" ? r.steps[size_t(a)].value : V(1), move = kind == "tiledimage" ? r.steps[size_t(b)].value : V(0);
    if (!files.count(file.path)) { files[file.path] = int(m.images.size()); m.images.push_back({{}, file.path}); }
    t.image = files[file.path];
    t.transform = {-move.x, 1 - size.y + move.y, size.x, size.y, 0};
    t.clampS = r.text(f.node, "uaddressmode", f.scope) == "clamp"; t.clampT = r.text(f.node, "vaddressmode", f.scope) == "clamp";
    return true;
  };

  const int columns = int(std::ceil(std::sqrt(double(balls.size()))));
  for (size_t i = 0; i < balls.size(); i++) {
    const Ball &b = balls[i];
    Xml shader = b.shader;
    std::string kind = Reader::plain(shader.name());
    if (kind == "shaderref") kind = Reader::attr(shader, "node").empty() ? Reader::attr(Reader::named(r.root, Reader::attr(shader, "nodedef")), "node") : Reader::attr(shader, "node");
    const Scope *s = b.scope;
    Words w = wordsOf(kind);
    if (kind == "surface") {  // built from single layers of light. The first one with a color says most.
      r.partial = true;
      w = {"", "color", "", "roughness", "", "", "", "normal", "", ""};
      for (int k = 0; k < 20 && !Reader::input(shader, "color"); k++) {
        Reader::Found f;
        for (const char *name : {"bsdf", "base", "in1", "in", "fg", "bg", "top"}) if (!f.node) f = r.follow(Reader::input(shader, name), s);
        if (!f.node) break;
        shader = f.node; s = f.scope;
      }
    }
    Material x;
    x.name = b.name;
    auto in = [&](const char *name) { return *name ? Reader::input(shader, name) : Xml(); };
    auto fixed = [&](const char *name, V other, int channels) {
      const int k = r.get(in(name), s, channels);
      if (k < 0) return other;
      if (r.steps[size_t(k)].fixed) return r.steps[size_t(k)].value;
      V sum = 0;
      const std::vector<V> px = bake(k);
      for (V v : px) sum += v;
      return sum / float(px.size());
    };
    /// A value or a picture.
    auto part = [&](const char *name, V other, int channels, bool color, TexRef &t) {
      if (direct(in(name), s, color, t)) return V(1);
      const int k = r.get(in(name), s, channels);
      if (k < 0) return other;
      if (r.steps[size_t(k)].fixed) return r.steps[size_t(k)].value;
      t = picture(bake(k), color);
      return V(1);
    };
    const bool usd = kind == "UsdPreviewSurface", gltf = kind == "gltf_pbr", unlit = kind == "surface_unlit";
    V color = part(w.color, usd ? 0.18f : gltf || unlit ? 1 : 0.8f, 3, true, x.baseTex);
    const float weight = fixed(w.base, kind == "standard_surface" ? 0.8f : 1, 1).x;
    for (int k = 0; k < 3; k++) x.base[size_t(k)] = std::clamp(color[k] * weight, 0.f, 1.f);
    x.unlit = unlit;
    x.metallic = part(w.metal, gltf ? 1 : 0, 1, false, x.metalTex).x;
    x.roughness = part(w.rough, usd || kind == "disney_principled" ? 0.5f : gltf ? 1 : kind == "open_pbr_surface" ? 0.3f : kind == "standard_surface" ? 0.2f : 0.5f, 1, false, x.roughTex).x;
    part(w.occlusion, 1, 1, false, x.occlusionTex);
    float glow = *w.glow ? fixed(w.glow, gltf ? 1 : 0, 1).x : *w.glowColor ? 1 : 0;
    if (kind == "open_pbr_surface") glow /= 1000;  // counted in nits
    if (glow > 0) { const V c = part(w.glowColor, usd || gltf ? 0 : 1, 3, true, x.emissiveTex); for (int k = 0; k < 3; k++) x.emissive[size_t(k)] = std::max(0.f, c[k] * glow); }

    // Holes come from a picture, glass is plain transparency.
    TexRef holes;
    const bool ignore = gltf && r.text(shader, "alpha_mode", s) == "0";
    const V clear = ignore ? V(1) : part(w.opacity, 1, 1, false, holes);
    if (holes.image >= 0) { x.alpha = "mask"; x.opacityTex = holes; x.cutoff = 0.5f; }
    else x.base[3] = std::clamp((clear.x + clear.y + clear.z) / 3, 0.f, 1.f);
    if (const float glass = fixed(w.glass, 0, 1).x; glass > 0.05f && x.alpha == "opaque") x.base[3] = std::min(x.base[3], 1 - 0.75f * std::min(glass, 1.f));
    if (x.alpha == "opaque" && x.base[3] < 0.999f) x.alpha = "blend";

    // Bumps
    auto f = r.follow(in(w.normal), s);
    const Scope *at = f.scope;
    Xml n = f.node;
    if (n && (!strcmp(n.name(), "normalmap") || !strcmp(n.name(), "gltf_normalmap"))) {
      const int scale = r.get(n, "scale", at, 1, 2);
      if (r.steps[size_t(scale)].fixed) x.normalScale = std::max(r.steps[size_t(scale)].value.x, 0.f);
      if (!strcmp(n.name(), "normalmap")) {
        const Xml from = Reader::input(n, "in");
        const auto g = r.follow(from, at);
        if (g.node && !strcmp(g.node.name(), "heighttonormal")) { n = g.node; at = g.scope; }
        else {
          if (!direct(from, at, false, x.normalTex)) { const int k = r.get(from, at, 3); if (k >= 0 && !r.steps[size_t(k)].fixed) x.normalTex = picture(bake(k), false); }
          n = {};
        }
      } else { const int k = r.image(n, "gltf_image", "", at, 3); if (!r.steps[size_t(k)].fixed) x.normalTex = picture(bake(k), false); n = {}; }
    }
    if (n && (!strcmp(n.name(), "heighttonormal") || !strcmp(n.name(), "bump"))) {
      const int k = r.get(Reader::input(n, !strcmp(n.name(), "bump") ? "height" : "in"), at, 1), c = r.get(n, "scale", at, 1);
      if (k >= 0 && !r.steps[size_t(k)].fixed) {
        const std::vector<V> h = bake(k);
        const float scale = r.steps[size_t(c)].fixed ? r.steps[size_t(c)].value.x : 1;
        std::vector<V> px(h.size());
        for (size_t y = 0; y < H; y++) for (size_t q = 0; q < W; q++) {
          const float du = h[y * W + (q + 1) % W].x - h[y * W + (q + W - 1) % W].x, dv = h[(y ? y - 1 : 0) * W + q].x - h[std::min(y + 1, H - 1) * W + q].x;
          // Counted for a ball of radius 1.
          const simd_float3 v = simd_normalize(simd_make_float3(-du * scale * float(W) / float(4 * M_PI), -dv * scale * float(H) / float(2 * M_PI), 1));
          px[y * W + q] = simd_make_float4(v * 0.5f + 0.5f, 1);
        }
        x.normalTex = picture(px, false);
      }
    } else if (n) r.partial = true;
    m.materials.push_back(x);

    Mesh ball;
    ball.material = int(i);
    ball.layer = int(i);
    m.layers.push_back({b.name});
    const Vec3 center{float(int(i) % columns) * 2.4f, -float(int(i) / columns) * 2.4f, 0};
    constexpr uint32_t kAround = 128, kDown = 64;
    for (uint32_t y = 0; y <= kDown; y++) for (uint32_t q = 0; q <= kAround; q++) {
      const Spot p = point(double(q) / kAround, double(y) / kDown);
      const Vec3 v{p.pos.x, p.pos.y, p.pos.z};
      ball.pos.push_back(center + v);
      ball.nrm.push_back(v);
      ball.uv[0].push_back({p.uv.x, 1 - p.uv.y});
      if (y == kDown || q == kAround) continue;
      const uint32_t a = y * (kAround + 1) + q, d = a + kAround + 1;
      if (y) for (uint32_t k : {a, d, a + 1}) ball.idx.push_back(k);
      if (y + 1 < kDown) for (uint32_t k : {a + 1, d, d + 1}) ball.idx.push_back(k);
    }
    m.meshes.push_back(std::move(ball));
    progress(0.8 * double(i + 1) / double(balls.size()));
  }
  if (r.partial) m.notice = "Some effects of this material are not shown.";
  if (r.missing) m.notice = "Some texture files are missing.";
  return m;
}
