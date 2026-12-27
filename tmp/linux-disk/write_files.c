// Writes the files of the test into a directory, on the host.
#include "files.h"
int main(int argc, char **argv) {
  char name[32], path[512];
  for (int i = 0; argc == 2 && i < FILES; i++) {
    const size_t n = make_file(i, name);
    snprintf(path, sizeof path, "%s/%s", argv[1], name);
    FILE *f = fopen(path, "wb");
    if (!f || fwrite(buf, 1, n, f) != n || fclose(f)) return 1;
  }
  return argc != 2;
}
