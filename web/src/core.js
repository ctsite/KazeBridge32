// SPDX-License-Identifier: GPL-3.0-or-later
//
// Core of the bridge's web UI: strings, the HTTP API, the state-to-DOM
// renderer and live updates. The build wraps all files in one function
// scope and, before this file, defines from i18n/: LANG_DEFAULT, LANGS (each
// language's label, name, html tag, the language of Han-only text and its
// folder on the project site, in menu order), DETECT ([prefix, code] rules, longest first), TEXT_SCRIPTS
// ([characters, language] for user text) and I18N (one string table per
// language). No language is named in the code.

// ---- State -------------------------------------------------------------

// The whole UI state. Views read it; actions change it and call R().
var S = {
  scr: 'boot', arg: null, info: {}, lang: LANG_DEFAULT, now: Date.now(),
  sheet: null, menu: false, toast: '', toastUntil: 0, wait: null,
  wsUp: false, busy: {}, copied: '', copiedUntil: 0
};

// Screen registry, filled by the screen files.
var V = {};      // view: () => HTML string
var ENTER = {};  // called when a screen opens, with its argument
var POLL = {};   // [ms with live updates, ms without, fn returning a promise]
var EV = {};     // WebSocket event handlers by type
var A = {};      // click and submit actions by name
var I = {};      // input handlers by name

// ---- Strings -----------------------------------------------------------

var BASE = I18N[LANG_DEFAULT], L = BASE;

// Translated string with {name} placeholders filled in. Unknown keys fall
// back to the default language, then to the key itself.
function t(k, v) {
  var s = L[k];
  if (s == null) s = BASE[k];
  if (s == null) return k;
  if (!v || typeof s !== 'string') return s;
  return s.replace(/\{(\w+)\}/g, function (m, n) { return v[n] == null ? m : v[n]; });
}
// Count strings: k0 for none when the default table has it, else the form
// for the language's plural category (CLDR, through Intl.PluralRules), by
// suffix: k1 one, kN other, kZero, kTwo, kFew, kMany. A form the table
// lacks falls back to kN. Which forms a language has is data
// (i18n/languages.json "plural").
var PLURAL_SUFFIX = {zero: 'Zero', one: '1', two: 'Two', few: 'Few', many: 'Many', other: 'N'}, PR = null;
function tn(k, n, v) {
  v = v || {};
  v.n = n;
  var c = PR ? PR.select(n) : n === 1 ? 'one' : 'other';
  var key = n === 0 && (k + '0') in BASE ? k + '0' : k + PLURAL_SUFFIX[c];
  if (!(key in L)) key = k + 'N';
  return t(key, v);
}
// Text for a code the bridge reports (a mode, a restart reason, an MQTT
// state): key p + code. A code this page doesn't know, from a newer
// bridge, shows as itself rather than as a key.
function te(p, code, v) { var k = p + code; return k in BASE ? t(k, v) : String(code == null ? '' : code); }
// Escaped variants for building HTML.
function T(k, v) { return esc(t(k, v)); }
function Tn(k, n, v) { return esc(tn(k, n, v)); }

function esc(s) {
  return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) { return '&#' + c.charCodeAt(0) + ';'; });
}

// The browser's first language, by the registry's prefix rules.
function detectLang() {
  var a = navigator.languages && navigator.languages.length ? navigator.languages : [navigator.language || ''];
  var tag = String(a[0] || '').toLowerCase();
  for (var i = 0; i < DETECT.length; i++) if (tag.indexOf(DETECT[i][0]) === 0) return DETECT[i][1];
  return LANG_DEFAULT;
}

// A stored code this page doesn't know (written by a newer version, kept
// across a downgrade) is left alone: the page follows the browser instead.
function applyLang(code) {
  if (!LANGS[code] || !I18N[code]) code = detectLang();
  S.lang = code;
  L = I18N[code];
  document.documentElement.lang = LANGS[code].html;
  try { PR = new Intl.PluralRules(LANGS[code].html); } catch (e) { PR = null; }
}

