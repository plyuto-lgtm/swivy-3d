// meshc: reads one 3D file and writes one flat mesh file for the app.
//   meshc <kind> <input> <output>
// The output "-" is the shared memory that the app hands over as the standard input.
// It runs as its own process, so a damaged file can never crash the app.
// The Space preview may not start processes, so there the same code runs as a sandboxed XPC service.
#include "Parallel.h"
#include <CoreFoundation/CoreFoundation.h>
#include <cerrno>
#include <climits>
#include <cstdio>
#include <fcntl.h>
#include <functional>
#include <mach/mach.h>
#include <pthread.h>
#include <set>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <thread>
#include <unistd.h>
#include <xpc/xpc.h>

namespace {
std::string quote(const std::string &s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') { o += '\\'; o += char(c); }
    else if (c < 0x20) { char b[8]; snprintf(b, sizeof b, "\\u%04x", c); o += b; }
    else o += char(c);
  }
  return o + "\"";
}
std::string num(double v) { if (!std::isfinite(v)) v = 0; char b[32]; snprintf(b, sizeof b, "%.9g", v); return b; }
template <class T> std::string list(const T &v) { std::string s = "["; for (auto x : v) { if (s.size() > 1) s += ","; s += num(double(x)); } return s + "]"; }

struct Writer {
  int fd;  // a file, or shared memory
  struct Block { size_t at; std::function<void(char *)> fill; };
  std::vector<Block> blocks;
  size_t at = 0;
  // Every block starts on its own memory page, so Metal can use it in place.
  static constexpr size_t kPage = 16384;
  static size_t round(size_t n) { return (n + kPage - 1) & ~(kPage - 1); }
  size_t add(size_t n, std::function<void(char *)> fill) {
    size_t o = at;
    blocks.push_back({o, std::move(fill)});
    at += round(n);
    return o;
  }
  void finish(const std::string &json) {
    // Layout: "MESHC002", u64 data start, JSON, padding, blocks.
    const uint64_t start = round(16 + json.size());
    const size_t size = start + at;
    struct stat st;
    const bool file = fstat(fd, &st) == 0 && S_ISREG(st.st_mode);
    // Shared memory gets its size only once.
    if (!file && ftruncate(fd, off_t(size)) != 0) throw std::bad_alloc();
    void *map = mmap(nullptr, size, PROT_READ | PROT_WRITE, file ? MAP_ANON | MAP_PRIVATE : MAP_SHARED, file ? -1 : fd, 0);
    if (map == MAP_FAILED) throw std::bad_alloc();
    char *p = static_cast<char *>(map);
    memcpy(p, "MESHC002", 8);
    memcpy(p + 8, &start, 8);
    memcpy(p + 16, json.data(), json.size());
    for (Block &b : blocks) b.fill(p + start + b.at);
    // A real write reports a full disk. A mapped file would not.
    for (size_t done = 0; file && done < size;) {
      const ssize_t n = ::write(fd, p + done, std::min<size_t>(size - done, 1 << 30));
      if (n < 0 && errno == EINTR) continue;
      if (n <= 0) throw std::runtime_error("There is not enough free disk space to show this file.");
      done += size_t(n);
    }
  }
};

std::string tex(const char *name, const TexRef &t) {
  if (t.image < 0) return "";
  return std::string(",\"") + name + "\":{\"image\":" + num(t.image) + ",\"uv\":" + num(t.uvSet) + ",\"clampS\":" + (t.clampS ? "true" : "false") +
         ",\"clampT\":" + (t.clampT ? "true" : "false") + ",\"nearest\":" + (t.nearest ? "true" : "false") + ",\"transform\":" + list(t.transform) + "}";
}

