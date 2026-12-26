// Fast memory for small pieces. Reading a CAD file makes and drops tens of millions of them, on many threads at once.
// This replaces Standard.cxx inside Vendor/lib (Open CASCADE).
// Every thread has its own lists, so threads never wait for each other. Nothing goes back to the system: the process is short.
#include <Standard.hxx>
#include <Standard_OutOfMemory.hxx>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>

namespace {
constexpr size_t kStep = 16, kLargest = 512, kPage = 1 << 16, kSpace = size_t(1) << 38;
uint8_t *base, *kinds;  // one size class for every page
std::atomic<size_t> used{0};

struct Free { Free *next; };
struct Lists { Free *free[kLargest / kStep + 1]; uint8_t *at[kLargest / kStep + 1], *end[kLargest / kStep + 1]; };
thread_local Lists lists;

// Only addresses are taken here. A page costs memory when it is used.
bool ready() {
  static const bool ok = [] {
    void *a = mmap(nullptr, kSpace, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    void *b = mmap(nullptr, kSpace / kPage, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE | MAP_NORESERVE, -1, 0);
    if (a == MAP_FAILED || b == MAP_FAILED) return false;
    kinds = static_cast<uint8_t *>(b);
    base = static_cast<uint8_t *>(a);
    return true;
  }();
  return ok;
}

__attribute__((noinline)) void *page(Lists &l, size_t kind) {
  if (!ready()) return nullptr;
  const size_t o = used.fetch_add(kPage, std::memory_order_relaxed);
  if (o + kPage > kSpace) return nullptr;
  kinds[o / kPage] = uint8_t(kind);
  const size_t n = kind * kStep;
  uint8_t *p = base + o;
  l.at[kind] = p + n;
  l.end[kind] = p + kPage / n * n;
  return p;
}

inline void *take(size_t n, bool clear) {
  if (n > kLargest) return clear ? calloc(1, n) : malloc(n);
  const size_t kind = std::max<size_t>((n + kStep - 1) / kStep, 1);
  Lists &l = lists;
  if (Free *f = l.free[kind]) {
    l.free[kind] = f->next;
    if (clear) memset(f, 0, kind * kStep);
    return f;
  }
  if (l.at[kind] != l.end[kind]) { void *p = l.at[kind]; l.at[kind] += kind * kStep; return p; }  // fresh pages are empty
  if (void *p = page(l, kind)) return p;
  return clear ? calloc(1, n) : malloc(n);
}

inline size_t sizeIfMine(void *p) {
  const size_t o = size_t(static_cast<uint8_t *>(p) - base);
  return base && o < kSpace ? size_t(kinds[o / kPage]) * kStep : 0;
}

inline void drop(void *p) {
  if (!p) return;
  const size_t n = sizeIfMine(p);
  if (!n) { free(p); return; }
  Lists &l = lists;
  Free *f = static_cast<Free *>(p);
  f->next = l.free[n / kStep];
  l.free[n / kStep] = f;
}
}  // namespace

Standard::AllocatorType Standard::GetAllocatorType() { return AllocatorType::NATIVE; }
void *Standard::Allocate(const size_t n) { if (void *p = take(n, true)) return p; throw Standard_OutOfMemory("Standard::Allocate(): out of memory"); }
void *Standard::AllocateOptimal(const size_t n) { if (void *p = take(n, false)) return p; throw Standard_OutOfMemory("Standard::AllocateOptimal(): out of memory"); }
void Standard::Free(void *p) { drop(p); }
void *Standard::Reallocate(void *old, const size_t n) {
  const size_t had = old ? sizeIfMine(old) : 0;
  void *p;
  if (old && !had) p = realloc(old, n ? n : 1);
  else {
    if (had && n <= had) return old;
    p = take(n, true);
    if (p && old) { memcpy(p, old, had); drop(old); }
  }
  if (!p) throw Standard_OutOfMemory("Standard::Reallocate(): out of memory");
  return p;
}
int Standard::Purge() { return 0; }
void *Standard::AllocateAligned(const size_t n, const size_t align) { void *p = nullptr; return posix_memalign(&p, align, n) ? nullptr : p; }
void Standard::FreeAligned(void *p) { free(p); }