// The language of a user-supplied text such as an SSID, when its script
// gives it away, so the browser picks matching glyphs. Han characters alone
// don't say which language: they take the UI language's choice.
var SCRIPTS = TEXT_SCRIPTS.map(function (r) { return [new RegExp('[' + r[0] + ']'), r[1]]; });
function textLang(s) {
  s = String(s || '');
  for (var i = 0; i < SCRIPTS.length; i++) if (SCRIPTS[i][0].test(s)) return SCRIPTS[i][1] || LANGS[S.lang].han;
  return '';
}
function langAttr(s) { var l = textLang(s); return l ? ' lang="' + l + '"' : ''; }

// ---- Formatting --------------------------------------------------------

// Display only: one decimal at most, in the language's number format.
function num(x) {
  if (x == null) return '';
  x = Math.round(x * 10) / 10;
  try { return x.toLocaleString(LANGS[S.lang].html, {maximumFractionDigits: 1, useGrouping: false}); } catch (e) { return String(x); }
}
function deg(x) { return num(x) + '°'; }
function kb(b) { return b == null ? '—' : t('u.kb', {n: Math.round(b / 1024)}); }
// A part of the memory, and how much of all of it that is.
function kbOf(b, all) { return b == null || !all ? kb(b) : t('memV', {v: kb(b), p: Math.floor(b * 100 / all)}); }
function mb(b) { return b == null ? '—' : t('u.mb', {n: num(b / 1048576)}); }
function dur(s) {
  s = Math.max(0, Math.floor(s || 0));
  var d = Math.floor(s / 86400), h = Math.floor(s / 3600) % 24, m = Math.floor(s / 60) % 60;
  return d ? t('uptD', {d: d, h: h, m: m}) : h ? t('uptH', {h: h, m: m}) : t('uptM', {m: m});
}
// "12 s", "4 min", "2 h", used by the ago strings.
function ago(k, s) {
  s = Math.max(0, Math.floor(s));
  return s < 60 ? t(k + 'S', {n: s}) : s < 3600 ? t(k + 'M', {n: Math.floor(s / 60)}) : t(k + 'H', {n: Math.floor(s / 3600)});
}
function when(at) {
  if (!at) return t('notSynced');
  try { return new Date(at * 1000).toLocaleString(LANGS[S.lang].html); } catch (e) { return new Date(at * 1000).toString(); }
}
// Seconds since rx (ms) added to a value received then.
function since(rx) { return (S.now - (rx || S.now)) / 1000; }
function rssiText(r, lvl) { return r == null ? '—' : t('rssiV', {v: r, l: t('lvl.' + (lvl || 'weak'))}); }
function platText(p, n) {
  if (!p || p === 'off') return t(p ? 'pn.off' : 'platNone');
  return tn(p === 'matter' ? 'platMt' : 'platHk', n || 0);
}
function bridgeName() { return 'KazeBridge32 ' + (S.info.bridge_id || ''); }
// The browser tab tells several bridges apart: by the name somebody gave,
// or by the ID while the bridge has the name it came with. A bridge named
// after the product doesn't say it twice. On a phone's home screen there is
// room for one of the two: the name somebody gave.
function setTitle() {
  var p = 'KazeBridge32', id = S.info.bridge_id || '', h = String(S.info.hostname || '').replace(/\.local$/, ''), l = h.toLowerCase();
  var own = h && l !== (p + '-' + id).toLowerCase();
  [].forEach.call(document.querySelectorAll('.hsn'), function (m) { m.content = own ? h : p; });
  if (!own) h = id;
  document.title = p + (h && l !== p.toLowerCase() ? ' - ' + h : '');
}

// ---- HTTP API ----------------------------------------------------------

var LOGIN_SCREENS = {login: 1, create: 1, protect: 1};

