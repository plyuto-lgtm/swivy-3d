// Work on all cores. Every function gives the same result for any number of cores.
#pragma once
#include "Model.h"
#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <dispatch/dispatch.h>
#include <memory>
#include <mutex>

/// Calls f(chunk number, from, to) for every chunk of 0 ..< n.
template <class F> void par(size_t n, size_t chunk, const F &f) {
  if (!n) return;
  if (n <= chunk) return f(size_t(0), size_t(0), n);
  const F *g = &f;
  dispatch_apply((n + chunk - 1) / chunk, DISPATCH_APPLY_AUTO, ^(size_t c) { (*g)(c, c * chunk, std::min(n, (c + 1) * chunk)); });
}

/// Progress of a step that many cores work on.
struct Steps {
  double from, to;
  size_t total;
  std::atomic<size_t> done{0};
  std::mutex lock;
  Steps(double from, double to, size_t total) : from(from), to(to), total(total) {}
  void next() {
    done++;
    std::unique_lock hold(lock, std::try_to_lock);
    if (hold) progress(from + (to - from) * double(done) / double(total));
  }
};

/// Gives equal records the same number, counted in the order they first appear. Returns how many differ.
/// `first` gets one record for every number.
template <class H, class E> size_t share(size_t n, const H &hash, const E &same, uint32_t *id, Array<uint32_t> *first = nullptr) {
  constexpr size_t kChunk = 1 << 15, kAhead = 16;
  size_t cap = 16;
  while (cap < n + n / 4) cap <<= 1;
  std::unique_ptr<uint32_t, void (*)(void *)> table(static_cast<uint32_t *>(calloc(cap, 4)), free);  // 0 is empty, else record + 1
  if (!table) throw std::bad_alloc();
  uint32_t *T = table.get();
  const size_t mask = cap - 1;
  // Every place ends up with the smallest record of its kind, so the order of the threads never matters.
  par(n, kChunk, [&](size_t, size_t b, size_t e) {
    size_t s[kAhead];
    for (size_t i = b; i < e; i += kAhead) {
      const size_t m = std::min(kAhead, e - i);
      for (size_t k = 0; k < m; k++) { s[k] = hash(i + k) & mask; __builtin_prefetch(T + s[k], 1); }
      for (size_t k = 0; k < m; k++) {
        const uint32_t me = uint32_t(i + k + 1);
        for (size_t at = s[k];; at = (at + 1) & mask) {
          std::atomic_ref<uint32_t> slot(T[at]);
          uint32_t v = slot.load(std::memory_order_relaxed);
          if (!v && slot.compare_exchange_strong(v, me, std::memory_order_relaxed)) break;
          if (!same(v - 1, i + k)) continue;
          while (me < v && !slot.compare_exchange_weak(v, me, std::memory_order_relaxed)) {}
          break;
        }
      }
    }
  });
  par(n, kChunk, [&](size_t, size_t b, size_t e) {
    size_t s[kAhead];
    for (size_t i = b; i < e; i += kAhead) {
      const size_t m = std::min(kAhead, e - i);
      for (size_t k = 0; k < m; k++) { s[k] = hash(i + k) & mask; __builtin_prefetch(T + s[k]); }
      for (size_t k = 0; k < m; k++) {
        size_t at = s[k];
        while (!same(T[at] - 1, i + k)) at = (at + 1) & mask;
        id[i + k] = T[at] - 1;
      }
    }
  });
  table.reset();
  std::vector<uint32_t> base((n + kChunk - 1) / kChunk + 1);
  par(n, kChunk, [&](size_t c, size_t b, size_t e) { uint32_t k = 0; for (size_t i = b; i < e; i++) k += id[i] == i; base[c + 1] = k; });
  for (size_t c = 1; c < base.size(); c++) base[c] += base[c - 1];
  if (first) first->resize(base.back());
  Array<uint32_t> number(n);
  par(n, kChunk, [&](size_t c, size_t b, size_t e) {
    uint32_t k = base[c];
    for (size_t i = b; i < e; i++) if (id[i] == i) { if (first) (*first)[k] = uint32_t(i); number[i] = k++; }
  });
  par(n, kChunk, [&](size_t, size_t b, size_t e) { for (size_t i = b; i < e; i++) id[i] = number[id[i]]; });
  return base.back();
}

inline uint64_t mix(uint64_t h, const void *p, size_t bytes) {
  for (size_t k = 0; k < bytes; k += 4) { uint32_t w; memcpy(&w, static_cast<const char *>(p) + k, 4); h = (h ^ w) * 0x9E3779B97F4A7C15ull; h ^= h >> 32; }
  return h;
}

inline bool digit(char c) { return unsigned(c - '0') < 10; }

/// strtod for simple numbers, and strtod itself for all others. p must be at the number, and the text must go on
/// after it with something that is not a part of a number.
inline double number(const char *&p) {
  static const double ten[] = {1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16, 1e17, 1e18, 1e19, 1e20, 1e21, 1e22};
  const char *q = p;
  const bool minus = *q == '-';
  if (minus || *q == '+') q++;
  uint64_t m = 0;
  const char *b = q;
  while (digit(*q)) m = m * 10 + uint64_t(*q++ - '0');
  long digits = q - b, e = 0;
  if (*q == '.') {
    b = ++q;
    while (digit(*q)) m = m * 10 + uint64_t(*q++ - '0');
    e = b - q;
    digits -= e;
  }
  if ((*q == 'e' || *q == 'E') && (digit(q[1]) || ((q[1] == '-' || q[1] == '+') && digit(q[2])))) {
    const bool down = q[1] == '-';
    q += digit(q[1]) ? 1 : 2;
    long x = 0;
    while (digit(*q)) x = std::min(x * 10 + (*q++ - '0'), 9999l);
    e += down ? -x : x;
  }
  // Both parts are exact here, so the result is the closest possible number.
  if (digits > 0 && digits <= 19 && m < (1ull << 53) && e >= -22 && e <= 22 && *q != 'x' && *q != 'X') {
    p = q;
    const double v = e < 0 ? double(m) / ten[-e] : double(m) * ten[e];
    return minus ? -v : v;
  }
  char *end;
  const double v = strtod(p, &end);
  p = end;
  return v;
}
