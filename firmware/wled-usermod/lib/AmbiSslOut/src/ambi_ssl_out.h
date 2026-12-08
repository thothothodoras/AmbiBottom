/* AmbiBottom v0.59: the TLS layer of mbedTLS 2.28.7 (ESP-IDF v4.4.7's own copy, espressif/mbedtls
 * 2b8e772fc1cb0732cda3bae7d1e9d6f4cfaf63d9), compiled with a SMALLER OUTGOING record buffer.
 *
 * The prebuilt Arduino-ESP32 2.0.17 libmbedtls_2.a gives every TLS / DTLS connection two 16 KB buffers
 * (in + out). The board has two connections at once while the TV streams - the Hue DTLS server and the
 * JointSpace HTTPS client (measured 2026-11-25: ~43 KB for JointSpace alone) - and the heap ran out.
 * What this board SENDS is small (a GET request of a few hundred bytes; DTLS handshake replies with a PSK),
 * so the outgoing buffer can be 2 KB: ~14 KB less per connection. The INCOMING buffer stays 16 KB (the peer
 * may send full-size records). Read by esp_config.h through MBEDTLS_USER_CONFIG_FILE; only these sources
 * are built with it, the rest of mbedTLS (crypto, x509) is the framework's own, the same version.
 */
#pragma once
#define MBEDTLS_SSL_IN_CONTENT_LEN 16384
#define MBEDTLS_SSL_OUT_CONTENT_LEN 2048