// Calls the bridge and always resolves, with {ok, status, data, error}.
// status 0 means no answer, or none in full within the time; the request
// is then given up, so a command can't arrive long after the page said it
// failed. A 401 opens the login screen unless o.quiet.
function api(method, path, body, o) {
  o = o || {};
  var init = {method: method, headers: {}, credentials: 'same-origin', cache: 'no-store'};
  if (method !== 'GET') init.headers['X-KazeBridge'] = '1';
  if (body !== undefined) {
    if (typeof Blob !== 'undefined' && body instanceof Blob) {
      init.body = body;
      init.headers['Content-Type'] = o.type || 'application/octet-stream';
    } else {
      init.body = JSON.stringify(body);
      init.headers['Content-Type'] = 'application/json';
    }
  }
  var ac = window.AbortController ? new AbortController() : null;
  if (ac) init.signal = ac.signal;
  return timed(fetch(path, init).then(function (r) {
    var ct = r.headers.get('Content-Type') || '';
    var read = o.blob && r.ok ? r.blob() : /json/.test(ct) ? r.json() : r.text();
    return read.then(null, function () { return null; }).then(function (d) {
      var res = {ok: r.ok, status: r.status, data: d, headers: r.headers,
        error: r.ok ? null : (d && d.error) || 'http_' + r.status};
      if (r.status === 401 && !o.quiet) needLogin();
      return res;
    });
  }), o.timeout || 15000, ac).then(null, function () {
    return {ok: false, status: 0, data: null, error: 'network'};
  });
}

function timed(p, ms, ac) {
  return new Promise(function (res, rej) {
    var tm = setTimeout(function () { rej(new Error('timeout')); if (ac) ac.abort(); }, ms);
    p.then(function (v) { clearTimeout(tm); res(v); }, function (e) { clearTimeout(tm); rej(e); });
  });
}

function enc(id) { return encodeURIComponent(id); }

// Session ended or never started: ask for the password. A restart in
// progress keeps its own screen; the login comes when the bridge is back.
// Setup needs a session too once it is on the home network.
function needLogin() {
  if (S.wait || S.info.mode !== 'normal' && S.info.via !== 'home') return;
  S.info.logged_in = false;
  wsStop();
  if (!LOGIN_SCREENS[S.scr]) go(adm() === 'set' ? 'login' : S.info.mode === 'setup' ? 'protect' : 'create');
}

// Shows an error code as a short message at the bottom.
function toast(msg) {
  S.toast = msg;
  S.toastUntil = Date.now() + 4000;
  R();
}
// A platform that doesn't show units of this kind, so they stay off the
// home app (platform_kinds in GET /api/info; null there means every kind).
// p defaults to the platform chosen.
function platHides(kind, p) {
  var i = S.info || {}, ks;
  p = p || i.platform;
  ks = p && i.platform_kinds ? i.platform_kinds[p] : null;
  return !!ks && ks.indexOf(kind) < 0;
}
function hideNote(p) {
  return '<div class="alert w"><span class="warn">' + ic('bang', 22) + '</span><span class="tx">' +
    T('hideNote', {platform: t('pn.' + (p || S.info.platform))}) + '</span></div>';
}

function errText(r) {
  if (!r.status) return t('e.network');
  return ('e.' + r.error) in BASE ? t('e.' + r.error, {n: r.data && r.data.retry_s}) : t('e.generic', {code: r.error});
}
// A 401 has already opened the login screen, which says enough.
function fail(r) { if (r.status !== 401) toast(errText(r)); }

// ---- Rendering ---------------------------------------------------------

var app, raf = 0, lastScr = '', lastSheet = null, lastHead = '', opener = null, offEl = null;

// What was tapped to open a sheet gets the focus back when it closes. Kept
// as it is written, since the button may be drawn anew meanwhile.
function tapped(el) {
  if (!S.sheet) opener = {a: el.getAttribute('data-a'), v: el.getAttribute('data-v')};
}
function openerNow() {
  var o = opener, all = o ? app.querySelectorAll('.main [data-a="' + o.a + '"]') : [], i;
  for (i = 0; i < all.length; i++) if (all[i].getAttribute('data-v') === o.v && !all[i].disabled) return all[i];
  return app.querySelector('.main h1');
}

