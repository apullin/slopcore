/* Ed25519 verify for the Slopcore SDK (RFC 8032 section 5.1.7, the
 * cofactorless check used by sw/ec_ops.py and ref10). Field ops mod
 * p = 2^255 - 19 run on the accelerator's field unit (MODSEL = 1);
 * k = SHA-512(R || A || M) runs on the streaming hash engine. Points are
 * extended twisted Edwards (X:Y:Z:T), a = -1 (add-2008-hwcd-3,
 * dbl-2008-hwcd); [S]B + [k](-A) is one joint double-and-add ladder.
 * Same math as sw/soc-tests/ed25519_soc_test.c (which hashes in
 * software). Variable-time reference code: public inputs only. */
#include "slop.h"

typedef slop_fe_t fe;
#define fe_mul slop_fe_mul

/* Fast branchless modular add/sub mod p = 2^255 - 19 in RV64 GPRs
 * (avoids ~3,100 x 26-register MMIO round-trips per verify). */
static inline void fe_add(const fe *a, const fe *b, fe *r) {
  unsigned __int128 c = (unsigned __int128)a->v[0] + b->v[0];
  uint64_t s0 = (uint64_t)c; c >>= 64;
  c += (unsigned __int128)a->v[1] + b->v[1];
  uint64_t s1 = (uint64_t)c; c >>= 64;
  c += (unsigned __int128)a->v[2] + b->v[2];
  uint64_t s2 = (uint64_t)c; c >>= 64;
  uint64_t s3 = a->v[3] + b->v[3] + (uint64_t)c;
  unsigned __int128 d = (unsigned __int128)s0 + 19u;
  uint64_t t0 = (uint64_t)d; d >>= 64;
  d += s1; uint64_t t1 = (uint64_t)d; d >>= 64;
  d += s2; uint64_t t2 = (uint64_t)d; d >>= 64;
  uint64_t t3 = s3 + (uint64_t)d;
  uint64_t m = -(t3 >> 63);
  r->v[0] = (s0 & ~m) | (t0 & m);
  r->v[1] = (s1 & ~m) | (t1 & m);
  r->v[2] = (s2 & ~m) | (t2 & m);
  r->v[3] = (s3 & ~m) | ((t3 & 0x7fffffffffffffffULL) & m);
}

static inline void fe_sub(const fe *a, const fe *b, fe *r) {
  unsigned __int128 d = (unsigned __int128)a->v[0] - b->v[0];
  uint64_t s0 = (uint64_t)d; uint64_t bw = (uint64_t)(d >> 127);
  d = (unsigned __int128)a->v[1] - b->v[1] - bw;
  uint64_t s1 = (uint64_t)d; bw = (uint64_t)(d >> 127);
  d = (unsigned __int128)a->v[2] - b->v[2] - bw;
  uint64_t s2 = (uint64_t)d; bw = (uint64_t)(d >> 127);
  d = (unsigned __int128)a->v[3] - b->v[3] - bw;
  uint64_t s3 = (uint64_t)d; bw = (uint64_t)(d >> 127);
  uint64_t m = -bw;
  unsigned __int128 c = (unsigned __int128)s0 + (0xffffffffffffffedULL & m);
  r->v[0] = (uint64_t)c; c >>= 64;
  c += (unsigned __int128)s1 + m;
  r->v[1] = (uint64_t)c; c >>= 64;
  c += (unsigned __int128)s2 + m;
  r->v[2] = (uint64_t)c; c >>= 64;
  r->v[3] = s3 + (0x7fffffffffffffffULL & m) + (uint64_t)c;
}

static const fe kD = {{0x75eb4dca135978a3ULL, 0x00700a4d4141d8abULL,
                       0x8cc740797779e898ULL, 0x52036cee2b6ffe73ULL}};
static const fe k2D = {{0xebd69b9426b2f159ULL, 0x00e0149a8283b156ULL,
                        0x198e80f2eef3d130ULL, 0x2406d9dc56dffce7ULL}};
static const fe kSqrtM1 = {{0xc4ee1b274a0ea0b0ULL, 0x2f431806ad2fe478ULL,
                            0x2b4d00993dfbd7a7ULL, 0x2b8324804fc1df0bULL}};
