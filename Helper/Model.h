// Shared mesh model. Every loader fills a Model, main.cpp writes it to one
// binary file that the app maps into memory.
#pragma once
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

// macOS needs 45 ms for every new GB of memory, on one core or on all of them. For big models that was more than half
// of the time, so big blocks are used again, and the result is written once, right where the app reads it.
namespace memory {
void *take(size_t bytes);
void give(void *p, size_t bytes);
/// Frees what waits for the next use.
void clear();
/// Results from here on go to this shared memory. False when it can't be used.
bool share(int fd);
/// While one of these exists, new blocks of this thread are parts of the result.
struct Result { Result(); ~Result(); };
/// Gets the pages of a new block on a thread of its own while the others work. The block must live until `Ahead` ends.
struct Ahead {
  std::thread thread;
  std::atomic<bool> stop{false};
  void go(void *p, size_t bytes);
  ~Ahead() { stop = true; if (thread.joinable()) thread.join(); }
};
/// The last block of the result only needs `to` of its `from` bytes. The rest is free again.
void trim(void *p, size_t from, size_t to);
/// Where a block starts in the shared memory. 0 when it is somewhere else.
size_t place(const void *p);
char *start();
size_t used();
}  // namespace memory

// Memory that starts empty instead of zero, so all cores can fill it. resize(n) leaves new items unset.
template <class T> struct Raw : std::allocator<T> {
  template <class U> struct rebind { using other = Raw<U>; };
  template <class U> void construct(U *) {}
  T *allocate(size_t n) { return static_cast<T *>(memory::take(n * sizeof(T))); }
  void deallocate(T *p, size_t n) { memory::give(p, n * sizeof(T)); }
};
template <class T> using Array = std::vector<T, Raw<T>>;

struct Vec3 { float x = 0, y = 0, z = 0; };
inline Vec3 operator-(Vec3 a, Vec3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator+(Vec3 a, Vec3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(Vec3 a, Vec3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline Vec3 normalize(Vec3 v) { float l = std::sqrt(dot(v, v)); return l > 1e-30f ? v * (1 / l) : Vec3{0, 0, 0}; }

// Column-major 4x4.
struct Mat4 {
  double m[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
  Vec3 point(Vec3 p) const {
    return {float(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12]), float(m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13]),
            float(m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14])};
  }
  double det() const {
    return m[0] * (m[5] * m[10] - m[6] * m[9]) - m[4] * (m[1] * m[10] - m[2] * m[9]) + m[8] * (m[1] * m[6] - m[2] * m[5]);
  }
  // Normals use the cofactor matrix, so non-uniform scale stays correct.
  Vec3 normal(Vec3 n) const {
    double s = det() < 0 ? -1 : 1;
    return normalize({float(s * ((m[5] * m[10] - m[6] * m[9]) * n.x + (m[2] * m[9] - m[1] * m[10]) * n.y + (m[1] * m[6] - m[2] * m[5]) * n.z)),
                      float(s * ((m[6] * m[8] - m[4] * m[10]) * n.x + (m[0] * m[10] - m[2] * m[8]) * n.y + (m[2] * m[4] - m[0] * m[6]) * n.z)),
                      float(s * ((m[4] * m[9] - m[5] * m[8]) * n.x + (m[1] * m[8] - m[0] * m[9]) * n.y + (m[0] * m[5] - m[1] * m[4]) * n.z))});
  }
};
inline Mat4 operator*(const Mat4 &a, const Mat4 &b) {
  Mat4 r;
  for (int c = 0; c < 4; c++)
    for (int i = 0; i < 4; i++) {
      double s = 0;
      for (int k = 0; k < 4; k++) s += a.m[k * 4 + i] * b.m[c * 4 + k];
      r.m[c * 4 + i] = s;
    }
  return r;
}

// Moves the model close to zero before numbers become floats. Site plans and
// scans can sit thousands of kilometers from the origin.
struct Origin {
  bool set = false;
  double x = 0, y = 0, z = 0;
  void first(double a, double b, double c) { if (!set) { set = true; x = a; y = b; z = c; } }
  Vec3 operator()(double a, double b, double c) const { return {float(a - x), float(b - y), float(c - z)}; }
  // t, for points that already had `local` removed, with this origin removed from the result.
  Mat4 shift(Mat4 t, const Origin &local) const {
    for (int r = 0; r < 3; r++) t.m[12 + r] += t.m[r] * local.x + t.m[4 + r] * local.y + t.m[8 + r] * local.z - (r == 0 ? x : r == 1 ? y : z);
    return t;
  }
};

struct Image { std::vector<uint8_t> data; std::string path; };

struct TexRef {
  int image = -1, uvSet = 0;
  bool clampS = false, clampT = false, nearest = false;
  std::array<float, 5> transform{0, 0, 1, 1, 0};  // offset, scale, rotation
};

struct Material {
  std::string name;
  std::array<float, 4> base{0.8f, 0.8f, 0.8f, 1};  // linear RGB + alpha
  float metallic = 0, roughness = 0.5f, cutoff = 0.5f, normalScale = 1;
  std::array<float, 3> emissive{0, 0, 0};
  std::string alpha = "opaque";  // opaque | mask | blend
  bool unlit = false, packedMR = false;  // packedMR: roughness in G, metal in B
  TexRef baseTex, metalTex, roughTex, normalTex, emissiveTex, occlusionTex, opacityTex;
};

// One row in the Layers list. Parents come first.
struct Layer { std::string name; int parent = -1; bool hidden = false; };
// Triangles start ..< start + count of a mesh belong to this layer (counted in indices).
struct Run { int layer; uint32_t start, count; };

/// Vertices in their final form, one after the other. The position comes first.
struct Packed {
  Array<char> bytes;
  size_t count = 0, stride = 0;
  size_t nrm = 0, uv[2] = {}, col = 0;  // where each starts in a vertex. 0: there is none
  bool half = false;                    // colors are four half floats
  Vec3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};  // the box around everything that is drawn
};

