# kb_ota

Firmware updates: GitHub Releases check, download and upload streamed into the inactive OTA slot, rejection of unsigned or mismatching images, post-update self-test that marks the image valid or rolls back, and manual rollback.

Depends on: `kb_net`, `kb_daikin`.

Spec: [firmware-update.md](../../docs/firmware-update.md)
