#include "Parallel.h"
#include <fcntl.h>
#include <filesystem>
#include <numeric>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

Mapped::Mapped(const std::string &path) {
  int fd = open(path.c_str(), O_RDONLY);
  if (fd < 0) throw std::runtime_error("The file can’t be read.");
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size == 0) { close(fd); throw std::runtime_error("The file is empty."); }
  size = size_t(st.st_size);
  void *p = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  close(fd);
  if (p == MAP_FAILED) throw std::runtime_error("The file can’t be read.");
  data = static_cast<const uint8_t *>(p);
}
Mapped::~Mapped() { if (data) munmap(const_cast<uint8_t *>(data), size); }

void (*onProgress)(double) = [](double f) {
  printf("progress %.3f\n", f);
  fflush(stdout);
};

void progress(double f) {
  static double last = -1;
  // A smaller value means the next file.
  if (f >= last && f - last < 0.01 && f < 1) return;
  last = f;
  onProgress(f);
}

std::string resolveTexture(const std::string &modelPath, const std::string &ref) {
  namespace fs = std::filesystem;
  if (ref.empty()) return "";
  std::string r = ref;
  std::replace(r.begin(), r.end(), '\\', '/');
  fs::path model(modelPath), dir = model.parent_path(), rel(r), name = rel.filename();
  std::error_code ec;
  for (const fs::path &c : {dir / rel, rel, dir / name, dir / "textures" / name, dir / "Textures" / name,
                            dir / (model.stem().string() + ".fbm") / name, dir.parent_path() / "textures" / name})
    if (c.is_absolute() && fs::is_regular_file(c, ec)) return c.lexically_normal().string();
  return "";
}

void append(Mesh &d, const Mesh &s, const Mat4 &t) {
  constexpr size_t kChunk = 1 << 16;
  size_t base = d.pos.size(), n = s.pos.size(), ibase = d.idx.size();
  if (base + n > UINT32_MAX) throw std::runtime_error("This model is too large to show.");
  d.pos.resize(base + n);
  par(n, kChunk, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) d.pos[base + i] = t.point(s.pos[i]); });
  if (!s.nrm.empty()) {
    d.nrm.resize(base, Vec3());
    d.nrm.resize(base + n);
    par(n, kChunk, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) d.nrm[base + i] = t.normal(s.nrm[i]); });
  }
  for (int k = 0; k < 2; k++)
    if (!s.uv[k].empty()) { d.uv[k].resize(base, {0, 0}); d.uv[k].insert(d.uv[k].end(), s.uv[k].begin(), s.uv[k].end()); }
  if (!s.col.empty()) { d.col.resize(base, {1, 1, 1, 1}); d.col.insert(d.col.end(), s.col.begin(), s.col.end()); }
  d.idx.resize(ibase + s.idx.size());
  bool flip = !s.points && t.det() < 0;
  par(s.idx.size(), kChunk, [&](size_t, size_t b, size_t e) {
    for (size_t i = b; i < e; i++) d.idx[ibase + i] = s.idx[flip ? i - i % 3 + (2 - i % 3) : i] + uint32_t(base);
  });
  auto add = [&](Run r) {
    if (r.count && !d.runs.empty() && d.runs.back().layer == r.layer && d.runs.back().start + d.runs.back().count == r.start) d.runs.back().count += r.count;
    else if (r.count) d.runs.push_back(r);
  };
  for (const Run &r : s.runs) add({r.layer, r.start + uint32_t(ibase), r.count});
  if (s.runs.empty() && s.layer >= 0) add({s.layer, uint32_t(ibase), uint32_t(s.idx.size())});
}

// Fewer, larger meshes: one draw call per material instead of one per part.
void mergeByMaterial(Model &m) {
  using Key = std::array<int, 6>;
  std::map<Key, size_t> slots;
  std::vector<Mesh> out;
  Mat4 identity;
  for (Mesh &s : m.meshes) {
    if (s.pos.empty()) continue;
    if (s.runs.empty() && s.layer >= 0) s.runs = {{s.layer, 0, uint32_t(s.idx.size())}};
    Key k{s.material, s.points, s.nrm.empty(), s.uv[0].empty(), s.uv[1].empty(), s.col.empty()};
    auto it = slots.find(k);
    if (it == slots.end()) { slots[k] = out.size(); out.push_back(std::move(s)); }
    else append(out[it->second], s, identity);
    s = Mesh();
  }
  m.meshes = std::move(out);
}

