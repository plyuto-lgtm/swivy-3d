#include "Parallel.h"
#include <fcntl.h>
#include <filesystem>
#include <numeric>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <unistd.h>

namespace memory {
namespace {
constexpr size_t kBig = 1 << 20, kPage = 16384;
std::mutex lock;
std::map<const void *, size_t> rooms;       // the real size of every big block
std::multimap<size_t, void *> waiting;      // big blocks nobody uses now
char *shared = nullptr;
size_t room = 0;
std::atomic<size_t> filled{0};
thread_local int depth = 0;
size_t round(size_t n) { return (n + kPage - 1) & ~(kPage - 1); }

void *fresh(size_t bytes) {
  if (shared && depth) {
    const size_t at = filled.fetch_add(round(bytes));
    if (at + round(bytes) <= room) return shared + at;
    filled -= round(bytes);
  }
  if (bytes < kBig) { if (void *p = malloc(std::max<size_t>(bytes, 1))) return p; throw std::bad_alloc(); }
  std::lock_guard hold(lock);
  if (const auto i = waiting.lower_bound(bytes); !depth && i != waiting.end()) { void *p = i->second; waiting.erase(i); return p; }
  void *p = mmap(nullptr, round(bytes), PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
  if (p == MAP_FAILED) throw std::bad_alloc();
  rooms[p] = round(bytes);
  return p;
}
}  // namespace

Result::Result() { depth++; }
Result::~Result() { depth--; }
void *take(size_t bytes) { return fresh(bytes); }
void give(void *p, size_t bytes) {
  if (!p || place(p)) return;
  if (bytes < kBig) return free(p);
  std::lock_guard hold(lock);
  waiting.emplace(rooms[p], p);
}
void Ahead::go(void *p, size_t bytes) {
  if (thread.joinable()) thread.join();
  if (bytes < 32 << 20) return;
  thread = std::thread([=, this] { for (size_t i = 0; i < bytes && !stop; i += kPage) std::atomic_ref(static_cast<char *>(p)[i]).fetch_or(0, std::memory_order_relaxed); });
}
void clear() {
  std::lock_guard hold(lock);
  for (auto [size, p] : waiting) { munmap(p, size); rooms.erase(p); }
  waiting.clear();
}
bool share(int fd) {
  uint64_t ram = 0;
  size_t n = sizeof ram;
  sysctlbyname("hw.memsize", &ram, &n, nullptr, 0);
  // Only what is written costs memory. The size can be set one time, so it is the largest one that makes sense.
  if (!ram || ftruncate(fd, off_t(ram)) != 0) return false;
  void *p = mmap(nullptr, ram, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  if (p == MAP_FAILED) return false;
  shared = static_cast<char *>(p);
  room = ram;
  filled = kPage;  // the first page is for the header
  return true;
}
void trim(void *p, size_t from, size_t to) {
  const size_t at = place(p);
  size_t end = at + round(from);
  if (at) filled.compare_exchange_strong(end, at + round(to));
}
size_t place(const void *p) { const char *c = static_cast<const char *>(p); return shared && c >= shared && c < shared + room ? size_t(c - shared) : 0; }
char *start() { return shared; }
size_t used() { return filled; }
}  // namespace memory

Mapped::Mapped(const std::string &path) {
  fd = open(path.c_str(), O_RDONLY);
  if (fd < 0) throw std::runtime_error("The file can’t be read.");
  struct stat st;
  if (fstat(fd, &st) != 0 || st.st_size == 0) { close(fd); throw std::runtime_error("The file is empty."); }
  size = size_t(st.st_size);
  void *p = mmap(nullptr, size, PROT_READ, MAP_PRIVATE, fd, 0);
  if (p == MAP_FAILED) close(fd);
  if (p == MAP_FAILED) throw std::runtime_error("The file can’t be read.");
  data = static_cast<const uint8_t *>(p);
}
Mapped::~Mapped() { if (data) { munmap(const_cast<uint8_t *>(data), size); close(fd); } }

void Mapped::copy(size_t at, size_t bytes, void *to) const {
  for (size_t done = 0; done < bytes;) {
    const ssize_t n = pread(fd, static_cast<char *>(to) + done, bytes - done, off_t(at + done));
    if (n < 0 && errno == EINTR) continue;
    if (n <= 0) throw std::runtime_error("The file can’t be read.");
    done += size_t(n);
  }
}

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
    if (s.packed.count) { out.push_back(std::move(s)); continue; }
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
struct Smooth {
  const Vec3 *F;  // of every triangle, length = 2 * area
  float limit, half;
  std::vector<Vec3> face = std::vector<Vec3>(16), unit = std::vector<Vec3>(16);
  /// The corners L at one point. Calls use(corner, normal) for each of them, or all(normal) when they share one.
  template <class U, class A> void run(uint32_t *L, size_t k, const U &use, const A &all) {
    if (k < 24) for (size_t i = 1; i < k; i++) { const uint32_t x = L[i]; size_t j = i; for (; j && L[j - 1] > x; j--) L[j] = L[j - 1]; L[j] = x; }
    else std::sort(L, L + k);
    if (k > face.size()) { face.resize(k); unit.resize(k); }
    Vec3 *f = face.data(), *u = unit.data(), total;
    for (size_t a = 0; a < k; a++) { f[a] = F[L[a] / 3]; if (!std::isfinite(dot(f[a], f[a]))) f[a] = {}; u[a] = normalize(f[a]); total = a ? total + f[a] : f[a]; }
    total = normalize(total);
    if (k <= 512) {
      // Faces close to the average are close to each other.
      bool near = true;
      for (size_t a = 0; a < k; a++) near &= dot(u[a], total) > half;
      if (near) return all(total);
    }
    for (size_t a = 0; a < k; a++) {
      Vec3 sum = f[a];
      if (k <= 512) for (size_t q = 0; q < k; q++) if (q != a && dot(u[a], u[q]) > limit) sum = sum + f[q];
      use(L[a], normalize(sum));
    }
  }
};

namespace {
constexpr uint32_t kNone = UINT32_MAX;
constexpr size_t kChunk = 1 << 14, kWide = 1 << 16;
Smooth smooth(const Vec3 *faces, float degrees) {
  const float turn = degrees * float(M_PI) / 180;
  return {faces, std::cos(turn), std::cos(turn / 2) + 1e-6f};
}

/// The corners around every point. start[v] is where the list of v begins.
template <class P> void around(const P &point, size_t corners, size_t points, std::vector<uint32_t> &start, Array<uint32_t> &list) {
  start.assign(points + 2, 0);
  list.resize(corners);
  auto take = [&](size_t v) { return std::atomic_ref(start[v]).fetch_add(1, std::memory_order_relaxed); };
  par(corners, kWide, [&](size_t, size_t b, size_t e) { for (size_t c = b; c < e; c++) take(point(c) + 2); });
  for (size_t v = 1; v < points + 2; v++) start[v] += start[v - 1];
  par(corners, kWide, [&](size_t, size_t b, size_t e) { for (size_t c = b; c < e; c++) list[take(point(c) + 1)] = uint32_t(c); });
}

/// Room for vertices with normals: one for every point, and more for the corners that need their own.
constexpr size_t kPacked = 24;
float *room(Mesh &m, size_t points, size_t corners) {
  memory::Result here;
  m.packed.bytes.resize((points + corners) * kPacked);
  return reinterpret_cast<float *>(m.packed.bytes.data());
}
inline Vec3 &at(float *data, size_t v, size_t k) { return reinterpret_cast<Vec3 *>(data)[v * 2 + k]; }

/// Normals for triangles whose corners are numbers of different points, which already are in `data`.
void finish(Mesh &m, size_t points, float degrees, Array<Vec3> faces = {}, Array<uint32_t> list = {}) {
  float *data = reinterpret_cast<float *>(m.packed.bytes.data());
  const size_t corners = m.idx.size() / 3 * 3;
  uint32_t *I = m.idx.data();
  faces.resize(corners / 3);
  par(corners / 3, kWide, [&](size_t, size_t b, size_t e) {
    for (size_t t = b; t < e; t++) { const Vec3 p = at(data, I[t * 3], 0); faces[t] = cross(at(data, I[t * 3 + 1], 0) - p, at(data, I[t * 3 + 2], 0) - p); }
  });
  std::vector<uint32_t> start;
  around([I](size_t c) { return I[c]; }, corners, points, start, list);
  // The first normal of a point goes next to it. Points on an edge need more vertices, which follow at the end.
  struct More { uint32_t point; Vec3 nrm; };
  struct Part { std::vector<More> more; std::vector<std::pair<uint32_t, uint32_t>> corners; Vec3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY}; };
  const size_t chunks = (points + kChunk - 1) / kChunk;
  std::vector<Part> parts(chunks);
  par(points, kChunk, [&](size_t c, size_t b, size_t e) {
    Part &out = parts[c];
    Smooth s = smooth(faces.data(), degrees);
    Vec3 lo = out.lo, hi = out.hi;
    for (size_t v = b; v < e; v++) {
      const size_t from = start[v], k = start[v + 1] - from;
      Vec3 &first = at(data, v, 1);
      if (!k) { first = {}; continue; }
      if (const Vec3 p = at(data, v, 0); std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z)) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
      }
      const size_t old = out.more.size();
      bool any = false;
      s.run(&list[from], k, [&](uint32_t corner, Vec3 n) {
        if (!any) { first = n; any = true; return; }
        if (dot(first - n, first - n) <= 1e-6f) return;
        size_t w = old;
        while (w < out.more.size() && dot(out.more[w].nrm - n, out.more[w].nrm - n) > 1e-6f) w++;
        if (w == out.more.size()) out.more.push_back({uint32_t(v), n});
        out.corners.push_back({corner, uint32_t(w)});
      }, [&](Vec3 n) { first = n; });
    }
    out.lo = lo; out.hi = hi;
  });
  std::vector<size_t> base(chunks + 1, points);
  for (size_t c = 0; c < chunks; c++) base[c + 1] = base[c] + parts[c].more.size();
  if (base[chunks] > UINT32_MAX - 1) throw std::runtime_error("This model is too large to show.");
  par(chunks, 1, [&](size_t c, size_t, size_t) {
    for (size_t i = 0; i < parts[c].more.size(); i++) { const More &x = parts[c].more[i]; at(data, base[c] + i, 0) = at(data, x.point, 0); at(data, base[c] + i, 1) = x.nrm; }
    for (auto [corner, i] : parts[c].corners) I[corner] = uint32_t(base[c] + i);
  });
  m.packed.count = base[chunks];
  m.packed.stride = kPacked;
  m.packed.nrm = 12;
  for (const Part &p : parts) {
    m.packed.lo = {std::min(m.packed.lo.x, p.lo.x), std::min(m.packed.lo.y, p.lo.y), std::min(m.packed.lo.z, p.lo.z)};
    m.packed.hi = {std::max(m.packed.hi.x, p.hi.x), std::max(m.packed.hi.y, p.hi.y), std::max(m.packed.hi.z, p.hi.z)};
  }
  memory::trim(data, m.packed.bytes.capacity(), base[chunks] * kPacked);
  m.packed.bytes.resize(base[chunks] * kPacked);
}

