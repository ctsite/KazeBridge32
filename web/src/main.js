// SPDX-License-Identifier: GPL-3.0-or-later
//
// Start-up: where the page begins, the URL hash for settings pages, and
// the DOM event wiring.

// Settings screens reachable through the hash (#status, #unit/<id>, ...).
var SET = {status: 1, unit: 1, add: 1, mqtt: 1, settings: 1, fw: 1, net: 1, info: 1, pairing: 1, logs: 1};

V.boot = function () { return wait(t('loading')); };
V.offline = function () {
  return '<div class="hero badc">' + ic('bang', 36) + '</div><h1>' + T('offTitle') + '</h1><p class="lead">' + T('offLead') + '</p>' +
    '<div class="live ctr">' + spin(16) + '<span>' + T('retrying') + '</span></div>';
};
POLL.offline = [3000, 3000, function () { return boot(); }];

function setInfo(d) {
  // Another version answers after an update: it has its own page.
  if (S.info.version && d && d.version && d.version !== S.info.version) location.reload();
  S.info = d || {};
  applyLang(S.picked || S.info.lang || detectLang());
  setTitle();
}

function boot() {
  return api('GET', '/api/info', undefined, {quiet: 1, timeout: 6000}).then(function (r) {
    if (!r.ok) { if (S.scr !== 'offline') go('offline'); return; }
    setInfo(r.data);
    route();
  });
}

// Where the page starts, from /api/info:
//
//   mode    via      start
//   setup   hotspot  welcome, or connecting/joined when a join is running or done
//   setup   home     protect (no password decided yet), login, then the setup
//                    screen last reached, name by default
//   normal  hotspot  create or login, then joined when the bridge is on the
//                    home network, else Wi-Fi to join it again
//   normal  home     create password, login, or the settings page in the hash
// Without a password (declined), the home network counts as signed in and
// the hotspot doesn't: its visitor creates one.
function route() {
  var i = S.info;
  if (i.mode === 'setup' && i.via === 'hotspot') {
    wsStart();
    syncBridge();
    wifiRoute('welcome');
    return;
  }
  if (i.mode === 'setup') syncBridge();
  if (adm() !== 'set' && !i.logged_in) { wsStop(); go(i.mode === 'setup' ? 'protect' : 'create'); return; }
  if (!i.logged_in) { wsStop(); go('login'); return; }
  wsStart();
  syncBridge();
  if (i.mode === 'setup') {
    var s = /^(name|choose|discover|pair|done)$/.test(i.setup_screen) ? i.setup_screen : 'name';
    if ((s === 'pair' || s === 'done') && !i.platform) s = 'choose';
    if (s === 'choose' && onePlat()) s = 'discover';
    go(s);
    lkResume();
  } else if (i.via === 'hotspot') wifiRoute('wifi');
  else hashRoute();
}
// On the hotspot: follow a join that is running or done, else start at
// first.
function wifiRoute(first) {
  api('GET', '/api/wifi/status').then(function (r) {
    var w = r.ok ? r.data || {} : {};
    S.wifi = w;
    if (w.phase === 'joined' && w.ip) { S.ssid = w.ssid || ''; go('joined'); }
    else if (w.phase === 'joining' || w.phase === 'dhcp') { S.ssid = w.ssid || ''; S.secure = true; go('connecting', 1); }
    else go(first);
  });
}

// Once the API is open to this page: give the bridge the browser's clock
// and time zone (for log times before SNTP), and store a language picked
// on the login screen, where saving it wasn't allowed yet. Both are open
// during setup, so the password screens already use them.
function syncBridge() {
  if (!S.timeSent) {
    S.timeSent = true;
    sendTime();
  }
  if (S.picked && S.picked !== S.info.lang) {
    S.info.lang = S.picked;
    api('PUT', '/api/lang', {lang: S.picked}, {quiet: 1});
  }
}

// The clock, the UTC offset and, for a bridge whose time zone is automatic,
// this browser's zone and its rule.
function sendTime() {
  var b = {tz_offset_min: -new Date().getTimezoneOffset(), now: Math.floor(Date.now() / 1000)}, z = tzHere();
  try { if (z) { b.tz_rule = tzRule(z); b.tz_name = z; } } catch (e) { /* no zone data */ }
  return api('PUT', '/api/time', b, {quiet: 1});
}