// Keeps only layers that show something, and removes wrappers that hold a single item.
void tidyLayers(Model &m) {
  const size_t n = m.layers.size();
  std::vector<char> own(n), used(n);
  std::vector<std::vector<int>> children(n);
  std::vector<int> roots;
  for (const Mesh &x : m.meshes) for (const Run &r : x.runs) own[size_t(r.layer)] = 1;
  for (size_t i = 0; i < n; i++) {
    if (!own[i]) continue;
    size_t steps = 0;
    for (int k = int(i); k >= 0 && !used[size_t(k)]; k = m.layers[size_t(k)].parent) {
      if (++steps > n) return;
      used[size_t(k)] = 1;
    }
  }
  for (size_t i = 0; i < n; i++) if (used[i]) (m.layers[i].parent >= 0 ? children[size_t(m.layers[i].parent)] : roots).push_back(int(i));
  // Follows wrappers down to the item they hold. An item without a name takes the one of its wrapper.
  auto inner = [&](int i) {
    while (!own[size_t(i)] && children[size_t(i)].size() == 1) {
      int c = children[size_t(i)][0];
      if (m.layers[size_t(c)].name.empty()) m.layers[size_t(c)].name = m.layers[size_t(i)].name;
      m.layers[size_t(c)].hidden |= m.layers[size_t(i)].hidden;
      i = c;
    }
    return i;
  };
  if (roots.size() == 1) if (int r = inner(roots[0]); !own[size_t(r)] && !m.layers[size_t(r)].hidden) roots = children[size_t(r)];
  std::vector<Layer> out;
  std::vector<int> moved(n, -1);
  std::vector<std::pair<int, int>> stack;  // layer, new parent
  for (size_t i = roots.size(); i--;) stack.push_back({roots[i], -1});
  while (!stack.empty()) {
    auto [i, parent] = stack.back();
    stack.pop_back();
    i = inner(i);
    int at = moved[size_t(i)] = int(out.size());
    out.push_back({m.layers[size_t(i)].name, parent, m.layers[size_t(i)].hidden});
    const auto &c = children[size_t(i)];
    for (size_t k = c.size(); k--;) stack.push_back({c[k], at});
  }
  for (Mesh &x : m.meshes) for (Run &r : x.runs) r.layer = moved[size_t(r.layer)];
  m.layers = std::move(out);
}