// -0 becomes 0, so equal points have equal bits.
inline Vec3 clean(Vec3 p) { return {p.x + 0.0f, p.y + 0.0f, p.z + 0.0f}; }
inline bool same(const Vec3 &a, const Vec3 &b) { return !memcmp(&a, &b, 12); }
inline uint64_t hash(const Vec3 &p) {
  uint32_t w[3];
  memcpy(w, &p, 12);
  uint64_t h = (uint64_t(w[0]) << 32 | w[1]) * 0x9E3779B97F4A7C15ull;
  h = (h ^ h >> 32 ^ w[2]) * 0xD6E8FEB86659FD93ull;
  return h ^ h >> 32;
}
}  // namespace

// Neighbors in a file share most of their points. So every piece first joins its own points in a small table that
// fits into the cache of the core, and only the rest meets in the big one.
void weld(Mesh &m, size_t triangles, size_t stride, float creaseDegrees, const std::function<const char *(size_t, size_t, std::vector<char> &)> &read) {
  constexpr size_t kPiece = 1 << 13, kCorners = kPiece * 3, kSlots = 1 << 16, kAhead = 16;
  const size_t pieces = (triangles + kPiece - 1) / kPiece;
  { memory::Result here; m.idx.resize(triangles * 3); }
  uint32_t *I = m.idx.data();
  // Needed later.
  Array<Vec3> faces(triangles);
  Array<uint32_t> list(triangles * 3);
  float *data = room(m, triangles * 3, triangles * 3);
  memory::Ahead ahead, more, most;
  most.go(data, triangles * 12);  // closed shapes have half as many points as triangles
  ahead.go(faces.data(), triangles * 12);
  more.go(list.data(), triangles * 12);
  // Every piece has room for the worst case. Only what it writes costs memory.
  Array<Vec3> own(pieces * kCorners);
  std::vector<uint32_t> count(pieces);
  std::atomic<bool> broken{false};
  Steps steps(0, 0.5, std::max<size_t>(pieces, 1));
  std::mutex failed;
  std::exception_ptr error;
  par(triangles, kPiece, [&](size_t c, size_t b, size_t e) {
    static thread_local std::vector<char> bytes;
    static thread_local std::vector<uint16_t> table;
    table.assign(kSlots, 0);
    const char *p;
    try { p = read(b, e - b, bytes); } catch (...) { std::lock_guard g(failed); error = std::current_exception(); return; }
    Vec3 *mine = &own[c * kCorners];
    uint16_t *T = table.data();
    uint32_t n = 0, *out = I + b * 3;
    for (size_t t = b; t < e; t++, p += stride, out += 3) {
      Vec3 v[3];
      memcpy(static_cast<void *>(v), p, 36);
      float bad = 0;  // stays 0 for normal numbers, and becomes NaN for the others
      for (Vec3 &x : v) { x = clean(x); bad += (x.x - x.x) + (x.y - x.y) + (x.z - x.z); }
      // Triangles with broken numbers are dropped, so they can't ruin the size and camera.
      if (!(bad == 0)) { broken = true; out[0] = kNone; continue; }
      for (size_t k = 0; k < 3; k++) {
        size_t s = hash(v[k]) & (kSlots - 1);
        while (T[s] && !same(mine[T[s] - 1], v[k])) s = (s + 1) & (kSlots - 1);
        if (!T[s]) { mine[n] = v[k]; T[s] = uint16_t(++n); }
        out[k] = uint32_t(T[s] - 1);
      }
    }
    count[c] = n;
    steps.next();
  });
  if (error) std::rethrow_exception(error);
  size_t all = 0;
  for (uint32_t n : count) all += n;
  size_t cap = 16;
  while (cap < all + all / 4) cap <<= 1;
  std::unique_ptr<uint32_t, void (*)(void *)> big(static_cast<uint32_t *>(calloc(cap, 4)), free);  // 0 is empty, else point + 1
  if (!big) throw std::bad_alloc();
  uint32_t *T = big.get();
  const size_t mask = cap - 1;
  const Vec3 *P = own.data();
  // Every place ends up with the first point of its kind, so the order of the threads never matters.
  par(pieces, 1, [&](size_t c, size_t, size_t) {
    size_t s[kAhead];
    for (size_t i = 0; i < count[c]; i += kAhead) {
      const size_t n = std::min<size_t>(kAhead, count[c] - i), first = c * kCorners + i;
      for (size_t k = 0; k < n; k++) { s[k] = hash(P[first + k]) & mask; __builtin_prefetch(T + s[k], 1); }
      for (size_t k = 0; k < n; k++) {
        const uint32_t me = uint32_t(first + k + 1);
        for (size_t at = s[k];; at = (at + 1) & mask) {
          std::atomic_ref<uint32_t> slot(T[at]);
          uint32_t v = slot.load(std::memory_order_relaxed);
          if (!v && slot.compare_exchange_strong(v, me, std::memory_order_relaxed)) break;
          if (!same(P[v - 1], P[me - 1])) continue;
          while (me < v && !slot.compare_exchange_weak(v, me, std::memory_order_relaxed)) {}
          break;
        }
      }
    }
  });
  Array<uint32_t> number(pieces * kCorners);  // first the equal point, then its number
  std::vector<uint32_t> base(pieces + 1);
  par(pieces, 1, [&](size_t c, size_t, size_t) {
    size_t s[kAhead];
    uint32_t firsts = 0;
    for (size_t i = 0; i < count[c]; i += kAhead) {
      const size_t n = std::min<size_t>(kAhead, count[c] - i), first = c * kCorners + i;
      for (size_t k = 0; k < n; k++) { s[k] = hash(P[first + k]) & mask; __builtin_prefetch(T + s[k]); }
      for (size_t k = 0; k < n; k++) {
        size_t at = s[k];
        while (!same(P[T[at] - 1], P[first + k])) at = (at + 1) & mask;
        firsts += (number[first + k] = T[at] - 1) == first + k;
      }
    }
    base[c + 1] = firsts;
  });
  for (size_t c = 0; c < pieces; c++) base[c + 1] += base[c];
  const size_t points = base[pieces];
  Array<uint32_t> named(pieces * kCorners);
  par(pieces, 1, [&](size_t c, size_t, size_t) {
    uint32_t k = base[c];
    for (size_t i = c * kCorners, e = i + count[c]; i < e; i++) if (number[i] == i) { at(data, k, 0) = P[i]; named[i] = k++; }
  });
  par(triangles, kPiece, [&](size_t c, size_t b, size_t e) {
    uint32_t *mine = &number[c * kCorners];
    for (uint32_t i = 0; i < count[c]; i++) mine[i] = named[mine[i]];
    for (size_t t = b; t < e; t++) if (uint32_t *o = I + t * 3; !broken || o[0] != kNone) for (size_t k = 0; k < 3; k++) o[k] = mine[o[k]];
  });
  if (broken) {
    size_t left = 0;
    for (size_t t = 0; t < triangles; t++) if (I[t * 3] != kNone) memmove(I + left++ * 3, I + t * 3, 12);
    m.idx.resize(left * 3);
  }
  own = {}; number = {}; named = {};
  big.reset();
  progress(0.6);
  finish(m, points, creaseDegrees, std::move(faces), std::move(list));
}