void write(Model &m, int out) {
  Writer w{out, {}, 0};
  const Vec3 far{INFINITY, INFINITY, INFINITY}, near{-INFINITY, -INFINITY, -INFINITY};
  Vec3 lo{INFINITY, INFINITY, INFINITY}, hi{-INFINITY, -INFINITY, -INFINITY};
  size_t tris = 0, points = 0;
  std::string s = "{\"up\":" + quote(m.up) + ",\"metersPerUnit\":" + num(m.metersPerUnit) + ",\"original\":" + (m.original ? "true" : "false") +
                  ",\"notice\":" + quote(m.notice) + ",\"images\":[";
  for (size_t i = 0; i < m.images.size(); i++) {
    const Image &im = m.images[i];
    s += i ? "," : "";
    s += "{\"path\":" + quote(im.path) + ",\"offset\":" + std::to_string(im.data.empty() ? 0 : w.add(im.data.size(), [&im](char *to) { memcpy(to, im.data.data(), im.data.size()); })) + ",\"length\":" + std::to_string(im.data.size()) + "}";
  }
  s += "],\"materials\":[";
  for (size_t i = 0; i < m.materials.size(); i++) {
    const Material &x = m.materials[i];
    s += i ? "," : "";
    s += "{\"name\":" + quote(x.name) + ",\"base\":" + list(x.base) + ",\"metallic\":" + num(x.metallic) + ",\"roughness\":" + num(x.roughness) +
         ",\"cutoff\":" + num(x.cutoff) + ",\"normalScale\":" + num(x.normalScale) + ",\"emissive\":" + list(x.emissive) + ",\"alpha\":" + quote(x.alpha) +
         ",\"unlit\":" + (x.unlit ? "true" : "false") + ",\"packedMR\":" + (x.packedMR ? "true" : "false") + tex("baseTex", x.baseTex) + tex("metalTex", x.metalTex) +
         tex("roughTex", x.roughTex) + tex("normalTex", x.normalTex) + tex("emissiveTex", x.emissiveTex) + tex("occlusionTex", x.occlusionTex) + tex("opacityTex", x.opacityTex) + "}";
  }
  s += "],\"layers\":[";
  for (size_t i = 0; i < m.layers.size(); i++) s += (i ? ",{\"name\":" : "{\"name\":") + quote(m.layers[i].name) + ",\"parent\":" + num(m.layers[i].parent) + ",\"hidden\":" + (m.layers[i].hidden ? "true" : "false") + "}";
  s += "],\"meshes\":[";
  for (size_t i = 0; i < m.meshes.size(); i++) {
    Mesh &x = m.meshes[i];
    (x.points ? points : tris) += x.points ? x.pos.size() : x.idx.size() / 3;
    Vec3 a{INFINITY, INFINITY, INFINITY}, b{-INFINITY, -INFINITY, -INFINITY};
    // Only vertices that are drawn count. Every run keeps its own box, so the app never has to look at the triangles.
    std::string boxes;
    auto grow = [&](uint32_t from, uint32_t count) {
      constexpr size_t kChunk = 1 << 16;
      std::vector<std::array<Vec3, 2>> part(count / kChunk + 1, {far, near});
      par(count, kChunk, [&](size_t c, size_t b, size_t e) {
        Vec3 lo = far, hi = near;
        for (size_t j = from + b; j < from + e; j++) {
          Vec3 p = x.pos[x.idx[j]];
          if (!std::isfinite(p.x) || !std::isfinite(p.y) || !std::isfinite(p.z)) continue;
          lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
          hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
        }
        part[c] = {lo, hi};
      });
      Vec3 lo = far, hi = near;
      for (auto [p, q] : part) {
        lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
        hi = {std::max(hi.x, q.x), std::max(hi.y, q.y), std::max(hi.z, q.z)};
      }
      a = {std::min(a.x, lo.x), std::min(a.y, lo.y), std::min(a.z, lo.z)};
      b = {std::max(b.x, hi.x), std::max(b.y, hi.y), std::max(b.z, hi.z)};
      if (!(lo.x <= hi.x)) lo = hi = {0, 0, 0};
      for (float v : {lo.x, lo.y, lo.z, hi.x, hi.y, hi.z}) boxes += (boxes.empty() ? "" : ",") + num(v);
    };
    if (x.runs.empty()) grow(0, uint32_t(x.idx.size()));
    for (const Run &r : x.runs) grow(r.start, r.count);
    lo = {std::min(lo.x, a.x), std::min(lo.y, a.y), std::min(lo.z, a.z)};
    hi = {std::max(hi.x, b.x), std::max(hi.y, b.y), std::max(hi.z, b.z)};
    // One interleaved block: position, normal, UVs, color.
    size_t stride = 3 + (x.nrm.empty() ? 0 : 3) + (x.uv[0].empty() ? 0 : 2) + (x.uv[1].empty() ? 0 : 2) + (x.col.empty() ? 0 : 4) + (x.tan.empty() ? 0 : 4);
    struct Source { const float *data; size_t n, at; };
    std::vector<Source> sources;
    size_t at = 0;
    std::string layout;
    auto put = [&](const char *name, const auto &from) {
      if (from.empty()) return;
      const size_t n = sizeof from[0] / 4;
      sources.push_back({reinterpret_cast<const float *>(from.data()), n, at});
      if (at) layout += std::string(",\"") + name + "\":" + std::to_string(at * 4);
      at += n;
    };
    put("pos", x.pos); put("nrm", x.nrm); put("uv0", x.uv[0]); put("uv1", x.uv[1]); put("col", x.col); put("tan", x.tan);
    const size_t vertexCount = x.pos.size(), vertices = w.add(vertexCount * stride * 4, [&x, sources, stride](char *to) {
      par(x.pos.size(), 1 << 16, [&](size_t, size_t b, size_t e) {
        for (const Source &q : sources) {
          float *out = reinterpret_cast<float *>(to) + b * stride + q.at;
          for (size_t k = b; k < e; k++, out += stride) memcpy(out, q.data + k * q.n, q.n * 4);
        }
      });
      x.pos = {}; x.nrm = {}; x.uv[0] = {}; x.uv[1] = {}; x.col = {}; x.tan = {};
    });
    const size_t indices = w.add(x.idx.size() * 4, [&x](char *to) {
      par(x.idx.size(), 1 << 16, [&](size_t, size_t b, size_t e) { memcpy(to + b * 4, &x.idx[b], (e - b) * 4); });
      x.idx = {};
    });
    s += i ? "," : "";
    s += "{\"material\":" + num(x.material) + ",\"points\":" + (x.points ? "true" : "false") + ",\"vertexCount\":" + std::to_string(vertexCount) +
         ",\"indexCount\":" + std::to_string(x.idx.size()) + ",\"stride\":" + std::to_string(stride * 4) + ",\"vertices\":" + std::to_string(vertices) +
         ",\"idx\":" + std::to_string(indices) + layout;
    s += ",\"min\":" + list(std::array<float, 3>{a.x, a.y, a.z}) + ",\"max\":" + list(std::array<float, 3>{b.x, b.y, b.z}) + ",\"runs\":[";
    for (size_t k = 0; k < x.runs.size(); k++)
      s += (k ? "," : "") + std::to_string(x.runs[k].layer) + "," + std::to_string(x.runs[k].start) + "," + std::to_string(x.runs[k].count);
    s += "],\"boxes\":[" + boxes + "]}";
  }
  if (!(hi.x > lo.x || hi.y > lo.y || hi.z > lo.z)) throw std::runtime_error("This file has no visible geometry.");
  s += "],\"triangles\":" + std::to_string(tris) + ",\"points\":" + std::to_string(points);
  w.finish(s + "}");
}

