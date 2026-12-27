/* A disk in the pmem window (0xC_8000_0000), written and checked through
 * the caches, for tests of what the host saves after the run (#160). Like
 * Linux with the Slopcore OpenSBI, it executes FENCE.I before the finisher,
 * so what is still missing in memory then is in the second-level cache.
 *
 * The host says at MAILBOX what to do:
 *   bits 15:0   check first that the disk is of this generation (0: do not)
 *   bits 31:16  then write a disk of this generation (0: do not)
 *   bits 47:32  its size in blocks of 4 KiB, not a multiple of 181
 *   bits 55:48  how to end: 0 power off, 1 fail code 42, 2 reboot, check the
 *               new disk and power off
 * Every word depends on its block and on the generation (block_start).
 * Fail code 1: the disk is not what it should be. */
#include <stdint.h>

#define UART ((volatile uint8_t *)0x10000000UL)
#define FINISHER ((volatile uint32_t *)0x00100000UL)
#define MAILBOX ((volatile uint64_t *)0x80080000UL)
#define DISK ((volatile uint64_t *)0xC80000000UL)
#define BLOCK_WORDS 512u
#define STEP 0xD1B54A32D192ED03ull

static void putc_(char c) {
  while ((UART[5] & 0x20) == 0) {
  }
  UART[0] = (uint8_t)c;
}
static void puts_(const char *s) {
  while (*s) putc_(*s++);
}
static void puthex(uint64_t v) {
  puts_("0x");
  for (int i = 60; i >= 0; i -= 4) putc_("0123456789abcdef"[(v >> i) & 15]);
}

static uint64_t block_start(uint32_t block, uint32_t gen) {
  const uint64_t x = ((uint64_t)gen << 32 | block) * 0x9E3779B97F4A7C15ull;
  return x ^ x >> 29;
}
static void write_block(uint32_t block, uint32_t gen) {
  volatile uint64_t *p = DISK + block * BLOCK_WORDS;
  uint64_t v = block_start(block, gen);
  for (unsigned w = 0; w < BLOCK_WORDS; w++, v += STEP) p[w] = v;
}
/* Every third block is written twice, so that memory has an old version of
 * it wherever the new one is not written back. Not in order: like files. */
static void write_disk(uint32_t blocks, uint32_t gen) {
  for (uint32_t i = 0; i < blocks; i++) {
    const uint32_t b = i * 181 % blocks;
    write_block(b, b % 3 ? gen : gen ^ 0x8000);
  }
  for (uint32_t b = 0; b < blocks; b += 3) write_block(b, gen);
}
static int check_disk(uint32_t blocks, uint32_t gen) {
  int bad = 0;
  for (uint32_t b = 0; b < blocks && bad < 4; b++) {
    uint64_t v = block_start(b, gen);
    for (unsigned w = 0; w < BLOCK_WORDS && bad < 4; w++, v += STEP) {
      const uint64_t got = DISK[b * BLOCK_WORDS + w];
      if (got == v) continue;
      bad++;
      puts_("DISK TEST: wrong at ");
      puthex((uint64_t)&DISK[b * BLOCK_WORDS + w]);
      puts_(": ");
      puthex(got);
      puts_(", expected ");
      puthex(v);
      puts_("\r\n");
    }
  }
  return bad;
}

static void end(const char *what, uint32_t code) {
  puts_(what);
  while ((UART[5] & 0x40) == 0) { /* TEMT: everything sent */
  }
  *FINISHER = code;
  for (;;) __asm__ volatile("wfi");
}

int main(void) {
  const uint64_t mode = *MAILBOX;
  const uint32_t blocks = (uint16_t)(mode >> 32), how = (uint8_t)(mode >> 48);
  uint32_t check = (uint16_t)mode, gen = (uint16_t)(mode >> 16);
  const int rebooted = how == 2 && DISK[0] == block_start(0, gen);
  if (rebooted) {
    check = gen;
    gen = 0;
  }
  if (check && check_disk(blocks, check)) end("DISK TEST: bad disk\r\n", 1u << 16 | 0x3333);
  if (check) puts_("DISK TEST: disk checked\r\n");
  if (gen) {
    write_disk(blocks, gen);
    puts_("DISK TEST: disk written\r\n");
  }
  __asm__ volatile("fence.i" ::: "memory"); /* write the L1 back */
  if (how == 1) end("DISK TEST: fail code 42\r\n", 42u << 16 | 0x3333);
  if (how == 2 && !rebooted) end("DISK TEST: reboot\r\n", 0x7777);
  end("DISK TEST: power off\r\n", 0x5555);
}
