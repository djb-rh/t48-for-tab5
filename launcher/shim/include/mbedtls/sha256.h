// The one mbedTLS call the burner makes (checking One ROM downloads), in software.
#pragma once
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
int mbedtls_sha256(const unsigned char *input, size_t ilen, unsigned char output[32], int is224);
#ifdef __cplusplus
}
#endif
