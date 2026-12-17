# kb_ota

Firmware updates: release check at the build options' update URL (`KB_OTA_URL`; official images read the project site's `release.json`, a copy of the latest release's) for this build's asset, download and upload streamed into the inactive OTA slot, rejection of unsigned or mismatching images and of images for another chip or flash size, post-update self-test that marks the image valid or rolls back, and manual rollback.

Depends on: `kb_core`, `kb_net`, `kb_settings`.

Spec: [firmware-update.md](../../docs/firmware-update.md)
