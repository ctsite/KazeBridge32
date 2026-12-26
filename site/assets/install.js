// SPDX-License-Identifier: GPL-3.0-or-later
// Install page: which manifest the ESP Web Tools button uses, the "own
// build" option, which flashes a merged image from this computer, and the
// board check. ESP Web Tools picks a build by chip family alone, so before
// its dialog opens the page reads the board's chip and flash size with
// esptool-js and moves to the option whose build fits: a classic ESP32 with
// 4 MB gets the 4 MB build (docs/firmware-update.md#first-install-from-the-browser).
// It also reads whether the chip carries PSRAM, and before installing on a
// board that will run the reduced bridge, says so and asks.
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
  const board = root.querySelector('[data-board]');
  const confirmBox = root.querySelector('[data-confirm]');
  const help = document.querySelector('[data-usb-help]');
  let ownManifest = null;
  let ownImage = null;
  let ownInfo = null;
  let busy = false;
  // Set when reading the board ended without a dialog for a reason the page
  // can't name: the next click then goes to ESP Web Tools as it is.
  let bypass = false;

  // esp_chip_id_t from the image header -> ESP Web Tools chip family, and
  // where that chip's bootloader (the start of a merged image's data) sits.
  const FAMILIES = {
    0x00: ['ESP32', 0x1000], 0x02: ['ESP32-S2', 0x1000], 0x05: ['ESP32-C3', 0],
    0x09: ['ESP32-S3', 0], 0x0c: ['ESP32-C2', 0], 0x0d: ['ESP32-C6', 0],
    0x10: ['ESP32-H2', 0], 0x12: ['ESP32-P4', 0x2000], 0x14: ['ESP32-C61', 0],
    0x17: ['ESP32-C5', 0x2000],
  };
  const APP_DESC_MAGIC = 0xabcd5432;

  // The port as ESP Web Tools opens it for its dialog.
  const OPEN = { baudRate: 115200, bufferSize: 8192 };
  // How long running firmware gets to answer Improv before the board is
  // read, as long as ESP Web Tools' dialog gives it.
  const PROBE_MS = 1500;

  // Improv Serial (components/kb_net/src/kb_net_improv.c): "IMPROV", version
  // 1, type 3 (RPC), length 2, command 2 (current state) with no data, and the
  // checksum, the low byte of the sum of everything before it.
  const MAGIC = [...'IMPROV'].map((c) => c.charCodeAt(0));
  const PING = (() => {
    const b = [...MAGIC, 1, 3, 2, 2, 0];
    return new Uint8Array([...b, b.reduce((s, x) => s + x, 0) & 0xff, 10]);
  })();
  const REPLY = [...MAGIC, 1];

  const fill = (s, vars) => s.replace(/\{(\w+)\}/g, (_, k) => (k in vars ? vars[k] : ''));
  const code = (s) => s.replace(/`([^`]+)`/g, '$1');
  const msg = (key, vars) => code(fill(T[key], vars || {}));
  const size = (n) => (n >= 1 << 20 ? (n / (1 << 20)).toFixed(2) + ' MB' : Math.ceil(n / 1024) + ' KB');
  const mb = (n) => (n >= 1 ? n + ' MB' : n * 1024 + ' KB');
  const sleep = (ms) => new Promise((resolve) => setTimeout(resolve, ms));
  const abs = (path) => new URL(path, document.baseURI).href;
  // Only once a visitor allowed analytics (analytics.js); on the privacy page.
  const track = (name, params) => { if (window.kbTrack) window.kbTrack(name, params); };

  // A merged image starts at flash offset 0, so the bootloader's image header
  // is at the chip's bootloader offset, and it is not an app image. Byte 3's
  // high nibble is the flash size it was built for (esp_image_flash_size_t).
  async function inspect(f) {
    const b = new Uint8Array(await f.slice(0, 0x2040).arrayBuffer());
    for (const at of [0, 0x1000, 0x2000]) {
      if (b.length < at + 0x24 || b[at] !== 0xe9) continue;
      const known = FAMILIES[b[at + 12] | (b[at + 13] << 8)];
      if (!known) return { error: T.own_unknown };
      if (known[1] !== at) return { error: code(T.own_not_merged) };
      const word = (b[at + 0x20] | (b[at + 0x21] << 8) | (b[at + 0x22] << 16) | (b[at + 0x23] << 24)) >>> 0;
      if (word === APP_DESC_MAGIC) return { error: code(T.own_app) };
      const nibble = b[at + 3] >> 4;
      return { family: known[0], flash: nibble <= 7 ? 1 << nibble : null };
    }
    return { error: code(T.own_not_merged) };
  }

  // Which option to install on a board found to be {chip, flash (MB or
  // null)}: the chosen one if its build for the chip fits the flash, else
  // the other official option whose build does. An unknown flash size keeps
  // the choice. options: {value: {builds: [{chip, flash}]}}; image: the own
  // build's {chip, flash}. Returns {use, unknown} or {refuse, vars}.
  function pick(options, choice, found, image) {
    if (choice === 'own') {
      if (image.chip !== found.chip) return { refuse: 'det_own_chip', vars: { image: image.chip } };
      if (found.flash && image.flash && image.flash > found.flash) {
        return { refuse: 'det_own_small', vars: { need: mb(image.flash) } };
      }
      return { use: choice, unknown: !found.flash };
    }
    const builds = (value) => options[value].builds.filter((b) => b.chip === found.chip);
    const order = [choice, ...Object.keys(options).filter((v) => v !== choice)].filter((v) => builds(v).length);
    if (!order.length) return { refuse: 'det_no_build', vars: {} };
    if (!found.flash) return { use: order[0], unknown: true };
    const fits = order.find((v) => builds(v).some((b) => b.flash <= found.flash));
    if (fits) return { use: fits, unknown: false };
    const need = Math.min(...order.flatMap(builds).map((b) => b.flash));
    return { refuse: 'det_small', vars: { need: mb(need) } };
  }

  // Whether the bridge will run reduced on a board found to be {chip, psram}
  // with option `use` (docs/architecture.md#full-and-reduced-bridges): the
  // warning's key, or null for a full bridge or an own build, whose options
  // the page can't know. psram is the chip's feature list as esptool-js
  // reads it from eFuses, or null when it couldn't. Only PSRAM inside the
  // chip shows there: a classic ESP32 on a WROVER module carries its own.
  function reducedWarning(found, use) {
    if (use === 'own') return null;
    if (use === '4mb') return 'det_reduced_4mb';
    if (found.chip === 'ESP32-C6') return 'det_no_psram';
    if (found.psram === null) return 'det_psram_unknown';
    if (found.chip === 'ESP32-S3') {
      // The S3 builds use octal PSRAM, which the chips with 8 MB inside
      // have; the ones with 2 MB have quad PSRAM, which they can't use.
      return /PSRAM 8MB/.test(found.psram) ? null : 'det_no_psram';
    }
    if (/PSRAM/.test(found.psram)) return null;
    return found.chip === 'ESP32' ? 'det_psram_unknown' : 'det_no_psram';
  }

  // Ask before installing a reduced bridge. Resolves true for "Install
  // Anyway", false for "Cancel".
  function ask(text) {
    say(text, 'bad');
    confirmBox.hidden = false;
    return new Promise((resolve) => {
      const done = (yes) => (e) => {
        e.preventDefault();
        confirmBox.hidden = true;
        resolve(yes);
      };
      confirmBox.querySelector('[data-anyway]').addEventListener('click', done(true), { once: true });
      confirmBox.querySelector('[data-cancel]').addEventListener('click', done(false), { once: true });
      confirmBox.querySelector('[data-anyway]').focus();
    });
  }

  function clearOwn() {
    if (ownManifest) URL.revokeObjectURL(ownManifest);
    if (ownImage) URL.revokeObjectURL(ownImage);
    ownManifest = ownImage = ownInfo = null;
  }

  const option = (value) => root.querySelector('input[name="fw"][value="' + value + '"]');
  const choice = () => {
    const opt = root.querySelector('input[name="fw"]:checked');
    return opt ? opt.value : 'own';
  };

  function update() {
    const opt = root.querySelector('input[name="fw"]:checked');
    const isOwn = !opt || opt.value === 'own';
    own.hidden = !isOwn;
    for (const el of root.querySelectorAll('[data-not-own]')) el.hidden = isOwn;
    const manifest = isOwn ? ownManifest : opt.dataset.manifest;
    if (manifest) button.setAttribute('manifest', manifest);
    else button.removeAttribute('manifest');
    activate.disabled = busy || !manifest;
    for (const input of root.querySelectorAll('input')) input.disabled = busy;
  }

  function say(text, kind) {
    board.textContent = text;
    board.className = 'own-status' + (kind ? ' ' + kind : '');
  }

  file.addEventListener('change', async () => {
    clearOwn();
    say('');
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
        ownInfo = { chip: r.family, flash: r.flash };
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
    if (e.target.name === 'fw') {
      say('');
      update();
    }
  });
  update();

  // Whether firmware on the board answers Improv within ms. Asked once to
  // learn whether it runs any, and again after reading the board, to wait
  // until it is back: ESP Web Tools' dialog then finds it and offers an
  // update that keeps the settings, as it does without the board check.
  async function waitImprov(port, ms) {
    const reader = port.readable.getReader();
    const writer = port.writable.getWriter();
    const end = Date.now() + ms;
    let matched = 0;
    let pending = reader.read();
    try {
      while (Date.now() < end) {
        await writer.write(PING);
        const until = Math.min(end, Date.now() + 1000);
        while (Date.now() < until) {
          const r = await Promise.race([pending, sleep(until - Date.now()).then(() => null)]);
          if (!r) break;
          if (r.done) return false;
          pending = reader.read();
          for (const b of r.value) {
            matched = b === REPLY[matched] ? matched + 1 : b === REPLY[0] ? 1 : 0;
            if (matched === REPLY.length) return true;
          }
        }
      }
      return false;
    } finally {
      await reader.cancel().catch(() => {});
      reader.releaseLock();
      writer.releaseLock();
    }
  }

  // The chip and flash size, read in the bootloader as ESP Web Tools reads
  // them before installing; then the board is reset to its firmware, as
  // ESP Web Tools does after installing, and the port is left closed.
  async function readBoard(port) {
    const { ESPLoader, Transport } = await import(abs(data.lib.esptool));
    const transport = new Transport(port, false);
    const loader = new ESPLoader({ transport, baudrate: 115200, romBaudrate: 115200 });
    try {
      await loader.main();
      let flash = null;
      try {
        const m = /^(\d+)(KB|MB)$/.exec((await loader.detectFlashSize()) || '');
        if (m) flash = m[2] === 'MB' ? Number(m[1]) : m[1] / 1024;
      } catch (err) {
        console.warn(err);
      }
      let psram = null;
      try {
        psram = (await loader.chip.getChipFeatures(loader)).join(' ');
      } catch (err) {
        console.warn(err);
      }
      return { chip: loader.chip.CHIP_NAME, flash, psram };
    } finally {
      try {
        await transport.setRTS(true);
        await sleep(100);
        await loader.after();
      } catch (err) {
        console.warn(err);
      }
      await transport.disconnect().catch((err) => console.warn(err));
    }
  }

  async function closePort(port) {
    if (port.readable) await port.close().catch((err) => console.warn(err));
  }

  // Read the board and choose the option to install. Returns what to say
  // and whether to wait for Improv, or null when nothing fits the board.
  async function check(port) {
    say(msg('det_reading'));
    let improv = false;
    try {
      await port.open(OPEN);
      improv = await waitImprov(port, PROBE_MS);
    } catch (err) {
      console.warn(err);
    }
    await closePort(port);
    let found;
    try {
      found = await readBoard(port);
    } catch (err) {
      console.error(err);
      return { improv, text: msg('det_failed'), kind: 'bad' };
    }
    const chosen = choice();
    const vars = { chip: found.chip, size: found.flash ? mb(found.flash) : '' };
    const r = pick(data.options, chosen, found, ownInfo);
    if (r.refuse) {
      say(msg(r.refuse, { ...vars, ...r.vars }), 'bad');
      return null;
    }
    if (r.use !== chosen) {
      option(r.use).checked = true;
      update();
    }
    const warning = reducedWarning(found, r.use);
    const confirm = warning ? msg(warning, vars) : null;
    if (r.unknown) return { improv, confirm, chip: found.chip, text: msg('det_unknown', vars), kind: 'bad' };
    if (r.use === chosen) return { improv, confirm, chip: found.chip, text: msg('det_found', vars), kind: 'ok' };
    const heading = option(r.use).closest('label').querySelector('strong').textContent;
    return { improv, confirm, chip: found.chip, text: msg('det_moved', { ...vars, option: heading }), kind: 'ok' };
  }

  // What is installed, by the names of the release's builds.
  function installing(chip) {
    const name = chip.toLowerCase().replace('-', '');
    const use = choice();
    return { build: use === 'own' ? 'own' : use === '4mb' ? name + '-4mb' : name, chip: name };
  }

  // Whether an installation starts, and how it ends: the dialog also opens for
  // the logs and the Wi-Fi settings. It only says when it closes, so its state
  // is read while it is open (tools/build_site.py checks that this version of
  // ESP Web Tools has it).
  function follow(el, what) {
    let last;
    const timer = setInterval(() => {
      const s = el._installState;
      const state = s && s.state;
      if (state === last) return;
      if (state && !last) track('install_start', what);
      if (state === 'finished') track('install_done', what);
      if (state === 'error') track('install_fail', { ...what, fail_reason: String((s.details && s.details.error) || 'unknown') });
      last = state;
    }, 500);
    el.addEventListener('closed', () => clearInterval(timer), { once: true });
  }

  // Open ESP Web Tools' dialog on the port, as its own button does. Returns
  // false when the port can't be opened again.
  async function handOver(port, plan) {
    say(plan.text, plan.kind);
    try {
      if (!port.readable) await port.open(OPEN);
    } catch (err) {
      console.error(err);
      return false;
    }
    if (plan.improv) {
      say(plan.text + ' ' + msg('det_wait'), plan.kind);
      try {
        await waitImprov(port, data.wait * 1000);
      } catch (err) {
        console.warn(err);
      }
      say(plan.text, plan.kind);
    }
    try {
      await import(abs(data.lib.dialog));
    } catch (err) {
      console.error(err);
      await closePort(port);
      root.classList.add('ewt-failed');
      return true;
    }
    const el = document.createElement('ewt-install-dialog');
    el.port = port;
    el.manifestPath = abs(button.getAttribute('manifest'));
    el.overrides = button.overrides;
    el.addEventListener('closed', () => closePort(port), { once: true });
    document.body.appendChild(el);
    const what = plan.chip ? installing(plan.chip) : { build: choice() === 'own' ? 'own' : 'unknown', chip: 'unknown' };
    follow(el, what);
    return true;
  }

  async function choosePort() {
    try {
      return await navigator.serial.requestPort();
    } catch (err) {
      if (err && err.name === 'NotFoundError') {
        // ESP Web Tools shows its own help here; the page's is translated.
        say(msg('det_no_port', { help: help ? help.querySelector('summary').textContent : '' }));
        if (help) {
          help.open = true;
          const smooth = !matchMedia('(prefers-reduced-motion: reduce)').matches;
          help.scrollIntoView({ behavior: smooth ? 'smooth' : 'auto', block: 'center' });
        }
      } else {
        say(String((err && err.message) || err), 'bad');
      }
      return null;
    }
  }

  async function run() {
    const port = await choosePort();
    if (!port) return;
    busy = true;
    update();
    try {
      const plan = await check(port);
      if (plan && plan.confirm && !(await ask(plan.text + ' ' + plan.confirm))) {
        say(msg('det_cancelled'));
        return;
      }
      if (plan && !(await handOver(port, plan))) {
        bypass = true;
        say(plan.text + ' ' + msg('det_retry'), 'bad');
      }
    } finally {
      busy = false;
      update();
    }
  }

  // ESP Web Tools' button asks for the port and opens its dialog itself. On
  // a computer the page takes the click to read the board first. Chrome on
  // Android, where ESP Web Tools talks to the board over WebUSB, keeps its
  // flow and the option chosen by hand, and the page says so.
  activate.addEventListener('click', (e) => {
    if (!('serial' in navigator) || /Android/.test(navigator.userAgent)) {
      say(msg('det_manual'));
      track('install_start', { build: choice() === 'own' ? 'own' : 'unknown', chip: 'unknown' });
      return;
    }
    if (bypass) {
      bypass = false;
      return;
    }
    e.preventDefault();
    e.stopPropagation();
    if (!busy) run();
  });

  // A link to a closed section (#esptool, #own, #boards) opens it.
  const openTarget = () => {
    const el = location.hash.length > 1 && document.getElementById(location.hash.slice(1));
    if (el && el.tagName === 'DETAILS') el.open = true;
  };
  window.addEventListener('hashchange', openTarget);
  openTarget();

  // ESP Web Tools is served from this site; say so if it failed to load.
  window.addEventListener('load', () => {
    if (!customElements.get('esp-web-install-button')) root.classList.add('ewt-failed');
  });
})();
