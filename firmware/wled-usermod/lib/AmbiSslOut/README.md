# AmbiSslOut (v0.59)

The TLS layer of **mbedTLS 2.28.7** exactly as ESP-IDF v4.4.7 ships it (espressif/mbedtls commit
`2b8e772fc1cb0732cda3bae7d1e9d6f4cfaf63d9`, files from `library/`, unchanged), built with
`MBEDTLS_SSL_OUT_CONTENT_LEN 2048` (see `src/ambi_ssl_out.h`). The linker takes these objects instead of
the same ones in the framework's prebuilt `libmbedtls_2.a`; crypto and x509 stay the framework's.

Why: two TLS/DTLS connections (Hue stream + JointSpace) with 2 x 16 KB buffers each did not fit next to
Wi-Fi and the web page (panics with JointSpace on, 2026-11-23..25). Outgoing data here is small.

Licence: Apache-2.0 (Mbed TLS is dual Apache-2.0 / GPL-2.0-or-later; `LICENSE` is Mbed TLS's own).