function hashRoute() {
  var p = location.hash.replace(/^#\/?/, '').split('/');
  S.chg = false;
  var s = SET[p[0]] ? p[0] : 'status';
  var arg = p[1] ? decodeURIComponent(p[1]) : null;
  if (s === 'unit' && !arg) s = 'status';
  // From the bridge's other address, to go on adding it to a home screen.
  var hs = s === 'status' && arg === 'add';
  if (hs) { arg = null; history.replaceState(history.state, '', '#status'); }
  go(s, arg);
  if (hs && hsKind()) A.hs();
  if (navAt) S.focusId = navAt;
  navAt = '';
  lkResume();
  usAuto();
}
// The page nav() was called on, until the browser has moved to the next,
// and the group to show there, by its id.
var navFrom = '', navAt = '';
function nav(h) {
  if (location.hash === h) { hashRoute(); return; }
  navFrom = location.hash || '#status';
  location.hash = h;
}
// Back to a page: through the browser's own history when that page came
// right before, so that the browser's Back doesn't lead into the one just
// left. Else it takes this one's place.
function up(h) {
  var st = history.state;
  if (location.hash === h) hashRoute();
  else if (st && st.from === h) history.back();
  else location.replace(h);
}
window.addEventListener('hashchange', function () {
  if (navFrom) history.replaceState({from: navFrom}, '');
  navFrom = '';
  if (S.info.mode === 'normal' && S.info.logged_in && !S.wait && S.scr !== 'erased') hashRoute();
});

// ---- Actions shared by every screen ----------------------------------------

A.back = function () {
  // Set Password opens from Status or Name & Network, and the hash
  // still names the page it came from.
  var b = S.chg && S.scr === 'wifi' ? '#net' : S.scr === 'setpw' && location.hash ? location.hash : BACK[S.scr];
  if (b === 'choose' && onePlat()) b = 'name';
  if (!b) return;
  var st = history.state;
  // One device's page can lead to another's: back to the first.
  if (S.scr === 'unit' && st && /^#unit\//.test(st.from)) history.back();
  else if (b.charAt(0) === '#') up(b);
  else if (b === 'pw' && !S.secure) go('wifi');
  else go(b);
};
A.nav = function (h) { nav(h); };
A.close = function () { S.sheet = null; };
A.eye = function (id) { S.show[id] = !S.show[id]; };
A.menu = function () {
  S.menu = !S.menu;
  if (S.menu) S.focusId = 'lm-' + S.lang;
};
A.menuClose = function () { S.menu = false; };
// A manual choice is saved on the bridge for every visitor. Before login
// after setup the bridge refuses it; the page still switches.
A.lang = function (code) {
  S.menu = false;
  S.picked = code;
  applyLang(code);
  S.focusId = 'langbtn';
  api('PUT', '/api/lang', {lang: code}, {quiet: 1}).then(function (r) { if (r.ok) S.info.lang = code; });
};

// Generic text input: the value lives in S.v[id]. data-flt="d13" keeps
// up to 13 digits, "pfx" keeps the characters of an MQTT topic level (and
// notes in S.dropped that it took some out).
I.v = function (v, el) {
  var f = el.getAttribute('data-flt'), x = v;
  if (f && f.charAt(0) === 'd') x = v.replace(/\D/g, '').slice(0, +f.slice(1) || 99);
  else if (f === 'pfx') { x = v.replace(/[^A-Za-z0-9_-]/g, ''); S.dropped = x !== v; }
  if (x !== v) el.value = x;
  S.v[el.id] = x;
  S.err = S.mqErr = S.hnErr = S.ipErr = null;
  if (S.sheet) S.sheet.err = null;
};

// ---- Wiring ----------------------------------------------------------------

function start() {
  app = document.getElementById('app');
  S.v = {};
  S.show = {};
  S.sel = {};
  S.disc = {candidates: []};
  S.nets = [];
  S.wifi = {};
  S.units = [];
  S.logs = [];
  S.logHold = [];
  applyLang(detectLang());

  var down = null;
  document.addEventListener('click', function (e) {
    var el = e.target.closest ? e.target.closest('[data-a]') : null, from = down;
    down = null;
    if (!el || el.disabled || el.getAttribute('aria-disabled') === 'true') return;
    var a = el.getAttribute('data-a');
    if (a === 'stay' || !A[a]) return;
    // A press that began in the sheet, such as selecting text, ends there.
    if (el.className === 'scrim' && from && from !== el) return;
    if (el.tagName === 'A') e.preventDefault();
    tapped(el);
    A[a](el.getAttribute('data-v'), el);
    R();
  });
  document.addEventListener('input', function (e) {
    var el = e.target, k = el.getAttribute && el.getAttribute('data-i');
    // Drawn at once, not on the next frame: Enter right after typing (or
    // autofill) must find the submit button already enabled.
    if (k && I[k]) { I[k](el.value, el); draw(); }
  });
  document.addEventListener('submit', function (e) {
    var f = e.target, a = f.getAttribute('data-f'), b = f.querySelector('[type=submit]');
    e.preventDefault();
    if (a && A[a] && !(b && b.disabled)) { A[a](null, f); R(); }
  });
  // A press or slide across a track (data-sl) picks the step under the
  // pointer: drawn while it moves, sent once on release as A[data-sl](i).
  // pan-y on the track lets a vertical swipe scroll instead (pointercancel).
  var slide = null;
  function slideAt(e) {
    var r = slide.getBoundingClientRect(), n = slide.children.length;
    S.drag = Math.max(0, Math.min(n - 1, Math.floor((e.clientX - r.left) / r.width * n)));
    R();
  }
  document.addEventListener('pointerdown', function (e) {
    down = e.target;
    var el = e.target.closest ? e.target.closest('[data-sl]') : null;
    if (!el || e.button || el.getAttribute('aria-disabled') === 'true') return;
    slide = el;
    try { el.setPointerCapture(e.pointerId); } catch (x) { /* not every browser */ }
    slideAt(e);
  });
  document.addEventListener('pointermove', function (e) { if (slide) slideAt(e); });
  document.addEventListener('pointerup', function () {
    if (!slide) return;
    var a = slide.getAttribute('data-sl'), i = S.drag;
    slide = null;
    S.drag = null;
    S.slid = Date.now();
    A[a](i);
    R();
  });
  document.addEventListener('pointercancel', function () { slide = null; S.drag = null; R(); });
  document.addEventListener('keydown', function (e) {
    if (e.key !== 'Escape' && e.key !== 'Esc') return;
    if (S.menu) { S.menu = false; S.focusId = 'langbtn'; R(); } else if (S.sheet) { S.sheet = null; R(); }
  });
  document.getElementById('f-bin').addEventListener('change', function () {
    var f = this.files && this.files[0];
    this.value = '';
    if (f) fwUpload(f);
  });
  document.getElementById('f-bak').addEventListener('change', function () {
    var f = this.files && this.files[0];
    this.value = '';
    if (f) restoreCheck(f);
  });

  document.addEventListener('visibilitychange', onVisible);
  if (document.hidden) onVisible(); // opened in the background

  R();
  boot();
  setInterval(tick, 1000);
}
start();
