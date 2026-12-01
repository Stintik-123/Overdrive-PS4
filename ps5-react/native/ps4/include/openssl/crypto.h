#pragma once
#ifdef __cplusplus
extern "C" {
#endif
void OPENSSL_cleanse(void *ptr, unsigned long len);
int CRYPTO_memcmp(const void *a, const void *b, unsigned long len);
#ifdef __cplusplus
}
#endif
