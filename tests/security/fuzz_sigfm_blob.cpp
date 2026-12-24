// Security harness: SIGFM print-blob deserialization.
//
// Enrolled templates are handed back to the driver by fprintd on every
// verify (fp_print_deserialize -> sigfm_deserialize_binary). A crafted or
// corrupted print file must not cause out-of-bounds reads: every length
// field inside the blob is attacker-influenced, so the stream reader has
// to bounds-check before consuming.
//
// Invariants:
//   * deserialize returns either a fully-consistent SigfmImgInfo or NULL
//     (all parse failures are caught, no exception crosses the C ABI)
//   * a successful deserialize followed by re-serialize must not crash
//     and must produce a buffer that can be free()d

#include <climits>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

#include "sigfm.hpp"
#include "img-info.hpp" // complete SigfmImgInfo for the empty seed

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
  if (size > (size_t)INT32_MAX)
    return 0;

  SigfmImgInfo *info = sigfm_deserialize_binary(data, (int)size);
  if (info) {
    int outlen = 0;
    unsigned char *buf = sigfm_serialize_binary(info, &outlen);
    free(buf); // copy_buffer() allocates with malloc()
    if (info->keypoints.size() <= 64) {
      (void)sigfm_match_score(info, info);
    }
    sigfm_free_info(info);
  }
  return 0;
}

static void write_seed(const char *dir, const char *name,
                       const unsigned char *b, int n) {
  char path[4096];
  snprintf(path, sizeof(path), "%s/%s", dir, name);
  FILE *f = fopen(path, "wb");
  if (!f) {
    fprintf(stderr, "seed: cannot open %s\n", path);
    exit(2);
  }
  fwrite(b, 1, (size_t)n, f);
  fclose(f);
}

// --make-seed <dir>: write two well-formed blobs (empty template, and one
// extracted from a synthetic image) to use as the fuzz corpus starting
// point, then exit. Called by run.sh.
extern "C" int LLVMFuzzerInitialize(int *argc, char ***argv) {
  if (*argc >= 3 && strcmp((*argv)[1], "--make-seed") == 0) {
    const char *dir = (*argv)[2];

    // Seed A: an empty (but valid) template.
    SigfmImgInfo empty;
    int n = 0;
    unsigned char *b = sigfm_serialize_binary(&empty, &n);
    write_seed(dir, "seed-empty.bin", b, n);
    free(b);

    // Seed B: a template extracted from a deterministic high-contrast synthetic
    // image (multi-scale checkerboard + blobs so SIFT extracts real keypoints
    // and descriptors), ensuring the corpus exercises populated vectors/Mat.
    const int w = 108, h = 88;
    std::vector<SfmPix> img((size_t)w * h, 16);
    for (int y = 0; y < h; y++) {
      for (int x = 0; x < w; x++) {
        int c1 = ((x / 8) + (y / 8)) & 1;
        int c2 = ((x / 17) ^ (y / 13)) & 1;
        int dx = (x % 20) - 10;
        int dy = (y % 20) - 10;
        int blob = (dx * dx + dy * dy < 25) ? 1 : 0;
        int val = (c1 ? 220 : 25) + (c2 ? 20 : -15) + (blob ? 30 : 0);
        if (val < 0) val = 0;
        if (val > 255) val = 255;
        img[(size_t)y * w + x] = (SfmPix)val;
      }
    }

    SigfmImgInfo *info = sigfm_extract(img.data(), w, h);
    if (info) {
      // Keep the seed compact (<= 24 keypoints) so libFuzzer mutates quickly
      // while still covering populated keypoints, descriptors, and matcher.
      if (info->keypoints.size() > 24 && info->descriptors.rows > 24) {
        info->keypoints.resize(24);
        info->descriptors = info->descriptors.rowRange(0, 24).clone();
      }
      n = 0;
      b = sigfm_serialize_binary(info, &n);
      write_seed(dir, "seed-extracted.bin", b, n);
      free(b);
      sigfm_free_info(info);
    }

    exit(0);
  }
  return 0;
}
