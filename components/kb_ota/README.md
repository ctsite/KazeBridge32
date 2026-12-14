# kb_ota

Firmware updates: GitHub Releases check, download and upload streamed into the inactive OTA slot, rejection of unsigned or mismatching images and of images for another chip, post-update self-test that marks the image valid or rolls back, and manual rollback.

Depends on: `kb_net`, `kb_core`.

Spec: [firmware-update.md](../../docs/firmware-update.md)