static const fe kBx = {{0xc9562d608f25d51aULL, 0x692cc7609525a7b2ULL,
                        0xc0a4e231fdd6dc5cULL, 0x216936d3cd6e53feULL}};
static const fe kBy = {{0x6666666666666658ULL, 0x6666666666666666ULL,
                        0x6666666666666666ULL, 0x6666666666666666ULL}};
static const fe kBt = {{0x6dde8ab3a5b7dda3ULL, 0x20f09f80775152f5ULL,
                        0x66ea4e8e64abe37dULL, 0x67875f0fd78b7665ULL}};
static const fe kP = {{0xffffffffffffffedULL, 0xffffffffffffffffULL,
                       0xffffffffffffffffULL, 0x7fffffffffffffffULL}};
static const fe kL = {{0x5812631a5cf5d3edULL, 0x14def9dea2f79cd6ULL,
                       0x0000000000000000ULL, 0x1000000000000000ULL}};

static inline void fe_sqrn(fe *r, const fe *x, int n) {
  fe_mul(x, x, r);
  for (int i = 1; i < n; i++) fe_mul(r, r, r);
}

/* Addition chain for z^((p-5)/8) = z^(2^252 - 3): 252S + 11M (vs 506M). */
static void fe_pow_pm5d8(const fe *z, fe *out) {
  fe t0, t1, t2;
  fe_sqrn(&t0, z, 1);
  fe_sqrn(&t1, &t0, 2);
  fe_mul(z, &t1, &t1);
  fe_mul(&t0, &t1, &t0);
  fe_sqrn(&t0, &t0, 1);
  fe_mul(&t1, &t0, &t0);
  fe_sqrn(&t1, &t0, 5);
  fe_mul(&t1, &t0, &t0);
  fe_sqrn(&t1, &t0, 10);
  fe_mul(&t1, &t0, &t1);
  fe_sqrn(&t2, &t1, 20);
  fe_mul(&t2, &t1, &t1);
  fe_sqrn(&t1, &t1, 10);
  fe_mul(&t1, &t0, &t0);
  fe_sqrn(&t1, &t0, 50);
  fe_mul(&t1, &t0, &t1);
  fe_sqrn(&t2, &t1, 100);
  fe_mul(&t2, &t1, &t1);
  fe_sqrn(&t1, &t1, 50);
  fe_mul(&t1, &t0, &t0);
  fe_sqrn(&t0, &t0, 2);
  fe_mul(&t0, z, out);
}

/* Addition chain for z^(p-2) = z^(2^255 - 21): 254S + 11M (vs 506M). */
static void fe_pow_pm2(const fe *z, fe *out) {
  fe t0, t1, t2, t3;
  fe_sqrn(&t0, z, 1);
  fe_sqrn(&t1, &t0, 2);
  fe_mul(z, &t1, &t1);
  fe_mul(&t0, &t1, &t0);
  fe_sqrn(&t2, &t0, 1);
  fe_mul(&t1, &t2, &t1);
  fe_sqrn(&t2, &t1, 5);
  fe_mul(&t2, &t1, &t1);
  fe_sqrn(&t2, &t1, 10);
  fe_mul(&t2, &t1, &t2);
  fe_sqrn(&t3, &t2, 20);
  fe_mul(&t3, &t2, &t2);
  fe_sqrn(&t2, &t2, 10);
  fe_mul(&t2, &t1, &t1);
  fe_sqrn(&t2, &t1, 50);
  fe_mul(&t2, &t1, &t2);
  fe_sqrn(&t3, &t2, 100);
  fe_mul(&t3, &t2, &t2);
  fe_sqrn(&t2, &t2, 50);
  fe_mul(&t2, &t1, &t1);
  fe_sqrn(&t1, &t1, 5);
  fe_mul(&t1, &t0, out);
}

static int bit(const fe *a, int i) { return (int)((a->v[i >> 6] >> (i & 63)) & 1); }
static int is_zero(const fe *a) { return (a->v[0] | a->v[1] | a->v[2] | a->v[3]) == 0; }

