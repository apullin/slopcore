// /sbin/init of the Linux disk test. First boot: write the files and power
// off. Second boot (there is a /files/done): compare them and power off.
#include "files.h"
#include <fcntl.h>
#include <sys/mount.h>
#include <sys/reboot.h>
#include <sys/stat.h>
#include <unistd.h>
static uint8_t got[sizeof buf + 1];
int main(void) {
  char name[32], path[64];
  int bad = 0;
  mount("devtmpfs", "/dev", "devtmpfs", 0, NULL);
  const int c = open("/dev/console", O_RDWR);
  dup2(c, 0), dup2(c, 1), dup2(c, 2);
  setvbuf(stdout, NULL, _IONBF, 0);
  mount(NULL, "/", NULL, MS_REMOUNT, NULL);
  const int second = access("/files/done", F_OK) == 0;
  mkdir("/files", 0755);
  for (int i = 0; i < FILES; i++) {
    const size_t n = make_file(i, name);
    snprintf(path, sizeof path, "/files/%s", name);
    const int fd = open(path, second ? O_RDONLY : O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (second) {
      size_t k = 0;
      ssize_t r;
      while ((r = read(fd, got + k, sizeof got - k)) > 0) k += (size_t)r;
      if (k != n || memcmp(got, buf, n)) printf("LINUX DISK: %s is wrong (%zu bytes)\n", name, k), bad++;
    } else if (write(fd, buf, n) != (ssize_t)n) {
      printf("LINUX DISK: cannot write %s\n", name), bad++;
    }
    close(fd);
  }
  if (!second && !bad) close(open("/files/done", O_CREAT | O_WRONLY, 0644));
  printf("LINUX DISK: %d files %s, %d bad\n", FILES, second ? "compared" : "written", bad);
  sync();
  mount(NULL, "/", NULL, MS_REMOUNT | MS_RDONLY, NULL);
  sync();
  printf(bad ? "LINUX DISK FAIL\n" : "LINUX DISK OK\n");
  reboot(RB_POWER_OFF);
  for (;;) pause();
}
