// Plays the console of a Slopcore Linux for the test of qemu_slop_check, in
// place of QEMU or slop_host.
//
//   fake_console < SCRIPT
//
// SCRIPT is a recorded console with these marks in it:
//   {{line TEXT}}    waits for the line TEXT and echoes it
//   {{secret TEXT}}  the same without the echo
//   {{size R;C}}     asks for the size of the terminal, waits for the answer
//   {{clock S}}      the time of this computer plus S seconds, as date +%s.%N
//   {{sleep S}}      waits S seconds
//   {{deaf}}         from here on closing the terminal does not end the program
//   {{hang}}         stops for good
// and \e, \a and \0 for the characters escape, bell and 0. Other input than
// expected ends it.
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static char script[1 << 18];

// Reads what the other side types and compares it with want.
static void wait_for(const char *want) {
  char got[1024] = "";
  const size_t len = strlen(want);
  for (size_t k = 0; k < len && k < sizeof got - 1 && read(STDOUT_FILENO, got + k, 1) == 1 && got[k] != '\n';) k++;
  if (!strcmp(got, want)) return;
  printf("\r\nfake console: expected '%s', got '%s'\r\n", want, got);
  exit(1);
}

static void do_mark(const char *mark) {
  char what[8] = "", arg[512] = "", want[520];
  sscanf(mark, "%7[a-z] %511[^\n]", what, arg);
  if (!strcmp(what, "line") || !strcmp(what, "secret")) {
    snprintf(want, sizeof want, "%s\n", arg);
    wait_for(want);
    if (!strcmp(what, "line")) printf("%s", arg);
  } else if (!strcmp(what, "size")) {
    printf("\033[6n");
    snprintf(want, sizeof want, "\033[%sR", arg);
    wait_for(want);
  } else if (!strcmp(what, "clock")) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    printf("%ld.%09ld", (long)ts.tv_sec + atol(arg), (long)ts.tv_nsec);
  } else if (!strcmp(what, "sleep")) {
    sleep((unsigned)atoi(arg));
  } else if (!strcmp(what, "deaf")) {
    signal(SIGHUP, SIG_IGN);
  } else if (!strcmp(what, "hang")) {
    for (;;) pause();
  } else {
    printf("\r\nfake console: unknown mark '%s'\r\n", mark);
    exit(1);
  }
}

int main(void) {
  struct termios t;
  script[fread(script, 1, sizeof script - 1, stdin)] = 0;
  setvbuf(stdout, NULL, _IONBF, 0);
  if (tcgetattr(STDOUT_FILENO, &t) == 0) {  // raw, as QEMU and slop_host --console set it
    cfmakeraw(&t);
    tcsetattr(STDOUT_FILENO, TCSANOW, &t);
  }
  for (char *c = script; *c; c++) {
    char *end = strncmp(c, "{{", 2) ? NULL : strstr(c, "}}");
    if (end) {
      *end = 0;
      do_mark(c + 2);
      c = end + 1;
    } else if (*c == '\\' && c[1] && strchr("ea0", c[1])) {
      c++;
      putchar(*c == 'e' ? 27 : *c == 'a' ? 7 : 0);
    } else {
      if (*c == '\n') putchar('\r');
      putchar(*c);
    }
  }
  return 0;
}
