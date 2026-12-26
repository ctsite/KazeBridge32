// SPDX-License-Identifier: GPL-3.0-or-later

#include "kb_ota_slot.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "bootloader_common.h"
#include "esp_flash_partitions.h"
#include "esp_image_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_secure_boot.h"
#include "esp_system.h"
#include "kb_crypto.h"
#include "kb_ota_rules.h"
#include "psa/crypto.h"
#include "sdkconfig.h"
#if CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME
#include "rom/secure_boot.h"
#endif

static const char *TAG = "ota";

#define SECTOR 4096u
#define SHA_LEN 32

// The project's public key (CMakeLists.txt): the ECDSA point, or the hash
// of the RSA key.
extern const uint8_t PROJECT_KEY[] asm("_binary_kb_project_key_bin_start");
extern const uint8_t PROJECT_KEY_END[] asm("_binary_kb_project_key_bin_end");

// ---- Whole ---------------------------------------------------------------------

// Every image ESP-IDF builds ends with its own SHA-256.
static bool whole(const esp_partition_t *part, size_t size, esp_image_metadata_t *m)
{
    const esp_partition_pos_t pos = {.offset = part->address, .size = part->size};
    uint8_t sha[SHA_LEN];
    return esp_image_get_metadata(&pos, m) == ESP_OK && m->image.hash_appended && m->image_len <= size &&
           esp_partition_get_sha256(part, sha) == ESP_OK; // compares it with the content
}

// ---- Signed by the project -------------------------------------------------------

static bool sha256_of(const esp_partition_t *part, size_t len, uint8_t out[SHA_LEN])
{
    uint8_t *buf = malloc(SECTOR);
    psa_hash_operation_t op = PSA_HASH_OPERATION_INIT;
    bool ok = buf && psa_crypto_init() == PSA_SUCCESS && psa_hash_setup(&op, PSA_ALG_SHA_256) == PSA_SUCCESS;
    for (size_t at = 0; ok && at < len; at += SECTOR) {
        const size_t n = len - at < SECTOR ? len - at : SECTOR;
        ok = esp_partition_read(part, at, buf, n) == ESP_OK && psa_hash_update(&op, buf, n) == PSA_SUCCESS;
    }
    size_t n = 0;
    ok = ok && psa_hash_finish(&op, out, SHA_LEN, &n) == PSA_SUCCESS && n == SHA_LEN;
    psa_hash_abort(&op);
    free(buf);
    return ok;
}

#if CONFIG_SECURE_SIGNED_APPS_RSA_SCHEME

// ESP32-S3 and ESP32-C6: the image is padded to a sector, and the next one
// holds the RSA-3072 signature together with its public key. The project's
// key is known by the SHA-256 of that key field; the arithmetic is ESP-IDF's.
// bootloader_support/src/secure_boot_v2/secure_boot_rsa_signature.c
esp_err_t verify_rsa_signature_block(const ets_secure_boot_signature_t *sig, const uint8_t *digest,
                                     const ets_secure_boot_sig_block_t *trusted);

// ESP-IDF looks for the running image's signature at every start and stops
// one without. It does nothing else while the chip's own secure boot is off,
// as it always is here.
void __wrap_esp_secure_boot_init_checks(void);
void __wrap_esp_secure_boot_init_checks(void)
{
}

static slot_image_t signature(const esp_partition_t *part, size_t size, size_t image_len)
{
    const size_t body = (image_len + SECTOR - 1) / SECTOR * SECTOR;
    if (body + SECTOR > size) {
        return SLOT_UNSIGNED;
    }
    slot_image_t is = SLOT_UNCHECKED;
    ets_secure_boot_signature_t *sig = malloc(sizeof(*sig));
    if (sig && esp_partition_read(part, body, sig, sizeof(*sig)) == ESP_OK) {
        const ets_secure_boot_sig_block_t *b = &sig->block[0];
        uint8_t digest[SHA_LEN], key[SHA_LEN];
        if (b->magic_byte != ETS_SECURE_BOOT_V2_SIGNATURE_MAGIC) {
            is = SLOT_UNSIGNED;
        } else if (kb_sha256(&b->key, sizeof(b->key), key) && sha256_of(part, body, digest)) {
            is = b->version == ESP_SECURE_BOOT_V2_RSA && PROJECT_KEY_END - PROJECT_KEY == SHA_LEN &&
                         memcmp(key, PROJECT_KEY, SHA_LEN) == 0 && verify_rsa_signature_block(sig, digest, b) == ESP_OK
                     ? SLOT_OFFICIAL
                     : SLOT_BAD_SIGNATURE;
        }
    }
    free(sig);
    return is;
}

