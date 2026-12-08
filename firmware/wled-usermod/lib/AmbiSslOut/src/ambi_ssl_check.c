/* AmbiBottom v0.59: fails the build if the smaller outgoing buffer did not reach the TLS sources */
#include "common.h"
#include "mbedtls/ssl.h"
#include "mbedtls/ssl_internal.h"
_Static_assert(MBEDTLS_SSL_OUT_CONTENT_LEN == 2048, "AmbiSslOut: MBEDTLS_USER_CONFIG_FILE not applied (out)");
_Static_assert(MBEDTLS_SSL_IN_CONTENT_LEN == 16384, "AmbiSslOut: the incoming buffer must stay 16 KB");
_Static_assert(MBEDTLS_SSL_OUT_BUFFER_LEN < 4096, "AmbiSslOut: outgoing buffer not small");
int ambi_ssl_out_len(void) { return MBEDTLS_SSL_OUT_BUFFER_LEN; }