// Smooth normals that keep hard corners: faces are averaged only when they
// meet at less than the crease angle.
void makeNormals(Mesh &m, float creaseDegrees) {
  if (m.points || m.idx.empty()) return;
  constexpr size_t kChunk = 1 << 14, kWide = 1 << 16;
  constexpr uint32_t kNone = UINT32_MAX;
  const size_t corners = m.idx.size() / 3 * 3, n = m.pos.size();
  const Vec3 *P = m.pos.data();
  const uint32_t *I = m.idx.data();
  // Welds identical positions: one id per vertex.
  Array<uint32_t> id(n);
  auto clean = [=](size_t i) { return Vec3{P[i].x + 0.0f, P[i].y + 0.0f, P[i].z + 0.0f}; };  // -0 becomes 0
  const size_t unique = share(n, [=](size_t i) { Vec3 p = clean(i); return mix(0, &p, 12); },
                              [=](size_t a, size_t b) { Vec3 p = clean(a), q = clean(b); return !memcmp(&p, &q, 12); }, id.data());
  Array<Vec3> fn(corners / 3);  // length = 2 * area
  par(corners / 3, kWide, [&](size_t, size_t b, size_t e) {
    for (size_t t = b; t < e; t++) fn[t] = cross(P[I[t * 3 + 1]] - P[I[t * 3]], P[I[t * 3 + 2]] - P[I[t * 3]]);
  });
  // The corners around every position. start[v] is where the list of v begins.
  std::vector<uint32_t> start(unique + 2);
  Array<uint32_t> list(corners);
  auto take = [&](size_t v) { return std::atomic_ref(start[v]).fetch_add(1, std::memory_order_relaxed); };
  par(corners, kWide, [&](size_t, size_t b, size_t e) { for (size_t c = b; c < e; c++) take(id[I[c]] + 2); });
  for (size_t v = 1; v < unique + 2; v++) start[v] += start[v - 1];
  par(corners, kWide, [&](size_t, size_t b, size_t e) { for (size_t c = b; c < e; c++) list[take(id[I[c]] + 1)] = uint32_t(c); });
  id = {};
  // New vertices: one per (source vertex, normal).
  // Without UVs or colors, corners at the same place can share one vertex.
  struct Made { uint32_t src, next; Vec3 nrm; };
  const bool plain = m.uv[0].empty() && m.uv[1].empty() && m.col.empty();
  Array<uint32_t> last(plain ? 0 : n, kNone);
  const float limit = std::cos(creaseDegrees * float(M_PI) / 180);
  const size_t chunks = (unique + kChunk - 1) / kChunk;
  std::vector<std::vector<Made>> made(chunks);
  Mesh o;
  o.material = m.material;
  o.layer = m.layer;
  o.runs = std::move(m.runs);  // the triangles keep their order
  o.idx.resize(corners);
  par(unique, kChunk, [&](size_t c, size_t b, size_t e) {
    std::vector<Made> &out = made[c];
    out.reserve(e - b);
    std::vector<Vec3> face(16), unit(16);
    // Plain local pointers, so the inner loops don't look them up again and again.
    const Vec3 *F = fn.data();
    const uint32_t *S = start.data(), *from = I;
    uint32_t *all = list.data(), *to = o.idx.data(), *chain = last.data();
    for (size_t v = b; v < e; v++) {
      uint32_t *L = all + S[v];
      const size_t k = S[v + 1] - S[v];
      std::sort(L, L + k);
      if (k > face.size()) { face.resize(k); unit.resize(k); }
      Vec3 *f = face.data(), *u = unit.data();
      for (size_t a = 0; a < k; a++) { f[a] = F[L[a] / 3]; u[a] = normalize(f[a]); }
      uint32_t here = kNone;
      for (size_t a = 0; a < k; a++) {
        Vec3 sum = f[a];
        if (k <= 512) for (size_t q = 0; q < k; q++) if (q != a && dot(u[a], u[q]) > limit) sum = sum + f[q];
        sum = normalize(sum);
        const uint32_t src = from[L[a]];
        uint32_t &newest = plain ? here : chain[src], w = newest;
        while (w != kNone && dot(out[w].nrm - sum, out[w].nrm - sum) > 1e-6f) w = out[w].next;
        if (w == kNone) { w = uint32_t(out.size()); out.push_back({src, newest, sum}); newest = w; }
        to[L[a]] = w;
      }
    }
  });
  std::vector<uint32_t> at(chunks + 1);
  for (size_t c = 0; c < chunks; c++) at[c + 1] = at[c] + uint32_t(made[c].size());
  par(unique, kChunk, [&](size_t c, size_t b, size_t e) { if (at[c]) for (size_t k = start[b]; k < start[e]; k++) o.idx[list[k]] += at[c]; });
  list = {}; fn = {}; last = {}; m.idx = {};
  const size_t total = at[chunks];
  o.pos.resize(total); o.nrm.resize(total);
  for (int k = 0; k < 2; k++) if (!m.uv[k].empty()) o.uv[k].resize(total);
  if (!m.col.empty()) o.col.resize(total);
  par(chunks, 1, [&](size_t c, size_t, size_t) {
    size_t v = at[c];
    for (const Made &x : made[c]) {
      o.pos[v] = P[x.src]; o.nrm[v] = x.nrm;
      for (int k = 0; k < 2; k++) if (!m.uv[k].empty()) o.uv[k][v] = m.uv[k][x.src];
      if (!m.col.empty()) o.col[v] = m.col[x.src];
      v++;
    }
    made[c] = {};
  });
  m = std::move(o);
}

// Normal maps need to know which way the texture runs on every vertex.
void makeTangents(Mesh &m, int uvSet) {
  const auto &uv = m.uv[uvSet == 1 ? 1 : 0];
  if (m.points || uv.empty() || m.nrm.empty()) return;
  std::vector<Vec3> T(m.pos.size()), B(m.pos.size());
  for (size_t i = 0; i + 2 < m.idx.size(); i += 3) {
    uint32_t a = m.idx[i], b = m.idx[i + 1], c = m.idx[i + 2];
    Vec3 e1 = m.pos[b] - m.pos[a], e2 = m.pos[c] - m.pos[a];
    float du1 = uv[b][0] - uv[a][0], dv1 = uv[b][1] - uv[a][1], du2 = uv[c][0] - uv[a][0], dv2 = uv[c][1] - uv[a][1];
    float r = du1 * dv2 - du2 * dv1 < 0 ? -1.f : 1.f;
    Vec3 t = (e1 * dv2 - e2 * dv1) * r, s = (e2 * du1 - e1 * du2) * r;
    for (uint32_t v : {a, b, c}) { T[v] = T[v] + t; B[v] = B[v] + s; }
  }
  m.tan.resize(m.pos.size());
  for (size_t i = 0; i < m.pos.size(); i++) {
    Vec3 n = m.nrm[i], t = normalize(T[i] - n * dot(n, T[i]));
    if (dot(t, t) < 0.5f) t = normalize(cross(n, std::fabs(n.x) < 0.9f ? Vec3{1, 0, 0} : Vec3{0, 1, 0}));
    m.tan[i] = {t.x, t.y, t.z, dot(cross(n, t), B[i]) < 0 ? -1.f : 1.f};
  }
}
