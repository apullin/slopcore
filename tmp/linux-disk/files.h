// The files of the Linux disk test: number, names, sizes and contents.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define FILES 48
static uint8_t buf[256 * 1024];
static size_t make_file(int i, char name[32]) {  // about 4.5 MiB together
  uint32_t x = 0x9E3779B9u * (uint32_t)(i + 1);
  snprintf(name, 32, "file-%02d", i);
  const size_t n = i % 8 == 0 ? (size_t)i * 7 + 1 : 4096u * (1 + (x >> 16) % 48) + x % 4096;
  for (size_t k = 0; k < n; k++) {
    if (k % 4 == 0) x ^= x << 13, x ^= x >> 17, x ^= x << 5;
    buf[k] = (uint8_t)(x >> 8 * (k % 4));
  }
  return n;
}