function R() {
  if (!raf) raf = (window.requestAnimationFrame || setTimeout)(draw);
}

function draw() {
  raf = 0;
  var d = document.createElement('div');
  d.innerHTML = view();
  var i, ts = d.querySelectorAll('h1, #sh-t'), over = d.querySelector('.scrim'), had = document.activeElement;
  for (i = 0; i < ts.length; i++) ts[i].setAttribute('tabindex', '-1');
  // Behind a sheet nothing can be reached, by Tab either.
  for (i = 0; over && i < d.children.length; i++) {
    if (d.children[i] !== over && d.children[i].className !== 'toast') d.children[i].setAttribute('inert', '');
  }
  var held = !!(had && had.closest && had.closest('.sheet'));
  morph(app, d);
  // A button that waits for its answer can't hold the focus: it gets it back.
  if (had && had.disabled && app.contains(had)) offEl = had;
  else if (offEl && !offEl.disabled) {
    if (document.activeElement === document.body && app.contains(offEl)) offEl.focus({preventScroll: true});
    offEl = null;
  }
  // A sheet's step is told by its title.
  var title = document.getElementById('sh-t'), says = title ? title.textContent : '';
  var here = S.scr === 'unit' ? 'unit/' + S.arg : S.scr; // one device's page can lead to another's
  if (here !== lastScr) {
    // Move focus to the new screen's title, except on the first screen; to
    // the sheet's, when one opened with it.
    var h = title || app.querySelector('.main h1');
    if (h && (title || lastScr && lastScr !== 'boot' && lastScr !== 'offline')) h.focus();
    lastScr = here;
    window.scrollTo(0, 0);
  } else if (title && !S.focusId && (S.sheet !== lastSheet || says !== lastHead)) {
    // Once, when it opens or goes on to its next step: a draw comes every second.
    title.focus();
  } else if (title && held && !document.contains(had)) {
    // The button that had the focus is gone.
    title.focus({preventScroll: true});
  } else if (!title && lastHead && !S.focusId) {
    var back = openerNow();
    if (back) back.focus({preventScroll: true});
  }
  lastSheet = S.sheet;
  lastHead = says;
  if (S.focusId) {
    var f = document.getElementById(S.focusId);
    S.focusId = null;
    if (f) f.focus();
    // A group a link led to comes up to the top.
    if (f && f.className === 'hd') f.scrollIntoView();
    // Text to copy by hand comes selected.
    if (f && f.readOnly) f.select();
  }
  document.body.style.overflow = S.sheet || S.wait ? 'hidden' : '';
}

// Patches the live DOM to match a freshly rendered tree, so focused inputs,
// their caret and scroll positions survive every re-render. Nodes whose
// tag, id or data-k differ are replaced.
function morph(a, b) {
  var bc = Array.prototype.slice.call(b.childNodes), i;
  for (i = 0; i < bc.length; i++) {
    var n = bc[i], o = a.childNodes[i];
    if (!o) { a.appendChild(n); continue; }
    if (o.nodeType !== n.nodeType || o.nodeName !== n.nodeName ||
        (n.nodeType === 1 && (o.id !== n.id || o.getAttribute('data-k') !== n.getAttribute('data-k')))) {
      a.replaceChild(n, o);
      continue;
    }
    if (n.nodeType !== 1) {
      if (o.nodeValue !== n.nodeValue) o.nodeValue = n.nodeValue;
      continue;
    }
    var j, at = o.attributes, was = o.getAttribute('value');
    for (j = at.length - 1; j >= 0; j--) if (!n.hasAttribute(at[j].name)) o.removeAttribute(at[j].name);
    at = n.attributes;
    for (j = 0; j < at.length; j++) if (o.getAttribute(at[j].name) !== at[j].value) o.setAttribute(at[j].name, at[j].value);
    if (o.nodeName === 'INPUT') {
      // Only a value changed by the page is pushed into the field, so
      // whatever the browser filled in itself stays.
      var val = n.getAttribute('value') || '';
      if (val !== (was || '') && o.value !== val) o.value = val;
    } else if (o.nodeName !== 'TEXTAREA') {
      morph(o, n);
    }
  }
  while (a.childNodes.length > bc.length) a.removeChild(a.lastChild);
}

