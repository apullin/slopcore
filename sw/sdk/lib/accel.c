/* Slopcore SDK crypto accelerator driver (slop_crypto at 0x2000_0000).
 * Register map: docs/SPEC.md section 3 and sw/slop_crypto.h; this is
 * the same programming model as sw/soc-tests/soc_crypto_drv.h and
 * sw/hash-tests/hash_soc_test.c, packaged as a library. */
#include "slop.h"

/* ---------------- SHA-256 (one block per start) ---------------- */
static void wait_done(void) {
  while ((SLOP_REG32(SLOP_STATUS) & 0x2u) == 0) {
  }
}

void slop_sha256_block(const uint32_t block[16], uint32_t h[8]) {
  volatile uint32_t *din = &SLOP_REG32(SLOP_DIN(0));
  din[0] = block[0];   din[1] = block[1];   din[2] = block[2];   din[3] = block[3];
  din[4] = block[4];   din[5] = block[5];   din[6] = block[6];   din[7] = block[7];
  din[8] = block[8];   din[9] = block[9];   din[10] = block[10]; din[11] = block[11];
  din[12] = block[12]; din[13] = block[13]; din[14] = block[14]; din[15] = block[15];
  SLOP_REG32(SLOP_CTRL) = 1u | (SLOP_ENG_SHA256 << 4);
  wait_done();
  /* DOUT0 is the low word of the digest read as a 256-bit number,
   * i.e. H7; DOUT7 is H0. */
  volatile uint32_t *dout = &SLOP_REG32(SLOP_DOUT(0));
  h[7] = dout[0]; h[6] = dout[1]; h[5] = dout[2]; h[4] = dout[3];
  h[3] = dout[4]; h[2] = dout[5]; h[1] = dout[6]; h[0] = dout[7];
}

static inline uint32_t load_u32_aligned(const void *p) {
  uint32_t v;
  __builtin_memcpy(&v, __builtin_assume_aligned(p, 4), sizeof(v));
  return v;
}

static inline uint64_t load_u64_aligned(const void *p) {
  uint64_t v;
  __builtin_memcpy(&v, __builtin_assume_aligned(p, 8), sizeof(v));
  return v;
}

static inline void store_u32_aligned(void *p, uint32_t v) {
  __builtin_memcpy(__builtin_assume_aligned(p, 4), &v, sizeof(v));
}

