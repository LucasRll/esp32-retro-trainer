// Host-side test of the FIT encoder:
//   g++ -std=c++17 -Isrc test/fit_host_test.cpp src/fit_encoder.cpp -o /tmp/fittest
//   /tmp/fittest ride.bin out.fit
#include <cstdio>
#include <vector>
#include <ctime>
#include "fit_encoder.h"

struct VecSource : fit::RideSource {
  RideFileHeader h{};
  std::vector<RideSample> s;
  const RideFileHeader& header() const override { return h; }
  size_t count() const override { return s.size(); }
  bool sample(size_t i, RideSample& o) override { if (i >= s.size()) return false; o = s[i]; return true; }
};
struct FileSink : fit::ByteSink {
  FILE* f;
  bool write(const uint8_t* d, size_t n) override { return fwrite(d, 1, n, f) == n; }
};

int main(int argc, char** argv) {
  if (argc < 3) return 2;
  FILE* in = fopen(argv[1], "rb");
  if (!in) return 1;
  VecSource src;
  if (fread(&src.h, sizeof(src.h), 1, in) != 1) return 1;
  RideSample s;
  while (fread(&s, sizeof(s), 1, in) == 1) src.s.push_back(s);
  fclose(in);
  FileSink out;
  out.f = fopen(argv[2], "wb");
  size_t n = fit::encode(src, out, (uint32_t)time(nullptr));
  fclose(out.f);
  printf("samples %zu -> %zu bytes\n", src.s.size(), n);
  return n ? 0 : 1;
}
