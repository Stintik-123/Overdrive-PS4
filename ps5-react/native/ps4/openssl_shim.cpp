#include <openssl/evp.h>
#include <openssl/sha.h>
#include <openssl/rand.h>
#include <openssl/crypto.h>
#include <mbedtls/aes.h>
#include <mbedtls/entropy.h>
#include <mbedtls/ctr_drbg.h>
#include <mbedtls/md.h>
#include <mbedtls/sha256.h>
#include <string.h>
#include <new>

struct EVP_MD_CTX {
  mbedtls_md_context_t md;
  bool started;
  unsigned int digest_size;
};

struct EVP_CIPHER_CTX {
  mbedtls_aes_context aes;
  unsigned char iv[16];
  bool key_set;
};

static const EVP_MD k_sha1 = {};
static const EVP_MD k_sha256 = {};
static const EVP_CIPHER k_aes_256_cbc = {};

EVP_MD_CTX *EVP_MD_CTX_new(void) {
  EVP_MD_CTX *ctx = new (std::nothrow) EVP_MD_CTX{};
  if (ctx)
    mbedtls_md_init(&ctx->md);
  return ctx;
}

void EVP_MD_CTX_free(EVP_MD_CTX *ctx) {
  if (!ctx)
    return;
  mbedtls_md_free(&ctx->md);
  delete ctx;
}

const EVP_MD *EVP_sha1(void) { return &k_sha1; }
const EVP_MD *EVP_sha256(void) { return &k_sha256; }

int EVP_DigestInit_ex(EVP_MD_CTX *ctx, const EVP_MD *type, void *impl) {
  (void)impl;
  if (!ctx)
    return 0;
  const mbedtls_md_type_t md_type = type == &k_sha1 ? MBEDTLS_MD_SHA1 : MBEDTLS_MD_SHA256;
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(md_type);
  if (!info)
    return 0;
  mbedtls_md_free(&ctx->md);
  if (mbedtls_md_setup(&ctx->md, info, 0) != 0)
    return 0;
  if (mbedtls_md_starts(&ctx->md) != 0)
    return 0;
  ctx->started = true;
  ctx->digest_size = static_cast<unsigned int>(mbedtls_md_get_size(info));
  return 1;
}

int EVP_DigestUpdate(EVP_MD_CTX *ctx, const void *data, size_t count) {
  if (!ctx || !ctx->started)
    return 0;
  return mbedtls_md_update(&ctx->md, static_cast<const unsigned char *>(data), count) == 0 ? 1 : 0;
}

int EVP_DigestFinal_ex(EVP_MD_CTX *ctx, unsigned char *md, unsigned int *size) {
  if (!ctx || !ctx->started)
    return 0;
  if (mbedtls_md_finish(&ctx->md, md) != 0)
    return 0;
  if (size)
    *size = ctx->digest_size;
  return 1;
}

EVP_CIPHER_CTX *EVP_CIPHER_CTX_new(void) {
  EVP_CIPHER_CTX *ctx = new (std::nothrow) EVP_CIPHER_CTX{};
  if (ctx)
    mbedtls_aes_init(&ctx->aes);
  return ctx;
}

void EVP_CIPHER_CTX_free(EVP_CIPHER_CTX *ctx) {
  if (!ctx)
    return;
  mbedtls_aes_free(&ctx->aes);
  delete ctx;
}

const EVP_CIPHER *EVP_aes_256_cbc(void) { return &k_aes_256_cbc; }

int EVP_DecryptInit_ex(EVP_CIPHER_CTX *ctx, const EVP_CIPHER *cipher, void *impl,
                       const unsigned char *key, const unsigned char *iv) {
  (void)impl;
  if (!ctx || (cipher && cipher != &k_aes_256_cbc))
    return 0;
  if (cipher && key) {
    if (mbedtls_aes_setkey_dec(&ctx->aes, key, 256) != 0)
      return 0;
    ctx->key_set = true;
  }
  if (iv)
    memcpy(ctx->iv, iv, 16);
  return 1;
}

int EVP_CIPHER_CTX_set_padding(EVP_CIPHER_CTX *ctx, int padding) {
  (void)ctx;
  (void)padding;
  return 1;
}