__attribute__((optimize("no-tree-vectorize")))
int slop_sha256(const void *msg, size_t len, uint8_t digest[32]) {
  const uint8_t *m = (const uint8_t *)msg;
  if (len > SLOP_SHA256_MAX_LEN) return -1;
  uint32_t block[16], h[8];
  size_t nw = len >> 2;
  if ((((uintptr_t)m) & 3) == 0) {
    for (size_t i = 0; i < nw; i++)
      block[i] = __builtin_bswap32(load_u32_aligned(m + 4 * i));
  } else {
    for (size_t i = 0; i < nw; i++) {
      const uint8_t *p = m + 4 * i;
      block[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
                 ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    }
  }
  uint32_t tail = 0;
  for (size_t rem = nw << 2; rem < len; rem++) {
    tail |= (uint32_t)m[rem] << (24 - 8 * (rem & 3));
  }
  tail |= 0x80u << (24 - 8 * (len & 3));
  block[nw] = tail;
  for (size_t i = nw + 1; i < 15; i++) block[i] = 0;
  block[15] = (uint32_t)len * 8u;
  slop_sha256_block(block, h);
  if ((((uintptr_t)digest) & 3) == 0) {
    for (int i = 0; i < 8; i++)
      store_u32_aligned(digest + 4 * i, __builtin_bswap32(h[i]));
  } else {
    for (int i = 0; i < 8; i++) {
      uint32_t w = h[i];
      digest[4 * i + 0] = (uint8_t)(w >> 24);
      digest[4 * i + 1] = (uint8_t)(w >> 16);
      digest[4 * i + 2] = (uint8_t)(w >> 8);
      digest[4 * i + 3] = (uint8_t)w;
    }
  }
  return 0;
}

/* ---------------- streaming hash ---------------- */
static int hash_mode;
static uint32_t pend;     /* up to 3 bytes not yet written to HDATA */
static unsigned pend_n;

void slop_hash_init(int mode) {
  hash_mode = mode;
  pend = 0;
  pend_n = 0;
  SLOP_REG32(SLOP_HCTRL) = SLOP_HCTRL_INIT(mode);
}

void slop_hash_update(const void *data, size_t len) {
  const uint8_t *p = (const uint8_t *)data;
  /* Top up a partial word first. */
  while (len > 0 && pend_n != 0) {
    pend |= (uint32_t)*p++ << (8 * pend_n);
    len--;
    if (++pend_n == 4) {
      SLOP_REG32(SLOP_HDATA) = pend;
      pend = 0;
      pend_n = 0;
    }
  }
  /* Whole words: HDATA stalls the store while the block buffer is
   * full, so no status polling is needed here. Load 64-bit doublewords
   * when aligned to halve D$ read stalls and unroll loop overhead. */
  volatile uint32_t *hdata = &SLOP_REG32(SLOP_HDATA);
  if ((((uintptr_t)p) & 7) == 0) {
    for (; len >= 32; len -= 32, p += 32) {
      uint64_t d0 = load_u64_aligned(p + 0);
      uint64_t d1 = load_u64_aligned(p + 8);
      uint64_t d2 = load_u64_aligned(p + 16);
      uint64_t d3 = load_u64_aligned(p + 24);
      *hdata = (uint32_t)d0; *hdata = (uint32_t)(d0 >> 32);
      *hdata = (uint32_t)d1; *hdata = (uint32_t)(d1 >> 32);
      *hdata = (uint32_t)d2; *hdata = (uint32_t)(d2 >> 32);
      *hdata = (uint32_t)d3; *hdata = (uint32_t)(d3 >> 32);
    }
    for (; len >= 4; len -= 4, p += 4) *hdata = load_u32_aligned(p);
  } else if ((((uintptr_t)p) & 3) == 0) {
    for (; len >= 16; len -= 16, p += 16) {
      *hdata = load_u32_aligned(p + 0);
      *hdata = load_u32_aligned(p + 4);
      *hdata = load_u32_aligned(p + 8);
      *hdata = load_u32_aligned(p + 12);
    }
    for (; len >= 4; len -= 4, p += 4) *hdata = load_u32_aligned(p);
  } else {
    for (; len >= 4; len -= 4, p += 4) {
      *hdata = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
               ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    }
  }
  while (len-- > 0) pend |= (uint32_t)*p++ << (8 * pend_n++);
}

static void hash_wait(void) {
  while ((SLOP_REG32(SLOP_HSTATUS) & SLOP_HS_DONE) == 0) {
  }
}

int slop_hash_final(uint8_t *out, size_t outlen) {
  size_t per; /* output bytes available per squeeze */
  switch (hash_mode) {
    case SLOP_HASH_SHA512: per = 64; break;
    case SLOP_HASH_SHA3_256:
    case SLOP_HASH_KECCAK256: per = 32; break;
    default: per = 136; break; /* SHAKE256: whole rate, then squeeze */
  }
  SLOP_REG32(SLOP_HFIN) = SLOP_HFIN_WORD(pend_n, pend);
  pend = 0;
  pend_n = 0;
  if (hash_mode != SLOP_HASH_SHAKE256 && outlen > per) return -1;
  hash_wait();
  size_t got = 0;
  const int aligned_out = (((uintptr_t)out) & 3) == 0;
  for (;;) {
    for (size_t k = 0; k < per && got < outlen; k += 4) {
      uint32_t w = SLOP_REG32(SLOP_HDOUT);
      if (aligned_out && outlen - got >= 4) {
        store_u32_aligned(out + got, w);
        got += 4;
      } else {
        for (int b = 0; b < 4 && got < outlen; b++) out[got++] = (uint8_t)(w >> (8 * b));
      }
    }
    if (got >= outlen) break;
    SLOP_REG32(SLOP_HCTRL) = SLOP_HCTRL_SQUEEZE;
    hash_wait();
  }
  return (SLOP_REG32(SLOP_HSTATUS) & SLOP_HS_ERR) ? -1 : 0;
}

int slop_hash(int mode, const void *msg, size_t len, uint8_t *out, size_t outlen) {
  slop_hash_init(mode);
  slop_hash_update(msg, len);
  return slop_hash_final(out, outlen);
}

/* ---------------- 256-bit field unit ---------------- */
static inline void write_fe(uintptr_t reg, const slop_fe_t *a) {
  volatile uint32_t *d = &SLOP_REG32(reg);
  uint64_t v0 = a->v[0], v1 = a->v[1], v2 = a->v[2], v3 = a->v[3];
  d[0] = (uint32_t)v0; d[1] = (uint32_t)(v0 >> 32);
  d[2] = (uint32_t)v1; d[3] = (uint32_t)(v1 >> 32);
  d[4] = (uint32_t)v2; d[5] = (uint32_t)(v2 >> 32);
  d[6] = (uint32_t)v3; d[7] = (uint32_t)(v3 >> 32);
}

static inline void read_fe(slop_fe_t *r) {
  volatile uint32_t *d = &SLOP_REG32(SLOP_DOUT(0));
  uint32_t w0 = d[0], w1 = d[1], w2 = d[2], w3 = d[3];
  uint32_t w4 = d[4], w5 = d[5], w6 = d[6], w7 = d[7];
  r->v[0] = (uint64_t)w0 | ((uint64_t)w1 << 32);
  r->v[1] = (uint64_t)w2 | ((uint64_t)w3 << 32);
  r->v[2] = (uint64_t)w4 | ((uint64_t)w5 << 32);
  r->v[3] = (uint64_t)w6 | ((uint64_t)w7 << 32);
}

void slop_fe_modsel(uint32_t sel) { SLOP_REG32(SLOP_MODSEL) = sel; }

void slop_fe_set_modulus(const slop_fe_t *m) {
  write_fe(SLOP_MOD(0), m);
  slop_fe_modsel(SLOP_MOD_CUSTOM);
}

static void fe_op(uint32_t op, const slop_fe_t *a, const slop_fe_t *b, slop_fe_t *r) {
  if (a == b) {
    volatile uint32_t *d = &SLOP_REG32(SLOP_DIN(0));
    uint64_t v0 = a->v[0], v1 = a->v[1], v2 = a->v[2], v3 = a->v[3];
    uint32_t l0 = (uint32_t)v0, h0 = (uint32_t)(v0 >> 32);
    uint32_t l1 = (uint32_t)v1, h1 = (uint32_t)(v1 >> 32);
    uint32_t l2 = (uint32_t)v2, h2 = (uint32_t)(v2 >> 32);
    uint32_t l3 = (uint32_t)v3, h3 = (uint32_t)(v3 >> 32);
    d[0] = l0; d[1] = h0; d[2] = l1; d[3] = h1;
    d[4] = l2; d[5] = h2; d[6] = l3; d[7] = h3;
    d[8] = l0; d[9] = h0; d[10] = l1; d[11] = h1;
    d[12] = l2; d[13] = h2; d[14] = l3; d[15] = h3;
  } else {
    write_fe(SLOP_DIN(0), a);
    write_fe(SLOP_DIN(8), b);
  }
  SLOP_REG32(SLOP_CTRL) = 1u | (SLOP_ENG_FIELD << 4) | (op << 6);
  wait_done();
  read_fe(r);
}

void slop_fe_add(const slop_fe_t *a, const slop_fe_t *b, slop_fe_t *r) {
  fe_op(SLOP_FLD_ADD, a, b, r);
}
void slop_fe_sub(const slop_fe_t *a, const slop_fe_t *b, slop_fe_t *r) {
  fe_op(SLOP_FLD_SUB, a, b, r);
}
void slop_fe_mul(const slop_fe_t *a, const slop_fe_t *b, slop_fe_t *r) {
  fe_op(SLOP_FLD_MUL, a, b, r);
}

void slop_fe_pow(const slop_fe_t *a, const slop_fe_t *e, slop_fe_t *r) {
  slop_fe_t acc, base = *a;
  slop_fe_set_u64(&acc, 1);
  for (int i = 255; i >= 0; i--) {
    slop_fe_mul(&acc, &acc, &acc);
    if ((e->v[i >> 6] >> (i & 63)) & 1) slop_fe_mul(&acc, &base, &acc);
  }
  *r = acc;
}