#else

// Classic ESP32: 68 bytes behind the image, a version of 0 and an ECDSA
// P-256 signature. ESP-IDF checks it with one key only, that of the build's
// own signature, so the project's is checked here.
#define POINT_LEN 64 // x and y

static bool ecdsa_ok(const uint8_t digest[SHA_LEN], const uint8_t *sig)
{
    uint8_t point[1 + POINT_LEN] = {0x04}; // uncompressed
    if (PROJECT_KEY_END - PROJECT_KEY != POINT_LEN || psa_crypto_init() != PSA_SUCCESS) {
        return false;
    }
    memcpy(point + 1, PROJECT_KEY, POINT_LEN);
    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_key_id_t key;
    if (psa_import_key(&attr, point, sizeof(point), &key) != PSA_SUCCESS) {
        return false;
    }
    const bool ok = psa_verify_hash(key, PSA_ALG_ECDSA(PSA_ALG_SHA_256), digest, SHA_LEN, sig, POINT_LEN) == PSA_SUCCESS;
    psa_destroy_key(key);
    return ok;
}

static slot_image_t signature(const esp_partition_t *part, size_t size, size_t image_len)
{
    esp_secure_boot_sig_block_t b;
    if (image_len + sizeof(b) > size || esp_partition_read(part, image_len, &b, sizeof(b)) != ESP_OK || b.version != 0) {
        return SLOT_UNSIGNED;
    }
    uint8_t digest[SHA_LEN];
    if (!sha256_of(part, image_len, digest)) {
        return SLOT_UNCHECKED;
    }
    return ecdsa_ok(digest, b.signature) ? SLOT_OFFICIAL : SLOT_BAD_SIGNATURE;
}

#endif

slot_image_t slot_inspect(const esp_partition_t *part, size_t size)
{
    esp_image_metadata_t m;
    if (size > part->size) {
        size = part->size;
    }
    return whole(part, size, &m) ? signature(part, size, m.image_len) : SLOT_DAMAGED;
}

// ---- The next start ----------------------------------------------------------------

// As esp_ota_set_boot_partition does, without its look at the signature.
// The record of the version running now stays as it is, whatever an earlier
// update left in the other one: the bootloader goes back to it.
esp_err_t slot_select(const esp_partition_t *part)
{
    const esp_partition_t *data = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_DATA_OTA, NULL);
    const int slots = esp_ota_get_app_partition_count(), slot = part->subtype - ESP_PARTITION_SUBTYPE_APP_OTA_MIN;
    if (!data || slot < 0 || slot >= slots) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_ota_select_entry_t rec[2];
    for (int i = 0; i < 2; i++) {
        esp_err_t err = esp_partition_read(data, i * SECTOR, &rec[i], sizeof(rec[i]));
        if (err != ESP_OK) {
            return err;
        }
    }
    const int active = bootloader_common_get_active_otadata(rec);
    uint32_t seq;
    const int at = otar_next_record(active, active < 0 ? 0 : rec[active].ota_seq, slot, slots, &seq);
    esp_ota_select_entry_t next;
    memset(&next, 0xFF, sizeof(next));
    next.ota_seq = seq;
    next.ota_state = ESP_OTA_IMG_NEW;
    next.crc = bootloader_common_ota_select_crc(&next);
    esp_err_t err = esp_partition_erase_range(data, at * SECTOR, SECTOR);
    return err == ESP_OK ? esp_partition_write(data, at * SECTOR, &next, sizeof(next)) : err;
}

void slot_go_back(void)
{
    esp_ota_mark_app_invalid_rollback_and_reboot();
    // ESP-IDF only goes back to a version it would install, so to none
    // without a signature. The bootloader doesn't ask: a version still on
    // trial at a restart is given up for the one before it.
    const esp_partition_t *other = esp_ota_get_next_update_partition(NULL);
    esp_image_metadata_t m;
    if (other && other != esp_ota_get_running_partition() && whole(other, other->size, &m)) {
        esp_restart();
    }
    ESP_LOGE(TAG, "No previous version to go back to; staying with this one");
}