uint64_t footprint() {
  task_vm_info_data_t info;
  mach_msg_type_number_t count = TASK_VM_INFO_COUNT;
  return task_info(mach_task_self(), TASK_VM_INFO, reinterpret_cast<task_info_t>(&info), &count) == KERN_SUCCESS ? info.phys_footprint : 0;
}

// Damaged or hostile files can ask for endless memory. Stop before the Mac suffers.
void guard(void (*tooLarge)()) {
  std::thread([tooLarge] {
    uint64_t ram = 0;
    size_t n = sizeof ram;
    sysctlbyname("hw.memsize", &ram, &n, nullptr, 0);
    pid_t parent = getppid();
    while (true) {
      if (footprint() > ram / 10 * 6) {
        tooLarge();
        _exit(1);
      }
      if (getppid() != parent) _exit(1);  // the app is gone
      usleep(50000);
    }
  }).detach();
}

// Returns the reason when the file can't be shown.
std::string convert(const std::string &kind, const std::string &in, int out) {
  try {
    Model m = kind == "stl" ? loadSTL(in) : kind == "ply" ? loadPLY(in) : kind == "3mf" ? load3MF(in) : kind == "gltf" ? loadGLTF(in) : kind == "plasticity" ? loadPlasticity(in)
            : (kind == "fbx" || kind == "obj") ? loadFBX(in, kind == "obj") : loadCAD(in, kind);
    if (kind != "step" && kind != "iges" && kind != "brep") {
      mergeByMaterial(m);
      progress(0.85);
      // Printed and scanned models have no normals. glTF asks for flat ones.
      for (Mesh &x : m.meshes) if (x.nrm.empty()) makeNormals(x, kind == "gltf" ? 1 : kind == "ply" ? 60 : 30);
      for (Mesh &x : m.meshes) { const TexRef &n = m.materials[size_t(x.material)].normalTex; if (n.image >= 0) makeTangents(x, n.uvSet); }
    }
    if (m.meshes.empty()) throw std::runtime_error("This file has no 3D geometry to show.");
    tidyLayers(m);
    progress(0.95);
    write(m, out);
    progress(1);
    return "";
  } catch (const std::bad_alloc &) {
    return "This model is too large to show.";
  } catch (const std::exception &e) {
    return e.what();
  } catch (...) {
    return "This file could not be read. It may be damaged.";
  }
}

// MARK: Service for the Space preview

std::mutex jobLock;
xpc_connection_t jobPeer;  // who asked last, and sees the progress
std::set<xpc_connection_t> jobs;