// Opens a screen. Setup screens and the login screens live in state only;
// settings screens are also in the URL hash (see nav()).
function go(scr, arg) {
  S.scr = scr;
  S.arg = arg == null ? null : arg;
  S.sheet = null;
  S.menu = false;
  S.lastPoll = Date.now();
  if (ENTER[scr]) ENTER[scr](S.arg);
  R();
}

// ---- Copying -----------------------------------------------------------

// The page is served over plain http, where navigator.clipboard doesn't
// exist. Copy through a selected textarea, synchronously inside the click;
// if the browser refuses, show the text in a sheet to copy by hand.
function copyText(text, key) {
  var ta = document.createElement('textarea'), had = document.activeElement;
  ta.value = text;
  ta.setAttribute('readonly', '');
  ta.style.cssText = 'position:fixed;top:0;left:0;opacity:0;font-size:16px';
  document.body.appendChild(ta);
  ta.select();
  try { ta.setSelectionRange(0, text.length); } catch (e) { /* not every browser */ }
  var ok = false;
  try { ok = document.execCommand('copy'); } catch (e) { ok = false; }
  document.body.removeChild(ta);
  // The button keeps the focus the text took from it.
  if (had && had.focus) had.focus({preventScroll: true});
  if (ok) {
    S.copied = key;
    S.copiedUntil = Date.now() + 1800;
  } else {
    S.sheet = {k: 'text', text: text};
    S.focusId = 'cptext';
  }
  R();
  return ok;
}
function copyLabel(key, label) { return S.copied === key ? T('copied') : label; }

// Saves a Blob as a file through a temporary link.
function saveBlob(blob, name) {
  var url = URL.createObjectURL(blob);
  var a = document.createElement('a');
  a.href = url;
  a.download = name;
  document.body.appendChild(a);
  a.click();
  document.body.removeChild(a);
  setTimeout(function () { URL.revokeObjectURL(url); }, 10000);
}

// ---- Live updates ------------------------------------------------------

// The bridge sends something every ten seconds. wsAt: when it last did;
// wsUpAt: when the connection opened; S.wsLost: when it was lost.
var ws = null, wsTry = 0, wsTimer = 0, wsOff = true, wsAt = 0, wsUpAt = 0, WS_SILENT = 70000;

function wsStart() {
  wsOff = false;
  if (ws || !window.WebSocket) return;
  try {
    ws = new WebSocket((location.protocol === 'https:' ? 'wss://' : 'ws://') + location.host + '/api/ws');
  } catch (e) { ws = null; wsRetry(); return; }
  ws.onopen = function () { wsAt = wsUpAt = Date.now(); S.wsUp = true; S.wsLost = 0; R(); };
  ws.onmessage = function (e) {
    var m;
    wsAt = Date.now();
    try { m = JSON.parse(e.data); } catch (x) { return; }
    if (m && EV[m.type]) { EV[m.type](m); R(); }
  };
  ws.onclose = function () {
    ws = null;
    if (S.wsUp) {
      // The bridge keeps a few live pages and drops the oldest for a new one:
      // pages dropped at once must not take turns every second.
      if (Date.now() - wsUpAt > 60000) wsTry = 0;
      S.wsUp = false;
      S.wsLost = Date.now();
      R();
    }
    wsRetry();
  };
}
function wsRetry() {
  clearTimeout(wsTimer);
  if (!wsOff) wsTimer = setTimeout(wsStart, Math.min(15000, 1000 * Math.pow(2, wsTry++)));
}
function wsStop() {
  wsOff = true;
  clearTimeout(wsTimer);
  if (ws) { ws.onclose = null; try { ws.close(); } catch (e) { /* closed */ } ws = null; }
  S.wsUp = false;
  S.wsLost = wsTry = 0;
}

