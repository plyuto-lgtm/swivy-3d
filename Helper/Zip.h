// Reads files that are zip archives inside.
#pragma once
#include "Model.h"
#include "../Vendor/src/miniz/miniz.h"

struct Zip {
  mz_zip_archive z{};
  Zip(const std::string &p, const char *damaged) {
    if (!mz_zip_reader_init_file(&z, p.c_str(), 0)) throw std::runtime_error(damaged);
  }
  ~Zip() { mz_zip_reader_end(&z); }
  Zip(const Zip &) = delete;
  bool read(std::string name, std::vector<uint8_t> &out) {
    while (!name.empty() && name[0] == '/') name.erase(0, 1);
    int i = mz_zip_reader_locate_file(&z, name.c_str(), nullptr, 0);
    return i >= 0 && read(mz_uint(i), out);
  }
  /// The first file with this ending, in small letters.
  bool readEnding(const std::vector<std::string> &endings, std::vector<uint8_t> &out) {
    mz_zip_archive_file_stat st;
    for (mz_uint i = 0; i < mz_zip_reader_get_num_files(&z); i++) {
      if (!mz_zip_reader_file_stat(&z, i, &st)) continue;
      std::string n = st.m_filename;
      for (char &c : n) c = char(tolower(c));
      for (const std::string &e : endings) if (n.size() > e.size() && !n.compare(n.size() - e.size(), e.size(), e)) return read(i, out);
    }
    return false;
  }

 private:
  bool read(mz_uint i, std::vector<uint8_t> &out) {
    mz_zip_archive_file_stat st;
    if (!mz_zip_reader_file_stat(&z, i, &st)) return false;
    if (st.m_uncomp_size > (3ull << 30)) throw std::runtime_error("This model is too large to show.");
    out.resize(size_t(st.m_uncomp_size));
    return mz_zip_reader_extract_to_mem(&z, i, out.data(), out.size(), 0);
  }
};

inline bool isZip(const uint8_t *p, size_t n) { return n > 4 && !memcmp(p, "PK\3\4", 4); }
inline bool isGzip(const uint8_t *p, size_t n) { return n > 18 && p[0] == 0x1f && p[1] == 0x8b && p[2] == 8; }

/// Unpacks a .gz file.
inline std::vector<uint8_t> gunzip(const uint8_t *p, size_t n) {
  size_t at = 10;
  auto text = [&] { while (at < n && p[at]) at++; at++; };
  if (p[3] & 4) at += 2 + (at + 1 < n ? size_t(p[at] | p[at + 1] << 8) : n);
  if (p[3] & 8) text();
  if (p[3] & 16) text();
  if (p[3] & 2) at += 2;
  mz_stream s{};
  if (at >= n || mz_inflateInit2(&s, -MZ_DEFAULT_WINDOW_BITS) != MZ_OK) throw std::runtime_error("This file is damaged.");
  std::unique_ptr<mz_stream, int (*)(mz_stream *)> close(&s, mz_inflateEnd);
  std::vector<uint8_t> out(std::max<size_t>(n * 4, 1 << 16));
  size_t in = at, made = 0;
  while (true) {
    const size_t a = std::min<size_t>(n - in, 1 << 30), b = std::min<size_t>(out.size() - made, 1 << 30);
    s.next_in = p + in; s.avail_in = mz_uint32(a); s.next_out = out.data() + made; s.avail_out = mz_uint32(b);
    const int r = mz_inflate(&s, MZ_NO_FLUSH);
    in += a - s.avail_in; made += b - s.avail_out;
    if (r == MZ_STREAM_END) break;
    if ((r != MZ_OK && r != MZ_BUF_ERROR) || (in == n && s.avail_out)) throw std::runtime_error("This file is damaged.");
    if (made == out.size()) {
      if (made > (3ull << 30)) throw std::runtime_error("This model is too large to show.");
      out.resize(made * 2);
    }
  }
  out.resize(made);
  uint32_t sum = 0;
  if (n - in >= 4) memcpy(&sum, p + in, 4);
  if (sum != mz_crc32(MZ_CRC32_INIT, out.data(), made)) throw std::runtime_error("This file is damaged.");
  return out;
}