void makeNormals(Mesh &m, float creaseDegrees, bool pack) {
  if (m.points || m.idx.empty()) return;
  m.idx.resize(m.idx.size() / 3 * 3);
  const size_t corners = m.idx.size(), n = m.pos.size();
  // Welds equal positions: one number per vertex.
  Array<uint32_t> id(n), first, list(corners);
  Array<Vec3> faces(corners / 3);
  memory::Ahead ahead, more;
  ahead.go(faces.data(), corners * 4);
  more.go(list.data(), corners * 4);
  const Vec3 *P = m.pos.data();
  const bool plain = pack && m.uv[0].empty() && m.uv[1].empty() && m.col.empty();
  const size_t points = share(n, [=](size_t i) { return hash(clean(P[i])); }, [=](size_t a, size_t b) { return same(clean(P[a]), clean(P[b])); }, id.data(), plain ? &first : nullptr);
  if (plain) {
    // Corners at the same place can share one vertex.
    if (!memory::place(m.idx.data())) {
      Array<uint32_t> old = std::move(m.idx);
      { memory::Result here; m.idx = {}; m.idx.resize(corners); }
      par(corners, kWide, [&](size_t, size_t b, size_t e) { for (size_t c = b; c < e; c++) m.idx[c] = id[old[c]]; });
    } else par(corners, kWide, [&](size_t, size_t b, size_t e) { for (size_t c = b; c < e; c++) m.idx[c] = id[m.idx[c]]; });
    // This block comes last, so the room it does not need can go to the next one.
    float *data = room(m, points, corners);
    par(points, kWide, [&](size_t, size_t b, size_t e) { for (size_t v = b; v < e; v++) at(data, v, 0) = P[first[v]]; });
    m.pos = {}; id = {}; first = {};
    finish(m, points, creaseDegrees, std::move(faces), std::move(list));
    return;
  }
  uint32_t *I = m.idx.data();
  par(corners / 3, kWide, [&](size_t, size_t b, size_t e) {
    for (size_t t = b; t < e; t++) faces[t] = cross(P[I[t * 3 + 1]] - P[I[t * 3]], P[I[t * 3 + 2]] - P[I[t * 3]]);
  });
  std::vector<uint32_t> start;
  around([I, &id](size_t c) { return id[I[c]]; }, corners, points, start, list);
  id = {};
  // New vertices: one per (source vertex, normal).
  struct Made { uint32_t src, next; Vec3 nrm; };
  Array<uint32_t> last(n, kNone);
  const size_t chunks = (points + kChunk - 1) / kChunk;
  std::vector<std::vector<Made>> made(chunks);
  par(points, kChunk, [&](size_t c, size_t b, size_t e) {
    std::vector<Made> &out = made[c];
    out.reserve(e - b);
    Smooth s = smooth(faces.data(), creaseDegrees);
    for (size_t v = b; v < e; v++) {
      const size_t k = start[v + 1] - start[v];
      uint32_t *L = &list[start[v]];
      auto use = [&](uint32_t corner, Vec3 nrm) {
        const uint32_t src = I[corner];
        uint32_t &newest = last[src], w = newest;
        while (w != kNone && dot(out[w].nrm - nrm, out[w].nrm - nrm) > 1e-6f) w = out[w].next;
        if (w == kNone) { w = uint32_t(out.size()); out.push_back({src, newest, nrm}); newest = w; }
        I[corner] = w;
      };
      s.run(L, k, use, [&](Vec3 nrm) { for (size_t a = 0; a < k; a++) use(L[a], nrm); });
    }
  });
  std::vector<uint32_t> base(chunks + 1);
  for (size_t c = 0; c < chunks; c++) base[c + 1] = base[c] + uint32_t(made[c].size());
  par(points, kChunk, [&](size_t c, size_t b, size_t e) { if (base[c]) for (size_t k = start[b]; k < start[e]; k++) I[list[k]] += base[c]; });
  list = {}; faces = {}; last = {};
  const size_t total = base[chunks];
  Mesh o;
  o.material = m.material;
  o.layer = m.layer;
  o.runs = std::move(m.runs);  // the triangles keep their order
  o.idx = std::move(m.idx);
  if (pack) {
    Packed &q = o.packed;
    q.count = total;
    q.nrm = 12;
    q.stride = 24;
    for (int k = 0; k < 2; k++) if (!m.uv[k].empty()) { q.uv[k] = q.stride; q.stride += 8; }
    if (!m.col.empty()) { q.col = q.stride; q.stride += 16; }
    { memory::Result here; q.bytes.resize(total * q.stride); }
    std::vector<std::array<Vec3, 2>> box(chunks);
    par(chunks, 1, [&](size_t c, size_t, size_t) {
      char *to = q.bytes.data() + base[c] * q.stride;
      Vec3 lo = q.lo, hi = q.hi;
      for (const Made &x : made[c]) {
        const Vec3 p = P[x.src];
        memcpy(to, &p, 12);
        memcpy(to + 12, &x.nrm, 12);
        for (int k = 0; k < 2; k++) if (q.uv[k]) memcpy(to + q.uv[k], &m.uv[k][x.src], 8);
        if (q.col) memcpy(to + q.col, &m.col[x.src], 16);
        to += q.stride;
        if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
      }
      box[c] = {lo, hi};
      made[c] = {};
    });
    for (auto [lo, hi] : box) {
      q.lo = {std::min(q.lo.x, lo.x), std::min(q.lo.y, lo.y), std::min(q.lo.z, lo.z)};
      q.hi = {std::max(q.hi.x, hi.x), std::max(q.hi.y, hi.y), std::max(q.hi.z, hi.z)};
    }
    m = std::move(o);
    return;
  }
  o.pos.resize(total); o.nrm.resize(total);
  for (int k = 0; k < 2; k++) if (!m.uv[k].empty()) o.uv[k].resize(total);
  if (!m.col.empty()) o.col.resize(total);
  par(chunks, 1, [&](size_t c, size_t, size_t) {
    size_t v = base[c];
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
