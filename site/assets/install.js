// SPDX-License-Identifier: GPL-3.0-or-later
// Install page: which manifest the ESP Web Tools button uses, and the
// "own build" option, which flashes a merged image from this computer.
(() => {
  const root = document.querySelector('[data-installer]');
  if (!root) return;
  const data = JSON.parse(root.dataset.t);
  const T = data.t;
  const button = root.querySelector('esp-web-install-button');
  const activate = button.querySelector('[slot="activate"]');
  const own = root.querySelector('[data-own]');
  const file = own.querySelector('input[type="file"]');
  const status = own.querySelector('[data-own-status]');
  let ownManifest = null;
  let ownImage = null;

  // esp_chip_id_t from the image header -> ESP Web Tools chip family, and
  // where that chip's bootloader (the start of a merged image's data) sits.
  const FAMILIES = {
    0x00: ['ESP32', 0x1000], 0x02: ['ESP32-S2', 0x1000], 0x05: ['ESP32-C3', 0],
    0x09: ['ESP32-S3', 0], 0x0c: ['ESP32-C2', 0], 0x0d: ['ESP32-C6', 0],
    0x10: ['ESP32-H2', 0], 0x12: ['ESP32-P4', 0x2000], 0x14: ['ESP32-C61', 0],
    0x17: ['ESP32-C5', 0x2000],
  };
  const APP_DESC_MAGIC = 0xabcd5432;

  const fill = (s, vars) => s.replace(/\{(\w+)\}/g, (_, k) => (k in vars ? vars[k] : ''));
  const code = (s) => s.replace(/`([^`]+)`/g, '$1');
  const size = (n) => (n >= 1 << 20 ? (n / (1 << 20)).toFixed(2) + ' MB' : Math.ceil(n / 1024) + ' KB');

  // A merged image starts at flash offset 0, so the bootloader's image header
  // is at the chip's bootloader offset, and it is not an app image.
  async function inspect(f) {
    const b = new Uint8Array(await f.slice(0, 0x2040).arrayBuffer());
    for (const at of [0, 0x1000, 0x2000]) {
      if (b.length < at + 0x24 || b[at] !== 0xe9) continue;
      const known = FAMILIES[b[at + 12] | (b[at + 13] << 8)];
      if (!known) return { error: T.own_unknown };
      if (known[1] !== at) return { error: code(T.own_not_merged) };
      const word = (b[at + 0x20] | (b[at + 0x21] << 8) | (b[at + 0x22] << 16) | (b[at + 0x23] << 24)) >>> 0;
      if (word === APP_DESC_MAGIC) return { error: code(T.own_app) };
      return { family: known[0] };
    }
    return { error: code(T.own_not_merged) };
  }

  function clearOwn() {
    if (ownManifest) URL.revokeObjectURL(ownManifest);
    if (ownImage) URL.revokeObjectURL(ownImage);
    ownManifest = ownImage = null;
  }

  function update() {
    const opt = root.querySelector('input[name="fw"]:checked');
    const isOwn = !opt || opt.value === 'own';
    own.hidden = !isOwn;
    for (const el of root.querySelectorAll('[data-not-own]')) el.hidden = isOwn;
    const manifest = isOwn ? ownManifest : opt.dataset.manifest;
    if (manifest) button.setAttribute('manifest', manifest);
    else button.removeAttribute('manifest');
    activate.disabled = !manifest;
  }

  file.addEventListener('change', async () => {
    clearOwn();
    status.textContent = '';
    status.className = 'own-status';
    const f = file.files && file.files[0];
    if (f) {
      const r = await inspect(f);
      if (r.error) {
        status.textContent = r.error;
        status.classList.add('bad');
      } else {
        ownImage = URL.createObjectURL(f);
        const manifest = {
          name: 'KazeBridge32',
          version: T.own_version,
          new_install_prompt_erase: true,
          new_install_improv_wait_time: data.wait,
          builds: [{ chipFamily: r.family, parts: [{ path: ownImage, offset: 0 }] }],
        };
        ownManifest = URL.createObjectURL(new Blob([JSON.stringify(manifest)], { type: 'application/json' }));
        status.textContent = fill(T.own_ok, { chip: r.family, size: size(f.size) });
        status.classList.add('ok');
      }
    }
    update();
  });

  root.addEventListener('change', (e) => {
    if (e.target.name === 'fw') update();
  });
  update();

  // ESP Web Tools is served from this site; say so if it failed to load.
  window.addEventListener('load', () => {
    if (!customElements.get('esp-web-install-button')) root.classList.add('ewt-failed');
  });
})();