// A page nobody looks at costs the bridge a connection, and work for every
// event. A minute after it goes to the background (time enough to fetch a
// code from another app) its live updates and polls rest, and they go on as
// soon as it shows again. Waiting for a restart and an installation don't
// rest: the page reloads itself after them. One small request every ten
// minutes keeps the session, which the bridge ends after thirty without any.
var AWAY_MS = 60000, away = 0, awayTimer = 0;
function onVisible() {
  if (document.hidden) {
    // Told more than once, the minute still counts from the first time.
    if (!away && !awayTimer) awayTimer = setTimeout(rest, AWAY_MS);
    return;
  }
  clearTimeout(awayTimer);
  awayTimer = 0;
  if (!away) return;
  var live = away === 2;
  away = 0;
  S.lastPoll = 0;
  if (live) wsStart();
  tick();
}
function rest() {
  awayTimer = 0;
  if (away) return;
  if (S.wait || fwBusy()) { awayTimer = setTimeout(rest, AWAY_MS); return; }
  away = wsOff ? 1 : 2;
  wsStop();
}

POLL.away = [600000, 600000, function () { return api('GET', '/api/info', undefined, {quiet: 1}); }];

// Once a second: relative times tick, and the open screen polls its GET
// endpoints at its own pace, slower while the WebSocket is up.
function tick() {
  S.now = Date.now();
  if (S.toast && S.now > S.toastUntil) S.toast = '';
  if (S.copied && S.now > S.copiedUntil) S.copied = '';
  // A connection can die without a word, as when the phone slept. Not
  // sooner: a sign-in to a brand holds the bridge's server for up to 45 s.
  if (S.wsUp && S.now - wsAt > WS_SILENT) { wsStop(); wsStart(); S.lastPoll = 0; }
  var p = S.wait ? POLL.wait : away ? POLL.away : POLL[S.scr];
  if (p && !S.polling) {
    var every = S.wsUp ? p[0] : p[1];
    if (typeof every === 'function') every = every();
    // Live updates alone don't keep the session.
    if (!every && S.info.logged_in) { p = POLL.away; every = p[0]; }
    if (every && S.now - (S.lastPoll || 0) >= every) {
      S.lastPoll = S.now;
      S.polling = true;
      var done = function () { S.polling = false; R(); };
      p[2]().then(done, done);
    }
  }
  R();
}

// ---- Restarts ----------------------------------------------------------

// Waits for the bridge to restart and come back, then starts over from
// /api/info (which needs no session). then: the hash to open afterwards.
// With url, the bridge moves to that address: the page opens there once
// it answers.
function waitRestart(msg, then, url) {
  wsStop();
  S.sheet = null;
  S.wait = {msg: msg, then: then || '', from: Date.now(), down: false, url: url};
  R();
}
// Whether the bridge answers at base (http://host), from any origin. A Mac
// asks for the IPv6 address of a .local name too, which the bridge doesn't
// have, and waits five seconds for it before it uses the other.
function reach(base) {
  return timed(fetch(base + '/api/reach', {mode: 'cors', cache: 'no-store', credentials: 'omit'}), /\.local$/.test(base) ? 9000 : 1800)
    .then(function (r) { return r.json(); }).then(null, function () { return null; });
}
POLL.wait = [2000, 2000, function () {
  var w = S.wait;
  if (w.url) return reach(w.url).then(function (d) { if (d) location.href = w.url + '/' + w.then; });
  return api('GET', '/api/info', undefined, {quiet: 1, timeout: 3000}).then(function (r) {
    if (!S.wait) return;
    if (!r.ok) { w.down = true; return; }
    // Back once it went away and answers again, or after 25 s in case the
    // restart was quicker than one poll.
    if (w.down || Date.now() - w.from > 25000) {
      S.wait = null;
      if (w.then) location.hash = w.then;
      boot();
    }
  });
}];
