// Writes the test cases for crypto_lib_test.c: published examples, and random
// ones with the answers of OpenSSL's C library, or of zlib for CRC-32. Both are
// used on the computer that builds, nowhere else. The same count gives the same
// cases. Several files share them out, for runs side by side.
//
//   cases <number of random cases> <file>...
#if !__has_include(<openssl/evp.h>) || !__has_include(<zlib.h>)
#error "Needs OpenSSL's C library and zlib: apt-get install libssl-dev zlib1g-dev, or brew install openssl@3"
#endif
#include <openssl/evp.h>
#include <openssl/hmac.h>
#include <zlib.h>

#include <algorithm>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#include "../../../core-tests/gen_random.h"

namespace {

using std::string;  // also for bytes

enum Op { SHA256 = 1, SHA384, SHA512, HMAC256, HMAC384, HMAC512, AES, CTR, GCM, CRC32 };

struct Case {
  string name;
  Op op;
  string key, iv, aad, data;
};
struct Answer {
  string out, tag;
};

[[noreturn]] void fail(const string& what) {
  std::cerr << "cases: " << what << '\n';
  std::exit(1);
}

const uint8_t* bytes(const string& s) { return reinterpret_cast<const uint8_t*>(s.data()); }
uint8_t* bytes(string& s) { return reinterpret_cast<uint8_t*>(s.data()); }
int length(const string& s) { return static_cast<int>(s.size()); }

string hex(const string& digits) {
  string s;
  for (size_t i = 0; i < digits.size(); i += 2)
    s += static_cast<char>(std::stoi(digits.substr(i, 2), nullptr, 16));
  return s;
}

string little_endian(size_t v) {  // 4 bytes
  string s;
  for (int i = 0; i < 4; ++i) s += static_cast<char>(v >> 8 * i);
  return s;
}

// The bytes first, first + 1, ...
string counting(int first, int n) {
  string s;
  for (int i = 0; i < n; ++i) s += static_cast<char>(first + i);
  return s;
}

string sha_name(int op) {
  const char* const kNames[] = {"sha256", "sha384", "sha512"};
  return kNames[op >= HMAC256 ? op - HMAC256 : op - SHA256];
}

// ---- the answers from outside --------------------------------------------
Answer openssl(const Case& c) {
  const auto check = [&](bool ok) {
    if (!ok) fail(c.name + ": OpenSSL reports an error");
  };
  Answer a;
  if (c.op == CRC32) {
    a.out = little_endian(crc32(0, bytes(c.data), static_cast<uInt>(c.data.size())));
  } else if (c.op <= HMAC512) {
    const EVP_MD* sha = EVP_get_digestbyname(sha_name(c.op).c_str());
    unsigned size = 0;
    a.out.resize(EVP_MAX_MD_SIZE);
    if (c.op <= SHA512)
      check(EVP_Digest(bytes(c.data), c.data.size(), bytes(a.out), &size, sha, nullptr));
    else
      check(HMAC(sha, bytes(c.key), length(c.key), bytes(c.data), c.data.size(), bytes(a.out), &size));
    a.out.resize(size);
  } else {
    const char* mode = c.op == AES ? "-ecb" : c.op == CTR ? "-ctr" : "-gcm";
    const string name = "aes-" + std::to_string(8 * c.key.size()) + mode;
    EVP_CIPHER_CTX* aes = EVP_CIPHER_CTX_new();
    int size = 0, rest = 0;
    a.out.resize(c.data.size());
    check(EVP_EncryptInit_ex(aes, EVP_get_cipherbyname(name.c_str()), nullptr, bytes(c.key), bytes(c.iv)));
    check(EVP_CIPHER_CTX_set_padding(aes, 0));
    if (c.op == GCM) check(EVP_EncryptUpdate(aes, nullptr, &size, bytes(c.aad), length(c.aad)));
    check(EVP_EncryptUpdate(aes, bytes(a.out), &size, bytes(c.data), length(c.data)));
    check(EVP_EncryptFinal_ex(aes, bytes(a.out) + size, &rest) && size + rest == length(c.data));
    if (c.op == GCM) {
      a.tag.resize(16);
      check(EVP_CIPHER_CTX_ctrl(aes, EVP_CTRL_AEAD_GET_TAG, 16, a.tag.data()));
    }
    EVP_CIPHER_CTX_free(aes);
  }
  return a;
}

std::vector<string> records;  // case_t in crypto_lib_test.c

void add(const Case& c) {
  const Answer a = openssl(c);
  string record = c.name;
  record.resize(40);
  record += little_endian(c.op);
  for (const string* field : {&c.key, &c.iv, &c.aad, &c.data, &a.out, &a.tag})
    record += little_endian(field->size());
  for (const string* field : {&c.key, &c.iv, &c.aad, &c.data, &a.out, &a.tag}) record += *field;
  record.resize((record.size() + 7) / 8 * 8);
  records.push_back(record);
}

// With the published answer, which OpenSSL must confirm.
void add(const Case& c, const Answer& published) {
  const Answer a = openssl(c);
  if (a.out != published.out || a.tag != published.tag) fail(c.name + ": OpenSSL has another answer");
  add(c);
}

// ---- published examples --------------------------------------------------
// FIPS 180-4's examples (NIST, "SHA_All.pdf"), and the empty message.
void sha_examples() {
  const string abc448 = "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq",
               abc896 = "abcdefghbcdefghicdefghijdefghijkefghijklfghijklmghijklmn"
                        "hijklmnoijklmnopjklmnopqklmnopqrlmnopqrsmnopqrstnopqrstu";
  const struct {
    Op op;
    string message, digest;
  } kExamples[] = {
      {SHA256, "", "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
      {SHA256, "abc", "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"},
      {SHA256, abc448, "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"},
      {SHA384, "", "38b060a751ac96384cd9327eb1b1e36a21fdb71114be07434c0cc7bf63f6e1da"
                   "274edebfe76f65fbd51ad2f14898b95b"},
      {SHA384, "abc", "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded1631a8b605a43ff5bed"
                      "8086072ba1e7cc2358baeca134c825a7"},
      {SHA384, abc896, "09330c33f71147e83d192fc782cd1b4753111b173b3b05d22fa08086e3b0f712"
                       "fcc7c71a557e2db966c3e9fa91746039"},
      {SHA512, "", "cf83e1357eefb8bdf1542850d66d8007d620e4050b5715dc83f4a921d36ce9ce"
                   "47d0d13c5d85f2b0ff8318d2877eec2f63b931bd47417a81a538327af927da3e"},
      {SHA512, "abc", "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea20a9eeee64b55d39a"
                      "2192992a274fc1a836ba3c23a3feebbd454d4423643ce80e2a9ac94fa54ca49f"},
      {SHA512, abc896, "8e959b75dae313da8cf4f72814fc143f8f7779c6eb9f7fa17299aeadb6889018"
                       "501d289e4900f7e4331b99dec4b5433ac7d329eeb6dd26545e96e55b874be909"},
  };
  for (const auto& e : kExamples)
    add({"FIPS 180-4 " + sha_name(e.op), e.op, "", "", "", e.message}, {hex(e.digest), ""});
}

// RFC 4231 (test 5 is about truncated MACs).
void hmac_examples() {
  const string long_key(131, '\xaa');
  const struct {
    int number;
    string key, message, macs[3];
  } kExamples[] = {
      {1, string(20, '\x0b'), "Hi There",
       {"b0344c61d8db38535ca8afceaf0bf12b881dc200c9833da726e9376c2e32cff7",
        "afd03944d84895626b0825f4ab46907f15f9dadbe4101ec682aa034c7cebc59c"
        "faea9ea9076ede7f4af152e8b2fa9cb6",
        "87aa7cdea5ef619d4ff0b4241a1d6cb02379f4e2ce4ec2787ad0b30545e17cde"
        "daa833b7d6b8a702038b274eaea3f4e4be9d914eeb61f1702e696c203a126854"}},
      {2, "Jefe", "what do ya want for nothing?",
       {"5bdcc146bf60754e6a042426089575c75a003f089d2739839dec58b964ec3843",
        "af45d2e376484031617f78d2b58a6b1b9c7ef464f5a01b47e42ec3736322445e"
        "8e2240ca5e69e2c78b3239ecfab21649",
        "164b7a7bfcf819e2e395fbe73b56e0a387bd64222e831fd610270cd7ea250554"
        "9758bf75c05a994a6d034f65f8f0e6fdcaeab1a34d4a6b4b636e070a38bce737"}},
      {3, string(20, '\xaa'), string(50, '\xdd'),
       {"773ea91e36800e46854db8ebd09181a72959098b3ef8c122d9635514ced565fe",
        "88062608d3e6ad8a0aa2ace014c8a86f0aa635d947ac9febe83ef4e55966144b"
        "2a5ab39dc13814b94e3ab6e101a34f27",
        "fa73b0089d56a284efb0f0756c890be9b1b5dbdd8ee81a3655f83e33b2279d39"
        "bf3e848279a722c806b485a47e67c807b946a337bee8942674278859e13292fb"}},
      {4, counting(1, 25), string(50, '\xcd'),
       {"82558a389a443c0ea4cc819899f2083a85f0faa3e578f8077a2e3ff46729665b",
        "3e8a69b7783c25851933ab6290af6ca77a9981480850009cc5577c6e1f573b4e"
        "6801dd23c4a7d679ccf8a386c674cffb",
        "b0ba465637458c6990e5a8c5f61d4af7e576d97ff94b872de76f8050361ee3db"
        "a91ca5c11aa25eb4d679275cc5788063a5f19741120c4f2de2adebeb10a298dd"}},
      {6, long_key, "Test Using Larger Than Block-Size Key - Hash Key First",
       {"60e431591ee0b67f0d8a26aacbf5b77f8e0bc6213728c5140546040f0ee37f54",
        "4ece084485813e9088d2c63a041bc5b44f9ef1012a2b588f3cd11f05033ac4c6"
        "0c2ef6ab4030fe8296248df163f44952",
        "80b24263c7c1a3ebb71493c1dd7be8b49b46d1f41b4aeec1121b013783f8f352"
        "6b56d037e05f2598bd0fd2215d6a1e5295e64f73f63f0aec8b915a985d786598"}},
      {7, long_key,
       "This is a test using a larger than block-size key and a larger than "
       "block-size data. The key needs to be hashed before being used by the "
       "HMAC algorithm.",
       {"9b09ffa71b942fcb27635fbcd5b0e944bfdc63644f0713938a7f51535c3a35e2",
        "6617178e941f020d351e2f254e8fd32c602420feb0b8fb9adccebb82461e99c5"
        "a678cc31e799176d3860e6110c46523e",
        "e37b6a775dc87dbaa4dfa9f96e5e3ffddebd71f8867289865df5a32d20cdc944"
        "b6022cac3c4982b10d5eeb55c3e4de15134676fb6de0446065c97440fa8c6a58"}},
  };
  for (const auto& e : kExamples)
    for (int i = 0; i < 3; ++i) {
      const auto op = static_cast<Op>(HMAC256 + i);
      add({"RFC 4231 test " + std::to_string(e.number) + " " + sha_name(op), op, e.key, "", "", e.message},
          {hex(e.macs[i]), ""});
    }
}

void aes_examples() {
  // FIPS 197 appendix C.
  const string kFips[] = {"69c4e0d86a7b0430d8cdb78070b4c55a", "dda97ca4864cdfe06eaf70a0ec0d7191",
                          "8ea2b7ca516745bfeafc49904b496089"};
  for (int i = 0; i < 3; ++i) {
    const int size = 16 + 8 * i;
    add({"FIPS 197 C, AES-" + std::to_string(8 * size), AES, counting(0, size), "", "",
         hex("00112233445566778899aabbccddeeff")},
        {hex(kFips[i]), ""});
  }

  // SP 800-38A F.1 (single blocks) and F.5 (CTR).
  const string text = hex("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51"
                          "30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710");
  const struct {
    string key, blocks, stream;
  } kExamples[] = {
      {"2b7e151628aed2a6abf7158809cf4f3c",
       "3ad77bb40d7a3660a89ecaf32466ef97f5d3d58503b9699de785895a96fdbaaf"
       "43b1cd7f598ece23881b00e3ed0306887b0c785e27e8ad3f8223207104725dd4",
       "874d6191b620e3261bef6864990db6ce9806f66b7970fdff8617187bb9fffdff"
       "5ae4df3edbd5d35e5b4f09020db03eab1e031dda2fbe03d1792170a0f3009cee"},
      {"8e73b0f7da0e6452c810f32b809079e562f8ead2522c6b7b",
       "bd334f1d6e45f25ff712a214571fa5cc974104846d0ad3ad7734ecb3ecee4eef"
       "ef7afd2270e2e60adce0ba2face6444e9a4b41ba738d6c72fb16691603c18e0e",
       "1abc932417521ca24f2b0459fe7e6e0b090339ec0aa6faefd5ccc2c6f4ce8e94"
       "1e36b26bd1ebc670d1bd1d665620abf74f78a7f6d29809585a97daec58c6b050"},
      {"603deb1015ca71be2b73aef0857d77811f352c073b6108d72d9810a30914dff4",
       "f3eed1bdb5d2a03c064b5a7e3db181f8591ccb10d410ed26dc5ba74a31362870"
       "b6ed21b99ca6f4f9f153e7b1beafed1d23304b7a39f9f3ff067d8d8f9e24ecc7",
       "601ec313775789a5b7a7f504bbf3d228f443e3ca4d62b59aca84e990cacaf5c5"
       "2b0930daa23de94ce87017ba2d84988ddfc9c58db67aada613c2dd08457941a6"},
  };
  for (const auto& e : kExamples) {
    const string key = hex(e.key), name = "AES-" + std::to_string(8 * key.size());
    for (size_t i = 0; i < 64; i += 16)
      add({"SP 800-38A F.1 " + name, AES, key, "", "", text.substr(i, 16)}, {hex(e.blocks).substr(i, 16), ""});
    add({"SP 800-38A F.5 " + name, CTR, key, hex("f0f1f2f3f4f5f6f7f8f9fafbfcfdfeff"), "", text},
        {hex(e.stream), ""});
  }
}

// The examples in the GCM specification that McGrew and Viega submitted to
// NIST, those with 12-byte IVs.
void gcm_examples() {
  const string key = hex("feffe9928665731c6d6a8f9467308308feffe9928665731c6d6a8f9467308308"),
               iv = hex("cafebabefacedbaddecaf888"), aad = hex("feedfacedeadbeeffeedfacedeadbeefabaddad2"),
               text = hex("d9313225f88406e5a55909c5aff5269a86a7a9531534f7da2e4c303d8a318a72"
                          "1c3c0c95956809532fcf0e2449a6b525b16aedf5aa0de657ba637b391aafd255");
  const struct {
    int number;
    size_t size;                         // of the key
    string zeros, empty_tag, zeros_tag;  // key and IV of zeros: text of zeros, no text
    string out, tag, tag_with_aad;
  } kExamples[] = {
      {1, 16, "0388dace60b6a392f328c2b971b2fe78", "58e2fccefa7e3061367f1d57a4e7455a",
       "ab6e47d42cec13bdf53a67b21257bddf",
       "42831ec2217774244b7221b784d0d49ce3aa212f2c02a4e035c17e2329aca12e"
       "21d514b25466931c7d8f6a5aac84aa051ba30b396a0aac973d58e091473f5985",
       "4d5c2af327cd64a62cf35abd2ba6fab4", "5bc94fbc3221a5db94fae95ae7121a47"},
      {7, 24, "98e7247c07f0fe411c267e4384b0f600", "cd33b28ac773f74ba00ed1f312572435",
       "2ff58d80033927ab8ef4d4587514f0fb",
       "3980ca0b3c00e841eb06fac4872a2757859e1ceaa6efd984628593b40ca1e19c"
       "7d773d00c144c525ac619d18c84a3f4718e2448b2fe324d9ccda2710acade256",
       "9924a7c8587336bfb118024db8674a14", "2519498e80f1478f37ba55bd6d27618c"},
      {13, 32, "cea7403d4d606b6e074ec5d3baf39d18", "530f8afbc74536b9a963b4f1c4cb738b",
       "d0d1c8a799996bf0265b98b5d48ab919",
       "522dc1f099567d07f47f37a32a84427d643a8cdcbfe5c0c97598a2bd2555d1aa"
       "8cb08e48590dbb3da7b08b1056828838c5f61e6393ba7a0abcc9f662898015ad",
       "b094dac5d93471bdec1a502270e3cc6c", "76fc6ece0f4e1768cddf8853bb2d551b"},
  };
  for (const auto& e : kExamples) {
    const auto name = [&](int i) { return "GCM spec test " + std::to_string(e.number + i); };
    const string zero_key(e.size, '\0'), zero_iv(12, '\0'), size_key = key.substr(0, e.size);
    add({name(0), GCM, zero_key, zero_iv, "", ""}, {"", hex(e.empty_tag)});
    add({name(1), GCM, zero_key, zero_iv, "", string(16, '\0')}, {hex(e.zeros), hex(e.zeros_tag)});
    add({name(2), GCM, size_key, iv, "", text}, {hex(e.out), hex(e.tag)});
    add({name(3), GCM, size_key, iv, aad, text.substr(0, 60)},
        {hex(e.out).substr(0, 60), hex(e.tag_with_aad)});
  }
}

// ---- random cases --------------------------------------------------------
// The numbers are drawn in the order in which they are written: the fields
// of a Case in { } are computed from left to right.

// Python's randbytes(). The last word may be shorter: its upper bits.
string random_bytes(int n) {
  string s;
  for (int left = n; left > 0; left -= 4) {
    const int size = std::min(left, 4);
    s += little_endian(rng() >> (32 - 8 * size)).substr(0, size);
  }
  return s;
}
int key_size() { return 16 + 8 * below(3); }

// Every length around the block sizes, and counters that carry.
void chosen() {
  for (const Op op : {SHA256, SHA384, SHA512})
    for (int n = 0; n < 260; ++n)
      add({sha_name(op) + ", " + std::to_string(n) + " bytes", op, "", "", "", random_bytes(n)});
  for (const Op op : {HMAC256, HMAC384, HMAC512}) {
    const int block = op == HMAC256 ? 64 : 128;
    for (const int n : {0, 1, block - 1, block, block + 1, 2 * block})
      add({"hmac " + sha_name(op) + ", " + std::to_string(n) + "-byte key", op, random_bytes(n), "", "",
           random_bytes(50)});
  }
  for (int n = 0; n < 150; ++n) {
    const int size = key_size();
    const string bytes = ", " + std::to_string(n) + " bytes";
    add({"crc32" + bytes, CRC32, "", "", "", random_bytes(n)});
    add({"ctr" + bytes, CTR, random_bytes(size), random_bytes(16), "", random_bytes(n)});
    add({"gcm" + bytes, GCM, random_bytes(size), random_bytes(12), "", random_bytes(n)});
    add({"gcm" + bytes + " of aad", GCM, random_bytes(size), random_bytes(12), random_bytes(n),
         random_bytes(n % 7)});
  }
  for (int back = 0; back < 12; ++back)
    for (const int bits : {32, 64, 128}) {
      string iv = random_bytes(16);  // its last `bits` bits: 2^bits - 1 - back
      std::reverse(iv.begin(), iv.end());
      iv.replace(16 - bits / 8, bits / 8, bits / 8, '\xff');
      iv[15] = static_cast<char>(255 - back);
      add({"ctr, 2^" + std::to_string(bits) + " after " + std::to_string(back + 1) + " blocks", CTR,
           random_bytes(16), iv, "", random_bytes(170)});
    }
}

void random_case(int number) {
  Case c{"random case " + std::to_string(number), static_cast<Op>(SHA256 + below(CRC32)), "", "", "", ""};
  const int n = c.op == AES ? 16 : real() < 0.9 ? below(700) : below(4097);
  if (c.op >= HMAC256 && c.op <= HMAC512) c.key = random_bytes(below(300));
  if (c.op >= AES && c.op <= GCM) c.key = random_bytes(key_size());
  c.iv = random_bytes(c.op == CTR ? 16 : c.op == GCM ? 12 : 0);
  if (c.op == GCM) {
    const int sizes[] = {0, 13, 16, below(300)};
    c.aad = random_bytes(sizes[below(4)]);
  }
  c.data = random_bytes(n);
  add(c);
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: cases <number of random cases> <file>...\n";
    return 1;
  }
  sha_examples();
  hmac_examples();
  aes_examples();
  gcm_examples();
  // The check value in the catalogues of CRC algorithms ("CRC-32/ISO-HDLC").
  add({"CRC-32 check value", CRC32, "", "", "", "123456789"}, {little_endian(0xCBF43926), ""});
  PythonSeed seed{213};
  rng.seed(seed);
  chosen();
  for (int i = 0; i < std::stoi(argv[1]); ++i) random_case(i);

  const size_t files = argc - 2;
  for (size_t i = 0; i < files; ++i) {
    std::ofstream file(argv[i + 2], std::ios::binary);
    for (size_t k = i; k < records.size(); k += files) file << records[k];
    file << string(72, '\0');  // op 0: the end
    if (!file.flush()) fail(string("cannot write ") + argv[i + 2]);
  }
  std::cout << records.size() << " cases\n";
}