void answer(xpc_connection_t peer, const char *key, const std::string &text) {
  xpc_object_t m = xpc_dictionary_create(nullptr, nullptr, 0);
  xpc_dictionary_set_string(m, key, text.c_str());
  xpc_connection_send_message(peer, m);
  xpc_release(m);
}

void work(xpc_connection_t peer, xpc_object_t m) {
  // The bookmark carries the right to read this one file.
  std::string in;
  size_t n = 0;
  const void *mark = xpc_dictionary_get_data(m, "file", &n);
  if (CFDataRef data = mark ? CFDataCreate(nullptr, static_cast<const UInt8 *>(mark), CFIndex(n)) : nullptr) {
    Boolean stale = false;
    CFURLRef url = CFURLCreateByResolvingBookmarkData(nullptr, data, CFURLBookmarkResolutionOptions(kCFURLBookmarkResolutionWithoutUIMask | kCFURLBookmarkResolutionWithoutMountingMask), nullptr, nullptr, &stale, nullptr);
    char path[PATH_MAX];
    if (url) CFURLStartAccessingSecurityScopedResource(url);
    if (url && CFURLGetFileSystemRepresentation(url, true, reinterpret_cast<UInt8 *>(path), sizeof path)) in = path;
  }
  // The libraries expect one file per process, so files wait for each other.
  static std::mutex one;
  std::lock_guard alone(one);
  if (xpc_dictionary_get_bool(m, "serial")) setenv("MESHC_SERIAL", "1", 1); else unsetenv("MESHC_SERIAL");
  const int out = xpc_dictionary_dup_fd(m, "out");
  const std::string error = in.empty() || out < 0 ? "This file can’t be opened." : convert(xpc_dictionary_get_string(m, "kind"), in, out);
  close(out);
  answer(peer, "done", error);
  // CAD documents are never cleaned up, because that is slow. After big ones the next file gets a fresh process.
  xpc_connection_send_barrier(peer, ^{
    std::lock_guard hold(jobLock);
    jobs.erase(peer);
    if (jobs.empty() && footprint() > 400'000'000) _exit(0);
  });
}

void serve(xpc_connection_t peer) {
  xpc_connection_set_event_handler(peer, ^(xpc_object_t m) {
    {
      std::lock_guard hold(jobLock);
      // The preview was closed, so nobody needs the result.
      if (xpc_get_type(m) == XPC_TYPE_ERROR && jobs.size() == 1 && jobs.count(peer)) _exit(0);
      if (xpc_get_type(m) != XPC_TYPE_DICTIONARY) return;
      jobPeer = peer;
      jobs.insert(peer);
    }
    onProgress = [](double f) {
      std::lock_guard hold(jobLock);
      xpc_object_t p = xpc_dictionary_create(nullptr, nullptr, 0);
      xpc_dictionary_set_double(p, "progress", f);
      xpc_connection_send_message(jobPeer, p);
      xpc_release(p);
    };
    xpc_retain(peer);
    xpc_retain(m);
    // CAD files nest deep, so this thread gets as much stack as a main thread.
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 8 << 20);
    pthread_attr_set_qos_class_np(&a, QOS_CLASS_USER_INITIATED, 0);
    auto *job = new std::pair<xpc_connection_t, xpc_object_t>(peer, m);
    pthread_t t;
    pthread_create(&t, &a, [](void *p) -> void * {
      auto *job = static_cast<std::pair<xpc_connection_t, xpc_object_t> *>(p);
      work(job->first, job->second);
      return nullptr;
    }, job);
  });
  xpc_connection_resume(peer);
}
}  // namespace

int main(int argc, char **argv) {
  if (argc != 4) {
    guard([] {
      std::lock_guard hold(jobLock);
      if (!jobPeer) return;
      answer(jobPeer, "done", "This model is too large to show.");
      dispatch_semaphore_t sent = dispatch_semaphore_create(0);
      xpc_connection_send_barrier(jobPeer, ^{ dispatch_semaphore_signal(sent); });
      dispatch_semaphore_wait(sent, dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC));
    });
    xpc_main(serve);
  }
  guard([] {
    static const char text[] = "\nerror This model is too large to show.\n";
    ::write(1, text, sizeof text - 1);
  });
  const int out = strcmp(argv[3], "-") ? open(argv[3], O_RDWR | O_CREAT | O_TRUNC, 0644) : 0;
  const std::string error = out >= 0 ? convert(argv[1], argv[2], out) : "The preview file can’t be written.";
  if (!error.empty()) printf("error %s\n", error.c_str());
  fflush(stdout);
  _exit(error.empty() ? 0 : 1);  // skip slow teardown of large CAD documents
}
