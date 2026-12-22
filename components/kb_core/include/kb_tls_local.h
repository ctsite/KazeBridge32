// SPDX-License-Identifier: GPL-3.0-or-later
//
// TLS for adapters on the local network whose TLS is years old.
#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Give this to esp_http_client as `crt_bundle_attach`, with `tls_version`
// TLS 1.2 and `skip_cert_common_name_check`. The connection then
//   - offers the suites with an RSA key exchange after the usual ECDHE ones
//     (the build adds them back to mbedTLS: tools/patch_mbedtls.py),
//   - accepts a key exchange signed with SHA-1,
//   - does NOT check the certificate: these adapters sign their own.
// So never use it for anything beyond the local network. Connections
// without it are not changed in any way.
esp_err_t kb_tls_local_attach(void *conf);

#ifdef __cplusplus
}
#endif