struct Mesh {
  Packed packed;  // when it has vertices, pos, nrm, uv and col are empty
  int material = 0, layer = -1;
  bool points = false;
  Array<Vec3> pos, nrm;
  Array<std::array<float, 2>> uv[2];
  Array<std::array<float, 4>> col, tan;  // tan: only for normal maps
  Array<uint32_t> idx;
  std::vector<Run> runs;  // filled when meshes are merged
};

struct Model {
  std::vector<Image> images;
  std::vector<Material> materials;
  std::vector<Mesh> meshes;
  std::vector<Layer> layers;
  std::string up = "y", unit, notice;
  double metersPerUnit = 0;  // 0: the format has no unit
  bool original = false;     // the file has its own colors or materials
};

inline float srgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }

// Read-only mapped input file.
struct Mapped {
  const uint8_t *data = nullptr;
  size_t size = 0;
  explicit Mapped(const std::string &path);
  ~Mapped();
  /// Copies a part of the file. For big files this is faster than looking at `data`.
  void copy(size_t at, size_t bytes, void *to) const;
  Mapped(const Mapped &) = delete;
 private:
  int fd = -1;
};

void append(Mesh &dst, const Mesh &src, const Mat4 &t);
void mergeByMaterial(Model &m);
/// `pack`: nothing needs the separate lists after this.
void makeNormals(Mesh &m, float creaseDegrees, bool pack = true);
/// Makes a mesh with normals from triangles that repeat their points. read(from, count, room) returns where the three
/// points of the first triangle start. The next ones follow every `stride` bytes.
void weld(Mesh &m, size_t triangles, size_t stride, float creaseDegrees, const std::function<const char *(size_t, size_t, std::vector<char> &)> &read);
void makeTangents(Mesh &m, int uvSet);
void tidyLayers(Model &m);
void progress(double fraction);
/// Where the progress goes. Prints it by default.
extern void (*onProgress)(double);
std::string resolveTexture(const std::string &modelPath, const std::string &ref);

Model loadSTL(const std::string &path);
Model loadPLY(const std::string &path);
Model load3MF(const std::string &path);
Model loadGLTF(const std::string &path);
Model loadFBX(const std::string &path, bool obj);
Model loadPlasticity(const std::string &path);
Model load3DS(const std::string &path);
Model loadOFF(const std::string &path);
Model loadAMF(const std::string &path);
Model loadLWO(const std::string &path);
Model loadVOX(const std::string &path);
Model loadDraco(const std::string &path);
Model loadScene(const std::string &path);  // VRML, X3D, Inventor
Model loadDXF(const std::string &path);
Model loadPCD(const std::string &path);
Model loadLAS(const std::string &path);
Model loadXYZ(const std::string &path);
Model loadSplat(const std::string &path);
Model loadVDB(const std::string &path);
Model loadMaterialX(const std::string &path);
Model loadCAD(const std::string &path, const std::string &kind);
