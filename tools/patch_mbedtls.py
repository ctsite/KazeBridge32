#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Copy mbedTLS's TLS sources into the build and give the copy back the RSA
key exchange (TLS_RSA_WITH_AES_*).

Mbed TLS 4 removed it, and some air conditioner adapters speak nothing else.
The SDK stays as it is: the build compiles this copy of mbedtls/library in
its place. The suites are defined but not in the default list, so only a
connection that asks for them by number offers them (kb_tls_local.c).

Each edit names the text it changes, which must occur exactly once. When an
SDK update moves that text, the script stops the build and says which edit
needs a look.

    patch_mbedtls.py --src <mbedtls>/library --out DIR
    patch_mbedtls.py --src <mbedtls>/library --check

The C code inserted below is adapted from Mbed TLS 3.6.6 (the suite table of
library/ssl_ciphersuites.c; ssl_write_encrypted_pms() and
ssl_parse_server_key_exchange() of library/ssl_tls12_client.c), changed to
encrypt through PSA:

    Copyright The Mbed TLS Contributors
    SPDX-License-Identifier: Apache-2.0 OR GPL-2.0-or-later
"""

import argparse
import re
import sys
from pathlib import Path

# The edits were reviewed against this version only.
VERSION = "4.1.0"

INTERNAL_H = "ssl_ciphersuites_internal.h"
SUITES_C = "ssl_ciphersuites.c"
CLIENT_C = "ssl_tls12_client.c"
TLS_C = "ssl_tls.c"


def switch_head(function):
    return (
        f"static inline int {function}(const mbedtls_ssl_ciphersuite_t *info)\n"
        "{\n"
        "    switch (info->MBEDTLS_PRIVATE(key_exchange)) {\n"
    )


RSA_CASE = "        case KB_KEY_EXCHANGE_RSA:\n"


def suite(number, name, cipher, mac):
    return (
        f'    {{ {number}, "{name}",\n'
        f"      MBEDTLS_CIPHER_{cipher}, MBEDTLS_MD_{mac}, KB_KEY_EXCHANGE_RSA,\n"
        "      0,\n"
        "      MBEDTLS_SSL_VERSION_TLS1_2, MBEDTLS_SSL_VERSION_TLS1_2 },\n"
    )


SUITES = (
    suite("0x009D", "TLS-RSA-WITH-AES-256-GCM-SHA384", "AES_256_GCM", "SHA384")
    + suite("0x009C", "TLS-RSA-WITH-AES-128-GCM-SHA256", "AES_128_GCM", "SHA256")
    + suite("0x003D", "TLS-RSA-WITH-AES-256-CBC-SHA256", "AES_256_CBC", "SHA256")
    + suite("0x003C", "TLS-RSA-WITH-AES-128-CBC-SHA256", "AES_128_CBC", "SHA256")
    + suite("0x0035", "TLS-RSA-WITH-AES-256-CBC-SHA", "AES_256_CBC", "SHA1")
    + suite("0x002F", "TLS-RSA-WITH-AES-128-CBC-SHA", "AES_128_CBC", "SHA1")
)

SUITES_END = """
    { 0, "",
      MBEDTLS_CIPHER_NONE, MBEDTLS_MD_NONE, MBEDTLS_KEY_EXCHANGE_NONE,
"""

WRITE_PREMASTER = """/* The RSA key exchange: 48 bytes chosen here, sent encrypted with the key in
 * the server's certificate. Adapted from Mbed TLS 3.6.6. */
_Static_assert(MBEDTLS_PREMASTER_SIZE >= 48, "no room for an RSA premaster secret");

MBEDTLS_CHECK_RETURN_CRITICAL
static int kb_write_rsa_premaster(mbedtls_ssl_context *ssl, size_t offset, size_t *olen)
{
    int ret = MBEDTLS_ERR_ERROR_CORRUPTION_DETECTED;
    psa_status_t status;
    psa_key_attributes_t attributes = PSA_KEY_ATTRIBUTES_INIT;
    mbedtls_svc_key_id_t key = MBEDTLS_SVC_KEY_ID_INIT;
    unsigned char *p = ssl->handshake->premaster;
    size_t len = 0;
    mbedtls_pk_context *peer_pk;

#if !defined(MBEDTLS_SSL_KEEP_PEER_CERTIFICATE)
    peer_pk = &ssl->handshake->peer_pubkey;
#else
    if (ssl->session_negotiate->peer_cert == NULL) {
        return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    }
    peer_pk = &ssl->session_negotiate->peer_cert->pk;
#endif

    if (mbedtls_pk_get_type(peer_pk) != MBEDTLS_PK_RSA) {
        MBEDTLS_SSL_DEBUG_MSG(1, ("certificate key type mismatch"));
        mbedtls_ssl_send_alert_message(ssl, MBEDTLS_SSL_ALERT_LEVEL_FATAL,
                                       MBEDTLS_SSL_ALERT_MSG_UNSUPPORTED_CERT);
        return MBEDTLS_ERR_SSL_BAD_CERTIFICATE;
    }

    mbedtls_ssl_write_version(p, ssl->conf->transport, MBEDTLS_SSL_VERSION_TLS1_2);
    status = psa_generate_random(p + 2, 46);
    if (status != PSA_SUCCESS) {
        return MBEDTLS_ERR_SSL_HW_ACCEL_FAILED;
    }
    ssl->handshake->pmslen = 48;

    ret = mbedtls_pk_get_psa_attributes(peer_pk, PSA_KEY_USAGE_ENCRYPT, &attributes);
    if (ret != 0) {
        return ret;
    }
    psa_set_key_usage_flags(&attributes, PSA_KEY_USAGE_ENCRYPT);
    ret = mbedtls_pk_import_into_psa(peer_pk, &attributes, &key);
    if (ret != 0) {
        MBEDTLS_SSL_DEBUG_RET(1, "mbedtls_pk_import_into_psa", ret);
        return ret;
    }
    status = psa_asymmetric_encrypt(key, PSA_ALG_RSA_PKCS1V15_CRYPT, p, ssl->handshake->pmslen,
                                    NULL, 0, ssl->out_msg + offset + 2,
                                    MBEDTLS_SSL_OUT_CONTENT_LEN - offset - 2, &len);
    psa_destroy_key(key);
    if (status != PSA_SUCCESS) {
        MBEDTLS_SSL_DEBUG_RET(1, "psa_asymmetric_encrypt", (int) status);
        return MBEDTLS_ERR_SSL_HW_ACCEL_FAILED;
    }
    MBEDTLS_PUT_UINT16_BE(len, ssl->out_msg, offset);
    *olen = len + 2;

#if !defined(MBEDTLS_SSL_KEEP_PEER_CERTIFICATE)
    /* Not needed any more. */
    mbedtls_pk_free(peer_pk);
#endif
    return 0;
}

"""

WRITE_CKE = """MBEDTLS_CHECK_RETURN_CRITICAL
static int ssl_write_client_key_exchange(mbedtls_ssl_context *ssl)
{
"""

PARSE_SKE_LOG = """    MBEDTLS_SSL_DEBUG_MSG(2, ("=> parse server key exchange"));
"""

SKIP_SKE = """
    /* The RSA key exchange has no such message. The next one is read by the
     * next step. */
    if (ciphersuite_info->key_exchange == KB_KEY_EXCHANGE_RSA) {
        MBEDTLS_SSL_DEBUG_MSG(2, ("<= skip parse server key exchange"));
        mbedtls_ssl_handshake_increment_state(ssl);
        return 0;
    }
"""

WRITE_CKE_LOG = """    MBEDTLS_SSL_DEBUG_MSG(2, ("=> write client key exchange"));
"""

WRITE_RSA_BRANCH = """
    if (ciphersuite_info->key_exchange == KB_KEY_EXCHANGE_RSA) {
        header_len = 4;
        if ((ret = kb_write_rsa_premaster(ssl, header_len, &content_len)) != 0) {
            return ret;
        }
    } else
"""

USAGE_ANCHOR = """                usage = MBEDTLS_X509_KU_DIGITAL_SIGNATURE;
                break;

            /* Don't use default: we want warnings when adding new values */
"""

USAGE_RSA = """                usage = MBEDTLS_X509_KU_DIGITAL_SIGNATURE;
                break;

            case KB_KEY_EXCHANGE_RSA:
                usage = MBEDTLS_X509_KU_KEY_ENCIPHERMENT;
                break;

            /* Don't use default: we want warnings when adding new values */
"""

# (file, what it does, anchor, replacement)
EDITS = [
    (
        INTERNAL_H,
        "a number for the key exchange",
        '#include "mbedtls/pk.h"\n',
        '#include "mbedtls/pk.h"\n\n'
        "/* The RSA key exchange, after the last mbedtls_key_exchange_type_t. */\n"
        "#define KB_KEY_EXCHANGE_RSA 0x80\n",
    ),
    (
        INTERNAL_H,
        "the server may ask for a client certificate",
        switch_head("mbedtls_ssl_ciphersuite_cert_req_allowed"),
        switch_head("mbedtls_ssl_ciphersuite_cert_req_allowed") + RSA_CASE,
    ),
    (
        INTERNAL_H,
        "the server sends a certificate",
        switch_head("mbedtls_ssl_ciphersuite_uses_srv_cert"),
        switch_head("mbedtls_ssl_ciphersuite_uses_srv_cert") + RSA_CASE,
    ),
    (
        SUITES_C,
        "the suites, defined but not in the default list",
        SUITES_END,
        "\n    /* RSA key exchange: offered only by connections that list them. */\n" + SUITES + SUITES_END,
    ),
    (CLIENT_C, "no ServerKeyExchange", PARSE_SKE_LOG, PARSE_SKE_LOG + SKIP_SKE),
    (CLIENT_C, "write the premaster secret", WRITE_CKE, WRITE_PREMASTER + WRITE_CKE),
    (CLIENT_C, "the ClientKeyExchange", WRITE_CKE_LOG, WRITE_CKE_LOG + WRITE_RSA_BRANCH),
    (TLS_C, "the key usage of a checked certificate", USAGE_ANCHOR, USAGE_RSA),
]


def fail(message):
    sys.exit(f"patch_mbedtls.py: {message}")


def patched(src):
    """The edited files' new text by name, or stop with the reason."""
    header = src.parent / "include" / "mbedtls" / "build_info.h"
    if not header.is_file():
        fail(f"{src} is not mbedTLS's library directory")
    found = re.search(r'#define\s+MBEDTLS_VERSION_STRING\s+"([^"]+)"', header.read_text(encoding="utf-8"))
    version = found.group(1) if found else "unknown"
    if version != VERSION:
        fail(f"mbedTLS is {version}, the edits were made for {VERSION}: review them, then change VERSION")
    texts = {}
    for name, what, old, new in EDITS:
        if name not in texts:
            path = src / name
            if not path.is_file():
                fail(f"{path} is missing")
            texts[name] = path.read_text(encoding="utf-8")
        count = texts[name].count(old)
        if count != 1:
            fail(f"{name}: the place for \"{what}\" occurs {count} times, not once; the SDK changed there")
        texts[name] = texts[name].replace(old, new)
    return texts


def write_if_changed(path, data):
    """Leave an unchanged file alone, so it isn't compiled again."""
    if not path.is_file() or path.read_bytes() != data:
        path.write_bytes(data)


def main():
    ap = argparse.ArgumentParser(description="Copy mbedTLS's library with the RSA key exchange added.")
    ap.add_argument("--src", type=Path, required=True, help="mbedTLS's library directory")
    what = ap.add_mutually_exclusive_group(required=True)
    what.add_argument("--out", type=Path, help="write the copy here")
    what.add_argument("--check", action="store_true", help="only check that every edit has its place")
    args = ap.parse_args()

    texts = patched(args.src)
    if args.check:
        print(f"mbedTLS {VERSION}: all {len(EDITS)} edits have their place")
        return
    if args.out.resolve() == args.src.resolve():
        fail("the copy must not go over the SDK's own files")
    args.out.mkdir(parents=True, exist_ok=True)
    names = {p.name for p in args.src.iterdir() if p.suffix in (".c", ".h")}
    for old in args.out.iterdir():
        if old.suffix in (".c", ".h") and old.name not in names:
            old.unlink()
    for name in sorted(names):
        data = texts[name].encode("utf-8") if name in texts else (args.src / name).read_bytes()
        write_if_changed(args.out / name, data)


if __name__ == "__main__":
    main()