int EVP_DecryptUpdate(EVP_CIPHER_CTX *ctx, unsigned char *out, int *outl,
                      const unsigned char *in, int inl) {
  if (!ctx || !ctx->key_set || !outl || inl < 0 || (inl % 16) != 0 || (!in && inl) || (!out && inl))
    return 0;
  *outl = 0;
  if (!inl)
    return 1;
  unsigned char iv[16];
  memcpy(iv, ctx->iv, 16);
  if (mbedtls_aes_crypt_cbc(&ctx->aes, MBEDTLS_AES_DECRYPT, static_cast<size_t>(inl), iv, in, out) != 0)
    return 0;
  memcpy(ctx->iv, in + inl - 16, 16);
  *outl = inl;
  return 1;
}

int PKCS5_PBKDF2_HMAC(const char *pass, int passlen, const unsigned char *salt,
                      int saltlen, int iter, const EVP_MD *digest, int keylen,
                      unsigned char *out) {
  (void)digest;
  const mbedtls_md_info_t *info = mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if (!info || !pass || passlen < 0 || !salt || saltlen < 0 || keylen <= 0 || iter <= 0)
    return 0;
  mbedtls_md_context_t ctx;
  mbedtls_md_init(&ctx);
  if (mbedtls_md_setup(&ctx, info, 1) != 0) {
    mbedtls_md_free(&ctx);
    return 0;
  }
  if (mbedtls_md_hmac_starts(&ctx, reinterpret_cast<const unsigned char *>(pass),
                             static_cast<size_t>(passlen)) != 0) {
    mbedtls_md_free(&ctx);
    return 0;
  }
  unsigned char u[32], t[32];
  int block = 1;
  int made = 0;
  while (made < keylen) {
    unsigned char counter[4] = {static_cast<unsigned char>(block >> 24),
                                static_cast<unsigned char>(block >> 16),
                                static_cast<unsigned char>(block >> 8),
                                static_cast<unsigned char>(block)};
    if (mbedtls_md_hmac_update(&ctx, salt, static_cast<size_t>(saltlen)) != 0 ||
        mbedtls_md_hmac_update(&ctx, counter, 4) != 0 ||
        mbedtls_md_hmac_finish(&ctx, u) != 0) {
      mbedtls_md_free(&ctx);
      return 0;
    }
    memcpy(t, u, sizeof t);
    for (int i = 1; i < iter; i++) {
      if (mbedtls_md_hmac_reset(&ctx) != 0 ||
          mbedtls_md_hmac_update(&ctx, u, sizeof u) != 0 ||
          mbedtls_md_hmac_finish(&ctx, u) != 0) {
        mbedtls_md_free(&ctx);
        return 0;
      }
      for (size_t j = 0; j < sizeof t; j++)
        t[j] ^= u[j];
    }
    const int chunk = keylen - made < static_cast<int>(sizeof t) ? keylen - made : static_cast<int>(sizeof t);
    memcpy(out + made, t, static_cast<size_t>(chunk));
    made += chunk;
    block++;
  }
  OPENSSL_cleanse(u, sizeof u);
  OPENSSL_cleanse(t, sizeof t);
  mbedtls_md_free(&ctx);
  return 1;
}

unsigned char *SHA256(const unsigned char *data, size_t len, unsigned char *out) {
  mbedtls_sha256(data, len, out, 0);
  return out;
}

int RAND_bytes(unsigned char *buf, int num) {
  static mbedtls_ctr_drbg_context drbg;
  static mbedtls_entropy_context entropy;
  static bool ready = [] {
    mbedtls_ctr_drbg_init(&drbg);
    mbedtls_entropy_init(&entropy);
    const char *personal = "overdrive-ps4";
    return mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &entropy,
                                 reinterpret_cast<const unsigned char *>(personal),
                                 sizeof(personal) - 1) == 0;
  }();
  if (!ready || num < 0)
    return 0;
  if (mbedtls_ctr_drbg_random(&drbg, buf, static_cast<size_t>(num)) != 0)
    return 0;
  return 1;
}

void OPENSSL_cleanse(void *ptr, unsigned long len) {
  volatile unsigned char *p = static_cast<volatile unsigned char *>(ptr);
  while (len--)
    *p++ = 0;
}

int CRYPTO_memcmp(const void *a, const void *b, unsigned long len) {
  const volatile unsigned char *x = static_cast<const volatile unsigned char *>(a);
  const volatile unsigned char *y = static_cast<const volatile unsigned char *>(b);
  unsigned char diff = 0;
  for (unsigned long i = 0; i < len; i++)
    diff |= static_cast<unsigned char>(x[i] ^ y[i]);
  return diff;
}