static void from_le(fe *r, const uint8_t *b) {
  for (int i = 0; i < 4; i++) {
    uint64_t w = 0;
    for (int j = 7; j >= 0; j--) w = (w << 8) | b[8 * i + j];
    r->v[i] = w;
  }
}
static void to_le(uint8_t *b, const fe *a) {
  for (int i = 0; i < 32; i++) b[i] = (uint8_t)(a->v[i >> 3] >> (8 * (i & 7)));
}
static int cmp(const fe *a, const fe *b) {
  for (int i = 3; i >= 0; i--) {
    if (a->v[i] != b->v[i]) return a->v[i] > b->v[i] ? 1 : -1;
  }
  return 0;
}
static void bn_sub(const fe *a, const fe *b, fe *r) {
  uint64_t bw = 0;
  for (int i = 0; i < 4; i++) {
    uint64_t t = a->v[i] - b->v[i];
    uint64_t b1 = t > a->v[i];
    uint64_t o = t - bw;
    bw = b1 | (o > t);
    r->v[i] = o;
  }
}
/* r = (512-bit little-endian string) mod L, bit-serial. */
static void reduce512(fe *r, const uint8_t b[64]) {
  fe acc = {{0, 0, 0, 0}};
  for (int i = 511; i >= 0; i--) {
    for (int j = 3; j > 0; j--) acc.v[j] = (acc.v[j] << 1) | (acc.v[j - 1] >> 63);
    acc.v[0] = (acc.v[0] << 1) | ((b[i >> 3] >> (i & 7)) & 1);
    if (cmp(&acc, &kL) >= 0) bn_sub(&acc, &kL, &acc);
  }
  *r = acc;
}

typedef struct {
  fe x, y, z, t;
} pt;

static void pt_add(const pt *p, const pt *q, pt *r) {
  fe a, b, c, d, e, f, g, h, t;
  fe_sub(&p->y, &p->x, &a);
  fe_sub(&q->y, &q->x, &t);
  fe_mul(&a, &t, &a);
  fe_add(&p->y, &p->x, &b);
  fe_add(&q->y, &q->x, &t);
  fe_mul(&b, &t, &b);
  fe_mul(&p->t, &q->t, &c);
  fe_mul(&c, &k2D, &c);
  fe_mul(&p->z, &q->z, &d);
  fe_add(&d, &d, &d);
  fe_sub(&b, &a, &e);
  fe_sub(&d, &c, &f);
  fe_add(&d, &c, &g);
  fe_add(&b, &a, &h);
  fe_mul(&e, &f, &r->x);
  fe_mul(&g, &h, &r->y);
  fe_mul(&e, &h, &r->t);
  fe_mul(&f, &g, &r->z);
}

static void pt_dbl(const pt *p, pt *r) {
  fe a, b, c, e, f, g, h, zero = {{0, 0, 0, 0}};
  fe_mul(&p->x, &p->x, &a);
  fe_mul(&p->y, &p->y, &b);
  fe_mul(&p->z, &p->z, &c);
  fe_add(&c, &c, &c);
  fe_sub(&b, &a, &g);
  fe_sub(&g, &c, &f);
  fe_add(&a, &b, &h);
  fe_sub(&zero, &h, &h);
  fe_add(&p->x, &p->y, &e);
  fe_mul(&e, &e, &e);
  fe_add(&e, &h, &e);
  fe_mul(&e, &f, &r->x);
  fe_mul(&g, &h, &r->y);
  fe_mul(&e, &h, &r->t);
  fe_mul(&f, &g, &r->z);
}

