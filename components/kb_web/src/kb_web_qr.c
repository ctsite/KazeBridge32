// SPDX-License-Identifier: GPL-3.0-or-later
//
// The pairing QR code as a module bitmap: row by row, one bit per module,
// most significant bit first, rows padded to whole bytes, base64.

#include <stdlib.h>
#include <string.h>

#include "kb_web_priv.h"
#include "mbedtls/base64.h"
#include "qrcode.h"

static cJSON *s_result;

static void capture(esp_qrcode_handle_t qr)
{
    int size = esp_qrcode_get_size(qr);
    size_t row = (size_t)(size + 7) / 8;
    size_t n = row * (size_t)size;
    uint8_t *bits = calloc(1, n);
    if (!bits) {
        return;
    }
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            if (esp_qrcode_get_module(qr, x, y)) {
                bits[(size_t)y * row + (size_t)x / 8] |= (uint8_t)(0x80 >> (x % 8));
            }
        }
    }
    size_t olen = 0;
    mbedtls_base64_encode(NULL, 0, &olen, bits, n);
    char *b64 = malloc(olen + 1);
    if (b64 && mbedtls_base64_encode((unsigned char *)b64, olen + 1, &olen, bits, n) == 0) {
        b64[olen] = '\0';
        s_result = cJSON_CreateObject();
        cJSON_AddNumberToObject(s_result, "size", size);
        cJSON_AddStringToObject(s_result, "modules", b64);
    }
    free(b64);
    free(bits);
}

cJSON *qr_json(const char *text)
{
    if (!text || !text[0]) {
        return NULL;
    }
    // Runs on the web server task only, so the static result is safe.
    s_result = NULL;
    esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
    cfg.display_func = capture;
    cfg.max_qrcode_version = 6;
    cfg.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
    esp_qrcode_generate(&cfg, text);
    cJSON *r = s_result;
    s_result = NULL;
    return r;
}
