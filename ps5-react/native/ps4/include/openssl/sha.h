#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
unsigned char *SHA256(const unsigned char *data, size_t len, unsigned char *out);
#ifdef __cplusplus
}
#endif