/* RFC 8032 section 5.1.3 point decoding; returns 0 on success. */
static int pt_decode(pt *r, const uint8_t enc[32]) {
  fe y, y2, u, v, v3, v7, t, x, vx2, negu, one = {{1, 0, 0, 0}}, zero = {{0, 0, 0, 0}};
  from_le(&y, enc);
  int sign = (int)(y.v[3] >> 63);
  y.v[3] &= 0x7fffffffffffffffULL;
  if (cmp(&y, &kP) >= 0) return 1;
  fe_mul(&y, &y, &y2);
  fe_sub(&y2, &one, &u);       /* u = y^2 - 1     */
  fe_mul(&y2, &kD, &v);
  fe_add(&v, &one, &v);        /* v = d y^2 + 1   */
  fe_mul(&v, &v, &v3);
  fe_mul(&v3, &v, &v3);        /* v^3             */
  fe_mul(&v3, &v3, &v7);
  fe_mul(&v7, &v, &v7);        /* v^7             */
  fe_mul(&u, &v7, &t);
  fe_pow_pm5d8(&t, &t);
  fe_mul(&u, &v3, &x);
  fe_mul(&x, &t, &x);          /* candidate root  */
  fe_mul(&x, &x, &vx2);
  fe_mul(&vx2, &v, &vx2);
  fe_sub(&zero, &u, &negu);
  if (slop_fe_eq(&vx2, &negu)) {
    fe_mul(&x, &kSqrtM1, &x);
  } else if (!slop_fe_eq(&vx2, &u)) {
    return 1;                  /* not on the curve */
  }
  if (is_zero(&x) && sign) return 1;
  if ((int)(x.v[0] & 1) != sign) fe_sub(&zero, &x, &x);
  r->x = x;
  r->y = y;
  slop_fe_set_u64(&r->z, 1);
  fe_mul(&x, &y, &r->t);
  return 0;
}

static void pt_encode(const pt *p, uint8_t out[32]) {
  fe zi, x, y;
  fe_pow_pm2(&p->z, &zi);
  fe_mul(&p->x, &zi, &x);
  fe_mul(&p->y, &zi, &y);
  y.v[3] |= (x.v[0] & 1) << 63;
  to_le(out, &y);
}

int slop_ed25519_verify(const uint8_t pub[32], const void *msg, size_t len,
                         const uint8_t sig[64]) {
  pt a, b, acc;
  fe s, k, zero = {{0, 0, 0, 0}};
  uint8_t digest[64], enc[32];

  from_le(&s, sig + 32);
  if (cmp(&s, &kL) >= 0) return SLOP_ED25519_BAD_S;
  slop_fe_modsel(SLOP_MOD_CURVE25519);
  if (pt_decode(&a, pub)) return SLOP_ED25519_BAD_KEY;

  /* k = SHA-512(R || A || M) mod L, hashed by the streaming engine. */
  slop_hash_init(SLOP_HASH_SHA512);
  slop_hash_update(sig, 32);
  slop_hash_update(pub, 32);
  slop_hash_update(msg, len);
  slop_hash_final(digest, 64);
  reduce512(&k, digest);

  /* 2-bit x 2-bit joint Shamir table T[4*sb + kb] = [sb]B + [kb](-A). */
  pt tbl[16];
  fe_sub(&zero, &a.x, &a.x);
  fe_sub(&zero, &a.t, &a.t);
  b.x = kBx;
  b.y = kBy;
  slop_fe_set_u64(&b.z, 1);
  b.t = kBt;
  tbl[0].x = zero;
  slop_fe_set_u64(&tbl[0].y, 1);
  slop_fe_set_u64(&tbl[0].z, 1);
  tbl[0].t = zero;
  tbl[1] = a;
  pt_dbl(&a, &tbl[2]);
  pt_add(&tbl[2], &a, &tbl[3]);
  tbl[4] = b;
  pt_dbl(&b, &tbl[8]);
  pt_add(&tbl[8], &b, &tbl[12]);
  for (int sb = 1; sb <= 3; sb++) {
    for (int kb = 1; kb <= 3; kb++) {
      pt_add(&tbl[4 * sb], &tbl[kb], &tbl[4 * sb + kb]);
    }
  }
  acc = tbl[0];
  for (int i = 254; i >= 0; i -= 2) {
    pt_dbl(&acc, &acc);
    pt_dbl(&acc, &acc);
    int idx = (bit(&s, i + 1) << 3) | (bit(&s, i) << 2) |
              (bit(&k, i + 1) << 1) | bit(&k, i);
    if (idx) pt_add(&acc, &tbl[idx], &acc);
  }
  pt_encode(&acc, enc);
  uint8_t d = 0;
  for (int i = 0; i < 32; i++) d |= enc[i] ^ sig[i];
  return d ? SLOP_ED25519_MISMATCH : SLOP_ED25519_OK;
}
