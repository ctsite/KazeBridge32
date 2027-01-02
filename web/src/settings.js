// SPDX-License-Identifier: GPL-3.0-or-later
//
// Settings pages (docs/settings-page.md): admin password, Status, unit
// detail, Settings with Name & Network, Bridge information and Firmware
// under it, Logs and MQTT.

// ---- admin password ------------------------------------------------------------

// The admin password: created first on the home network during setup
// (protect), after a button hold cleared it (create), or later from Status
// or Name & Network on a bridge that went without one (setpw). Going
// without one is offered only from the home network, before anything was
// decided; Name & Network can remove a password later.
V.create = V.protect = V.setpw = function () {
  return '<div class="hero">' + ic('lock', 34) + '</div><h1>' + T('createTitle') + '</h1><p class="lead">' + T('createLead') + '</p>' +
    '<form class="col" data-f="create">' + userField() + pwField('apw', t('adminPw'), 'new-password') + errLine(S.err) +
    btn(t('createBtn'), null, {type: 'submit', cls: 'm16', off: (S.v.apw || '').length < 8 || S.busy.login}) +
    (adm() === 'unset' && S.info.via === 'home' ? btn(t('skip'), 'skip', {cls: 'b3'}) : '') +
    '<p class="note">' + T('resetNote') + '</p></form>';
};
A.skip = function () { ask(t('noPwTitle'), t('noPwLead'), t('noPwBtn'), 'decline', true); };
A.decline = function () {
  S.busy.ask = true;
  api('POST', '/api/admin/decline', undefined, {quiet: 1}).then(function (r) {
    S.busy.ask = false;
    if (r.ok) { S.sheet = null; boot(); } else fail(r);
    R();
  });
};
A.setPw = function () { S.v.apw = ''; go('setpw'); };
V.login = function () {
  var wait = S.retryAt && S.retryAt > S.now ? Math.ceil((S.retryAt - S.now) / 1000) : 0;
  return '<div class="hero">' + ic('lock', 34) + '</div><h1>' + T('loginTitle') + '</h1><p class="lead">' + T('loginLead', {name: bridgeName()}) + '</p>' +
    '<form class="col" data-f="login">' + userField() + pwField('apw', t('adminPw'), 'current-password', ' ') +
    // What it means is said once it is on, before signing in.
    (S.info.mode === 'normal' && S.info.via === 'home' ? card('<div class="f"><label for="stay">' + T('stay') + '</label>' + sw(S.v.stay, 'stayOn', null, null, 'stay') + '</div>') +
      '<div role="status">' + (S.v.stay ? '<p class="note">' + T('stayNote') + '</p>' : '') + '</div>' : '') +
    // The seconds count down for the eye; they are read out once.
    (wait ? '<p class="fe" aria-hidden="true">' + T('e.too_many_attempts', {n: wait}) + '</p><p class="vh" role="alert">' + T('e.too_many_attempts', {n: S.retryS}) + '</p>' : errLine(S.err)) +
    btn(t('loginBtn'), null, {type: 'submit', cls: 'm16', off: !(S.v.apw || '').length || S.busy.login || wait}) +
    '<p class="note">' + T('resetNote') + '</p></form>';
};
// Lets password managers file the password under this bridge.
function userField() {
  return '<input type="text" name="username" autocomplete="username" value="' + esc(S.info.hostname || bridgeName()) + '" hidden>';
}
A.create = function () { signIn('/api/admin/password'); };
A.login = function () { signIn('/api/login', S.v.stay); };
A.stayOn = function () { S.v.stay = !S.v.stay; };
function signIn(path, stay) {
  S.busy.login = true;
  S.err = null;
  var b = {password: S.v.apw || ''};
  if (stay) b.stay = true;
  api('POST', path, b, {quiet: 1}).then(function (r) {
    S.busy.login = false;
    if (r.ok) {
      if (stay && !(r.data || {}).stay) toast(t('stayFail'));
      S.v.apw = '';
      S.v.stay = false;
      S.info.admin_set = true;
      S.info.logged_in = true;
      // Most sessions end with a restart, after which the log numbers start over.
      S.logsLoaded = false;
      // /api/info says more to a signed-in page (account names).
      boot();
    } else if (r.error === 'password_set') go('login');
    else if (r.error === 'too_many_attempts') S.retryAt = Date.now() + (S.retryS = r.data && r.data.retry_s || 60) * 1000;
    else S.err = errText(r);
    R();
  });
}
A.logout = function () { api('POST', '/api/logout', undefined, {quiet: 1}).then(signedOut); };
function signedOut() {
  S.info.logged_in = false;
  wsStop();
  go('login');
}
// For a phone that is lost: every device, this one too.
A.outAsk = function () { ask(t('outTitle'), t('outLead'), t('outBtn'), 'outAll'); };
A.outAll = function () {
  S.busy.ask = true;
  api('POST', '/api/logout', {all: true}, {quiet: 1}).then(function (r) {
    S.busy.ask = false;
    if (r.ok) { S.sheet = null; signedOut(); } else fail(r);
    R();
  });
};

// ---- Status ----------------------------------------------------------------

function loadStatus() {
  return api('GET', '/api/status').then(function (r) {
    if (!r.ok) return;
    var now = Date.now();
    S.bridge = r.data.bridge || {};
    S.bridge.rx = now;
    S.units = r.data.units || [];
    S.units.forEach(function (u) { u.rx = now; });
  });
}
// The bridge's units by name, as people read them, whatever language they
// are named in. The bridge lists them as it finds their documents, which a
// restart can change; equal names go by unit ID, which never changes.
function unitList() {
  var cmp = function (a, b) { return a < b ? -1 : a > b ? 1 : 0; }, byName = cmp;
  try { byName = new Intl.Collator(LANGS[S.lang].html, {numeric: true}).compare; } catch (e) { byName = cmp; }
  return (S.units || []).slice().sort(function (a, b) { return byName(a.name || '', b.name || '') || cmp(a.id, b.id); });
}
ENTER.status = function () { loadStatus().then(R); };
POLL.status = [30000, 4000, loadStatus];

// The log lives in RAM, so after a restart its numbers start over.
EV.hello = function (m) {
  foundUpdate(m.update);
  if (!S.logsLoaded) return;
  if (m.seq < S.logSeq) S.logsLoaded = false;
  if (!S.logsLoaded || m.seq > S.logSeq) loadLogs();
};
EV.unit = function (m) {
  var u = m.unit, l = S.units || [], i;
  if (!u) return;
  u.rx = Date.now();
  for (i = 0; i < l.length && l[i].id !== u.id; i++);
  if (i < l.length) l[i] = u; else l.push(u);
  if (S.ud && S.ud.id === u.id) {
    for (var k in u) S.ud[k] = u[k];
    if (S.scr === 'unit') S.lastPoll = 0;
  }
  settle(u);
  if (S.pollId === u.id) S.pollId = null;
};
EV.units = function () { loadStatus().then(R); };
EV.bridge = function (m) {
  var b = S.bridge, bi = S.bi;
  if (b) { b.heap_free = m.heap_free; b.heap_min = m.heap_min; b.rssi = m.rssi; b.uptime_s = m.uptime_s; b.rx = Date.now(); }
  if (bi && bi.memory) {
    bi.memory.heap_free = m.heap_free;
    bi.memory.heap_min = m.heap_min;
    bi.running.uptime_s = m.uptime_s;
    bi.network.rssi = m.rssi;
    bi.rx = Date.now();
  }
};
EV.mqtt = function (m) {
  if (S.bridge) S.bridge.mqtt = m.state;
  if (S.mq) { S.mq.state = m.state; S.mq.error = m.error; }
  if (m.state !== 'connecting') S.mqSaving = false;
};

function health(u) { return u.supported === false ? 'unknown' : u.health || 'unknown'; }
function unsupWord(u) { return t(u.reason === 'needs_full' ? 'unsupHere' : 'unsupported'); }
function stateWord(u) { return u.supported === false ? unsupWord(u) : t('h.' + health(u)); }
function unitNote(u) {
  var h = health(u), s = stateWord(u);
  if (u.supported === false) return t(u.reason === 'needs_full' ? 'needsFull' : 'unsupNote');
  // "no reply for 4 min" already says it isn't responding.
  if (h === 'offline') return u.silent_s != null ? ago('silent', u.silent_s + since(u.rx)) : s;
  if (h === 'unknown' || u.updated_s == null) return s;
  return s + ' · ' + ago('upd', u.updated_s + since(u.rx)) + (u.errors_today ? ' · ' + tn('errs', u.errors_today) : '');
}
// The third line of a row on Status: when the unit last answered and
// today's errors, each in its place, so they read down the list. The one
// that is wrong is coloured, and says why.
function facts(u) {
  var h = health(u), off = h === 'offline', f;
  if (u.supported === false) f = '<span>' + esc(unitNote(u)) + '</span>';
  else {
    f = '<span' + (off ? ' class="bad"' : '') + '>' + esc(off || h === 'unknown' || u.updated_s == null ? unitNote(u) : ago('upd', u.updated_s + since(u.rx))) + '</span>' +
      (u.errors_today ? '<span' + (off ? '' : ' class="warn"') + '>' + Tn('errs', u.errors_today) + '</span>' : '');
  }
  return '<span class="facts">' + f + '</span>';
}
function join(a) { return a.filter(function (x) { return x; }).join(t('factSep')); }
// The mode of a climate unit, as the texts name it. Some units' cool mode
// only moves air (Dyson's Hot+Cool): "air", which has no target. A
// bathroom heater dries the room and draws its air out.
function modeKey(u, m) { return m === 'cool' && u.cool_air ? 'air' : u.bath && m === 'dry' ? 'room' : u.bath && m === 'fan' ? 'vent' : m; }
// What a unit is doing: "Cooling to 26°", "Off", the other kinds' mode.
function doing(u, s) {
  var k = u.kind;
  if (s.power === false) return t('actOff');
  if (k === 'dehumidifier') return s.target_humidity != null ? t('dryTo', {n: num(s.target_humidity)}) : modeText(s.mode_name) || t('actOn');
  if (k === 'air_purifier') return modeText(s.mode_name) || t('actOn');
  if (k === 'ventilator' || k === 'fan') return join([modeText(s.mode_name) || t('actOn'), s.fan != null ? fanText(s.fan) : '']);
  var m = modeKey(u, s.mode), sp = s.setpoint;
  if (!m) return t('actOff');
  return sp != null && (m === 'cool' || m === 'heat' || m === 'auto') ? te('to.', m, {t: num(sp)}) : te('doing.', m);
}
// Its readings. The list rows leave out the outdoor temperature, and a
// climate unit's humidity unless it is drying. noAir: the air readings
// have a row of their own (airRow).
function readings(k, s, all, noAir) {
  return join([s.room != null ? t('roomV', {t: num(s.room)}) : '', all && s.outdoor != null ? t('outV', {t: num(s.outdoor)}) : '',
    s.humidity != null && (all || k !== 'climate' || s.mode === 'dry') ? t('humV', {n: num(s.humidity)}) : '',
    s.pm25 != null && !noAir ? t('pmV', {n: num(s.pm25)}) : '', s.tank_full ? t('tankFull') : '']);
}
// Units that measure more of the air than PM2.5 (Dyson): each reading a
// figure over its name, in a row of their own.
function airList(c) {
  return ['pm25', 'pm10', 'voc', 'no2', 'hcho'].filter(function (x) { return c[x]; });
}
function airRow(s, c) {
  var h = '<div class="cs"><div class="cap">' + T('airHd') + '</div><div class="aq">';
  airList(c).forEach(function (x) {
    var v = s[x] == null ? null : x === 'hcho' ? Math.round(s[x] * 1000) : s[x];
    h += '<span><b>' + (v == null ? '—' : esc(num(v))) + '</b><span>' + esc(te('aqL.', x)) + '</span></span>';
  });
  return h + '</div></div>';
}
// What the unit uses: its power now, and the energy today and this
// month when it keeps them.
function enRow(s, c) {
  var h = '<div class="cs"><div class="cap">' + T('enHd') + '</div><div class="aq">', kwh = function (x) { return x == null ? null : num(x / 1000); };
  [c.power_meter && ['now', s.power_w == null ? null : num(Math.round(s.power_w))], c.energy && ['today', kwh(s.energy_today_wh)],
    c.energy && ['month', kwh(s.energy_month_wh)]].forEach(function (x) {
    if (x) h += '<span><b>' + (x[1] == null ? '—' : esc(x[1])) + '</b><span>' + esc(te('enL.', x[0])) + '</span></span>';
  });
  return h + '</div></div>';
}
// "Cooling to 26°, Room 27.5°" and the other kinds' equivalents.
function activity(u) {
  var s = u.state;
  return s ? join([doing(u, s), readings(u.kind, s)]) : t('noState');
}

// Whether a unit runs, as it reports: its mark is lit then, in warm
// colours while it heats.
function lit(u) {
  var s = u.state;
  if (!s || u.supported === false || u.health === 'offline' || s.power === false) return '';
  return ' on' + ((!u.kind || u.kind === 'climate') && (s.mode === 'heat' || s.activity === 'heating') ? ' warm' : '');
}
function unitRow(u) {
  return '<button type="button" class="r" data-a="nav" data-v="#unit/' + esc(enc(u.id)) + '"><span class="tile ut' + lit(u) + '">' + kindIcon(u.kind, 24, u.integration || String(u.id).split(':')[0]) + '</span><span class="tx">' +
    '<span class="nm"><span class="t1 el"' + langAttr(u.name) + '>' + esc(u.name) + '</span><span class="pr">' + esc(u.product || u.protocol || u.brand || '') + cloudMark(u.cloud) + '</span></span>' +
    '<span class="t2">' + esc(u.supported === false ? unsupWord(u) : activity(u)) + '</span>' + facts(u) + '</span>' + CHEV + '</button>';
}

V.status = function () {
  var b = S.bridge, us = unitList();
  var allAc = us.length ? us.every(function (u) { return (!u.kind || u.kind === 'climate') && !u.product; }) : !multi(), none = b && !us.length;
  // Without a device yet, the way to add one is the list's own button.
  var h = '<div class="hdr"><h1 class="big">' + T('statusTitle') + '</h1>' +
    (none ? '' : '<button type="button" class="pill pri" data-a="nav" data-v="#add" aria-label="' + T('addDevices') + '">' + ic('plus', 16) + T('addShort') + '</button>') + '</div>' +
    (adm() === 'set' ? '' : '<div class="alert w wr"><span class="warn">' + ic('lock', 22) + '</span><span class="tx">' + T('noPwAlert') +
      '</span><button type="button" class="pill" data-a="setPw">' + T('setPw') + '</button></div>') +
    accountAlerts() + usCard() + '<div class="hd hl"><span>' + T(allAc ? 'unitsHd' : 'unitsHdAny') + '</span><span class="live"><span class="dot' + (S.wsUp ? ' on' : '') + '"></span>' +
    T(S.wsUp ? 'live' : 'notLive') + '</span></div>';
  if (!b) return h + card(skel(t('loading'), 3), 't0');
  h += (none ? card('<div class="hero">' + kindIcon(allAc ? 'climate' : 'fan', 40) + '</div><h2>' + T('noUnits') + '</h2><p class="lead">' + T('noUnitsLead') + '</p>' +
    btn(t('addDevices'), 'nav', {v: '#add'}), 't0 empty') : card(us.map(unitRow).join(''), 't0')) + accountLink();
  // How the bridge does, to read: what can be changed is on Settings.
  return h + hd(t('bridgeHd')) + card(row(t('bk.plat'), platText(b.platform, b.controllers)) + row(t('bk.mqtt'), te('mq.', b.mqtt || 'off')) +
    row(t('bk.rssi'), rssiText(b.rssi, lvlOf(b.rssi))) + row(t('bk.heap'), t('heapV', {v: kb(b.heap_free), p: Math.floor(b.heap_free * 100 / b.heap_total), m: kb(b.heap_min)})) +
    row(t('bk.up'), dur(b.uptime_s + since(b.rx))), 't0');
};

// ---- Settings ----------------------------------------------------------------

// The number of controllers and the units a switch of platform concerns,
// and the name and network, which the pages under it change.
ENTER.settings = function () { refreshInfo(); ENTER.status(); };
POLL.settings = POLL.status;
// What is set once: rows that lead to a page or ask first, never a form.
// The groups of a fixed length come first, so the accounts, however many,
// push nothing down but the backup and what restarts or erases the bridge.
V.settings = function () {
  var i = S.info, p = i.platform, b = S.bridge, pw = adm() === 'set';
  var h = '<h1 class="big">' + T('tab.settings') + '</h1>' + hd(t('bridgeHd')) +
    card(navRow('fw', t('fwTitle'), '#fw', i.update ? t('fwNew', {v: i.update}) : '', 'ok', i.version) +
      navRow('wifi', t('netTitle'), '#net', pw ? join([i.hostname, i.wifi_ssid]) : t('noPwRow'), pw ? '' : 'warn') + navRow('info', t('infoLink'), '#info'), 't0');
  if (p) {
    var ps = i.platforms || [], off = platOff();
    h += hd(t('homeHd')) + card((off ? row(t('bk.plat'), t('pn.off')) :
      navRow(p === 'matter' ? 'matter' : 'home', t('pairCode'), '#pairing', b ? platText(p, b.controllers) : t('pn.' + p))) +
      ps.filter(function (x) { return x !== p; }).map(function (x) { return link(t(off ? 'platOnBtn' : 'switchTo', {to: t('pn.' + x)}), 'platAsk', x); }).join('') +
      (off ? '' : link(t('platOffBtn', {from: t('pn.' + p)}), 'platAsk', 'off')), 't0') + (off ? '<p class="note">' + T('platOffNote') + '</p>' : '');
  }
  h += accountRows() + hd(t('bkHd')) + card(link(t('bkBtn'), 'bkAsk') + link(t('rsrBtn'), 'rsrPick'), 't0') + '<p class="note">' + T('bkNote') + '</p>';
  if (S.rsrBad) h += '<div class="alert" role="alert"><span class="bad">' + ic('bang', 22) + '</span><span>' + T('rsrBad') + '</span></div>';
  return h + card(link(t('rstBtn'), 'restartAsk') + (pw ? link(t('signOut'), 'logout') : '')) + card(link(t('erBtn'), 'erAsk', null, 'bd'));
};

// From one platform to the other, off, or on again.
A.platAsk = function (to) {
  var from = S.info.platform, v = {to: t('pn.' + to), from: t('pn.' + from), app: t('pa.' + from), name: bridgeName()};
  var q = to === 'off' ? ['platOffTitle', 'platOffLead', 'platOffGo'] : platOff() ? ['platOnTitle', 'platOnLead', 'platOnGo'] : ['switchTitle', 'switchLead', 'switchBtn'];
  // Devices the platform has no place for say so before the switch.
  var hid = unitList().filter(function (u) { return u.supported !== false && platHides(u.kind, to); });
  var mqtt = to === 'off' && S.bridge && (S.bridge.mqtt || 'off') !== 'off';
  ask(t(q[0], v), t(q[1], v) + (hid.length ? ' ' + t('switchHidden', {to: v.to, names: hid.map(function (u) { return u.name; }).join(t('listSep'))}) : '') +
    (mqtt ? ' ' + t('platOffMqtt') : ''), t(q[2]), 'platGo');
  S.sheet.to = to;
};
A.platGo = function () {
  var to = S.sheet.to;
  S.busy.ask = true;
  api('PUT', '/api/platform', {platform: to}).then(function (r) {
    S.busy.ask = false;
    if (!r.ok) fail(r);
    else if (to === 'off') waitRestart(t('waitRestart'), '#settings');
    else waitRestart(t('waitPlat', {to: t('pn.' + to)}), '#pairing');
    R();
  });
};

// ---- unit detail ---------------------------------------------------------------

function loadUnit(id) {
  return api('GET', '/api/units/' + enc(id)).then(function (r) {
    if (S.scr !== 'unit' || S.arg !== id) return; // another screen by now
    if (r.ok) { S.ud = r.data; S.ud.rx = Date.now(); settle(S.ud); R(); }
    else if (r.status === 404) { up('#status'); return; }
    // Only for Copy, so not with every poll.
    if (S.udbg && Date.now() - S.udbgAt < 60000) return;
    return api('GET', '/api/units/' + enc(id) + '/debug').then(function (d) {
      if (d.ok && S.arg === id) { S.udbg = String(d.data); S.udbgAt = Date.now(); }
    });
  });
}
ENTER.unit = function (id) {
  S.ud = null;
  S.udbg = '';
  loadUnit(id).then(R);
};
POLL.unit = [15000, 4000, function () { return loadUnit(S.arg); }];

function fanText(f) { return f == null ? '—' : /^\d+$/.test(f) ? t('fanLvl', {n: f}) : te('fan.', f); }

// ---- unit controls ---------------------------------------------------------------

// A change waits in S.pend[id].v until the unit reports it, and shows as
// sending until then: the page is also how people find which unit is
// which, so it must not claim what the unit hasn't confirmed. b holds what
// the unit reported, or was last asked for, when the change was made. A change still unconfirmed
// after CMD_WAIT (a slow request plus one queued ahead of it) is dropped
// with a note.
var CMD_WAIT = 20000;
S.pend = {};

function pend(id) { var p = S.pend[id]; return p && Object.keys(p.v).length ? p : null; }
// The state as it will be once the waiting changes are made.
function shown(u) {
  var s = u.state, p = S.pend[u.id], o = {}, k;
  if (!s) return null;
  for (k in s) o[k] = s[k];
  if (p) for (k in p.v) o[k] = k === 'features' ? merge(s.features, p.v[k]) : p.v[k];
  return o;
}
// Features change one at a time: the waiting ones over what the unit said.
function merge(a, b) {
  var o = {}, k;
  for (k in a || {}) o[k] = a[k];
  for (k in b || {}) o[k] = b[k];
  return o;
}
function featsIn(have, want) {
  for (var k in want) if (!have || have[k] !== want[k]) return false;
  return true;
}
// Called with every fresh state: what the unit reports is no longer
// waiting. A setpoint may come back rounded to a whole degree, so one that
// moved off its old value to within half a degree counts too.
function settle(u) {
  var p = pend(u.id), s = u.state, k, x;
  if (!p || !s) return;
  for (k in p.v) {
    if (p.q[k]) continue; // not sent yet: this answers an earlier change
    x = s[k];
    if (x === p.v[k] || k === 'setpoint' && x != null && x !== p.b[k] && Math.abs(x - p.v[k]) <= 0.5 ||
      k === 'features' && featsIn(x, p.v[k])) delete p.v[k];
  }
  if (pend(u.id)) return;
  clearTimeout(p.tm);
  delete S.pend[u.id];
  if (p.sent) S.cf = {id: u.id, until: Date.now() + 3000};
}
function expire(id) {
  var p = pend(id);
  delete S.pend[id];
  if (p && S.scr === 'unit' && S.arg === id) toast(t('noAck'));
  R();
}
// Sends a change at once, or once the taps stop (later), so a fast run of
// taps is one request. A request carries every change not sent yet. The
// bridge itself waits for the last target before it tells the unit
// (kb_change_due), so this wait is short: a page closed right after a tap
// has sent it.
function change(ch, later) {
  var id = S.ud.id, p = S.pend[id] || (S.pend[id] = {v: {}, b: {}, q: {}}), k;
  for (k in ch) {
    p.b[k] = k in p.v && k !== 'features' ? p.v[k] : S.ud.state[k];
    p.v[k] = k === 'features' ? merge(p.v[k], ch[k]) : ch[k];
    p.q[k] = 1;
  }
  S.cf = null;
  clearTimeout(p.tm);
  p.tm = setTimeout(function () { expire(id); }, CMD_WAIT);
  clearTimeout(p.db);
  if (later) p.db = setTimeout(function () { flush(p, id); }, 300); else flush(p, id);
}
function flush(p, id) {
  var b = {}, n = 0, k;
  for (k in p.q) if (k in p.v) { b[k] = p.v[k]; n++; }
  p.q = {};
  if (n && S.pend[id] === p) send(p, id, b);
}
function send(p, id, body) {
  p.sent = true;
  api('POST', '/api/units/' + enc(id) + '/command', body).then(function (r) {
    // Without live updates, read the unit again soon.
    if (r.ok) return setTimeout(function () { S.lastPoll = 0; }, 1500);
    for (var k in body) if (!p.q[k]) delete p.v[k]; // a newer change still goes out
    if (!Object.keys(p.v).length) { clearTimeout(p.tm); if (S.pend[id] === p) delete S.pend[id]; }
    fail(r);
    R();
  });
}
A.power = function () { change({power: shown(S.ud).power === false}); };
A.mode = function (m) { change(S.ud.kind === 'climate' ? {mode: m} : {mode_name: m}); };
// A fan step: a bar or the Auto chip by click or keys, a bar by a press or
// slide on the track (fanAt, on release). The click that follows a slide
// is the slide itself.
function setFan(f) { if (f && shown(S.ud).fan !== f) change({fan: f}); }
function fanSteps(c) { return (c || []).filter(function (x) { return x !== 'auto'; }); }
// How long a fan mark takes to turn once: less at higher speeds, a middle
// pace on Auto.
function fanDur(list, f) {
  var st = fanSteps(list), i = st.indexOf(f);
  return (i < 0 ? 1.3 : 2.4 - 1.9 * i / Math.max(1, st.length - 1)).toFixed(2) + 's';
}
A.fan = function (f) { if (Date.now() - (S.slid || 0) > 500) setFan(f); };
A.feat = function (f) { var o = {}; o[f] = !(shown(S.ud).features || {})[f]; change({features: o}); };
A.swing = function (x) { var o = {}; o[x] = !shown(S.ud)[x]; change(o); };
A.fanAt = function (i) { setFan(fanSteps(S.ud.caps.fan)[i]); };
A.step = function (d) {
  var c = S.ud.caps || {}, st = c.setpoint_step || 0.5, v = Math.round((shown(S.ud).setpoint + d * st) / st) * st;
  if (c.setpoint_max > c.setpoint_min) v = Math.min(c.setpoint_max, Math.max(c.setpoint_min, v));
  change({setpoint: v}, true);
};

// The control card: what the unit is doing, its readings, power, target
// temperature, mode, fan and swing. Every control the unit has is always drawn,
// disabled while it can't be used, so nothing moves under a finger.
function controls(u) {
  var s = shown(u), c = u.caps || {}, k = u.kind, cl = k === 'climate';
  var live = !!s && u.health !== 'offline', on = live && s.power !== false;
  var cf = S.cf && S.cf.id === u.id && S.cf.until > S.now, sub;
  if (!s) s = {};
  if (!live) sub = u.state ? T('ctlOff') : '';
  else if (pend(u.id)) sub = spin(14) + T('sending');
  else if (cf) sub = ic('tick', 14) + T('confirmed');
  else sub = esc(readings(k, s, 1, airList(c).length > 1));
  // The mark moves while the unit reports it is on, so its starting is
  // also the answer to a tap on power: air flows from an air conditioner,
  // water moves in a dehumidifier's drop, the other kinds' fan turns at
  // their speed, and air ripples from a brand's own mark (Dyson's loop).
  // Warm colours while heating.
  var r = u.state, run = lit(u), spn = kindGlyph(k, u.integration) === 'fan';
  var h = '<div class="cs now"><span class="ct' + (run ? run + (spn ? ' spn' : '') : '') + '"' +
    (run && spn ? ' style="--d:' + fanDur(c.fan, r.fan) + '"' : '') + '>' + kindIcon(k, cl ? 32 : 26, u.integration) + '</span>' +
    '<span class="tx"><span class="t1">' + esc(u.state ? doing(u, s) : t('noState')) + '</span><span class="t2' + (cf ? ' ok' : '') + '" aria-live="' + (cf || pend(u.id) ? 'polite' : 'off') + '">' + sub + '</span></span>' +
    '<button type="button" class="pwr" role="switch" data-a="power" aria-label="' + T('st.power') + '" aria-checked="' + (u.state ? s.power !== false : false) + '"' +
    dis(!live) + '>' + ic('power', 24) + '</button></div>';
  if (cl && c.target !== false) {
    var m = s.mode, sp = m === 'dry' || m === 'fan' || modeKey(u, m) === 'air' ? null : s.setpoint, can = on && sp != null, rg = c.setpoint_max > c.setpoint_min;
    h += '<div class="cs spr' + (can ? '' : ' dim') + '">' + stepBtn(-1, 'minus', 'spDown', !can || rg && sp <= c.setpoint_min) +
      '<span class="spv m-' + esc(m) + '"><b aria-live="polite">' + (sp != null ? deg(sp) : '—') + '</b><span>' + T('spLbl') + '</span></span>' +
      stepBtn(1, 'plus', 'spUp', !can || rg && sp >= c.setpoint_max) + '</div>';
  }
  var modes = (cl ? c.modes : c.mode_names) || [];
  if (u.mode_by != null) h += modeByRow(u, s);
  else if (modes.length > (cl ? 1 : 0)) h += segRow('st.mode', 'mode', modes, cl ? s.mode : s.mode_name, !on, cl ? function (x) { return te('mode.', modeKey(u, x)); } : modeText);
  if (fanSteps(c.fan).length) h += fanRow(c.fan, s.fan, on, cl && run);
  if (c.swing_v || c.swing_h) h += swingRow(c, s, !on, k === 'fan' || k === 'air_purifier');
  if (airList(c).length > 1) h += airRow(s, c);
  if (c.power_meter || c.energy) h += enRow(s, c);
  if ((c.features || []).length) h += featRow(c.features, s.features || {}, !live);
  return card(h, 'ctl');
}
// A zone whose mode another one sets for the whole system: the mode, and
// where to change it, instead of buttons that would do nothing. It leads
// there when that zone is on the bridge.
function modeByRow(u, s) {
  var h = '<span class="tx"><span class="fh"><span class="cap">' + T('st.mode') + '</span><b>' + (s.mode ? esc(te('mode.', modeKey(u, s.mode))) : '—') +
    '</b></span><span class="note">' + (u.mode_by ? T('modeBy', {name: u.mode_by}) : T('modeByApp', {brand: u.brand})) + '</span></span>';
  return u.mode_by_id ? '<button type="button" class="cs go" data-a="nav" data-v="#unit/' + esc(enc(u.mode_by_id)) + '">' + h + CHEV + '</button>' : '<div class="cs">' + h + '</div>';
}
// The swing, one chip per axis the unit has, lit while it swings; a fan's
// or an air purifier's is its oscillation. Like the fan, it waits while
// the unit is off.
function swingRow(c, cur, off, osc) {
  var lb = T(osc ? 'st.osc' : 'st.swing'), h = '<div class="cs"><div class="cap">' + lb + '</div><div class="chips" role="group" aria-label="' + lb + '">';
  ['swing_v', 'swing_h'].forEach(function (x) {
    if (c[x]) h += '<button type="button" class="pill" data-a="swing" data-v="' + x + '" aria-pressed="' + !!cur[x] + '"' + dis(off) + '>' + T('swing.' + x.slice(6)) + '</button>';
  });
  return h + '</div></div>';
}
// The unit's on/off extras (night mode, nanoe), each a chip lit while on.
// They work while the unit is off too: continuous monitoring is for then.
function featRow(list, cur, off) {
  var h = '<div class="cs"><div class="cap">' + T('st.extra') + '</div><div class="chips" role="group" aria-label="' + T('st.extra') + '">';
  list.forEach(function (x) {
    h += '<button type="button" class="pill" data-a="feat" data-v="' + esc(x) + '" aria-pressed="' + !!cur[x] + '"' + dis(off) + '>' + esc(te('feat.', x)) + '</button>';
  });
  return h + '</div></div>';
}

// How the unit appears in the home app: what it is there, then each part
// it can show beside that, with a switch. Matter shows only the outdoor
// temperature, as a sensor of its own, and only once it is turned on.
function presCard(u) {
  var mt = S.info.platform === 'matter', sh = u.show || {}, names = Object.keys(sh), app = t(mt ? 'appMtName' : 'appHk');
  var h = row(t('presAs'), te(mt ? 'mtAs.' : 'hkAs.', u.kind));
  names.forEach(function (x) {
    var on = S.shPend && S.shPend.id === u.id && x in S.shPend.v ? S.shPend.v[x] : sh[x];
    h += '<div class="f"><label for="sh-' + esc(x) + '">' + esc(te('show.', x)) + '</label>' + sw(on, 'show', x, null, 'sh-' + x) + '</div>';
  });
  var max = (S.info.platform_parts_max || {}).matter;
  return hd(t('presHd', {app: app})) + card(h, 't0') +
    '<p class="note">' + T(mt ? (names.length ? 'presMtParts' : 'presMt') : names.length ? 'presLead' : 'presNone', {app: app, n: max || 0}) + '</p>';
}
// Cooling only, for units whose adapter reports heating they don't have:
// Heat and Auto leave the page, the home app and MQTT.
function coolCard(u) {
  var on = S.coolPend && S.coolPend.id === u.id ? S.coolPend.v : u.cool_only;
  return hd(t('coolHd')) + card('<div class="f"><label for="cool-o">' + T('coolOnly') + '</label>' + sw(on, 'cool', '', null, 'cool-o') + '</div>', 't0') +
    '<p class="note">' + T('coolNote') + '</p>';
}
A.cool = function () {
  var u = S.ud, v = !(S.coolPend && S.coolPend.id === u.id ? S.coolPend.v : u.cool_only);
  S.coolPend = {id: u.id, v: v};
  api('PATCH', '/api/units/' + enc(u.id), {cool_only: v}).then(function (r) {
    if (!r.ok) { S.coolPend = null; fail(r); R(); return; }
    loadUnit(u.id).then(function () { S.coolPend = null; R(); });
  });
};
// A part on or off: saved at once; the home app rebuilds the accessory.
A.show = function (x) {
  var u = S.ud, cur = S.shPend && S.shPend.id === u.id && x in S.shPend.v ? S.shPend.v[x] : (u.show || {})[x], b = {};
  b[x] = !cur;
  if (!S.shPend || S.shPend.id !== u.id) S.shPend = {id: u.id, v: {}};
  S.shPend.v[x] = !cur;
  api('PATCH', '/api/units/' + enc(u.id), {show: b}).then(function (r) {
    if (!r.ok) { delete S.shPend.v[x]; fail(r); R(); return; }
    loadUnit(u.id).then(function () { if (S.shPend && S.shPend.id === u.id) delete S.shPend.v[x]; R(); });
  });
};
function stepBtn(d, icon, label, off) {
  return '<button type="button" class="rb" data-a="step" data-v="' + d + '" aria-label="' + T(label) + '"' + dis(off) + '>' + ic(icon, 24) + '</button>';
}
// A row of choices. name gives a choice's label; without it the choices
// are the unit's own mode names, shown as they are.
// A mode a device names itself. Names that many devices share, in English,
// are in the tables (mn.<name>); the others stay as the device says them.
function modeText(x) {
  var k = 'mn.' + String(x || '').toLowerCase().replace(/\W+/g, '_');
  return k in BASE ? t(k) : x;
}
function segRow(label, act, list, cur, off, name) {
  var h = '<div class="cs"><div class="cap">' + T(label) + '</div><div class="seg" role="group" aria-label="' + T(label) + '">';
  list.forEach(function (x) {
    h += '<button type="button" data-a="' + act + '" data-v="' + esc(x) + '" aria-pressed="' + (x === cur) + '"' +
      (name(x) === x ? langAttr(x) : '') + dis(off) + '>' + esc(name(x)) + '</button>';
  });
  return h + '</div></div>';
}
// The fan: one bar per step, rising from Quiet to the fastest level and
// lit up to the current one, with Auto as a chip beside the setting in
// words. A slide shows S.drag until it is let go. On an air conditioner
// the fan mark turns faster with the speed; the other kinds' unit mark
// above does that already.
function fanRow(list, cur, on, turn) {
  var st = fanSteps(list), n = st.length, v = S.drag != null ? st[S.drag] : cur, i = st.indexOf(v), h;
  h = '<div class="cs"><div class="fh"><span class="fi' + (on ? ' on' : '') + (turn ? ' go' : '') + '" style="--d:' + fanDur(list, v) + '">' + ic('fan', 18) + '</span><span class="cap">' +
    T('st.fan') + '</span><b>' + esc(fanText(v)) + '</b>' + (list.indexOf('auto') < 0 ? '' : '<button type="button" class="pill" data-a="fan" data-v="auto" aria-pressed="' +
    (v === 'auto') + '"' + dis(!on) + '>' + T('fan.auto') + '</button>') + '</div><div class="sl" data-sl="fanAt" role="group" aria-label="' +
    T('st.fan') + '"' + (on ? '' : ' aria-disabled="true"') + '>';
  st.forEach(function (x, j) {
    h += '<button type="button" data-a="fan" data-v="' + esc(x) + '" aria-label="' + esc(fanText(x)) + '" aria-pressed="' + (j === i) + '"' + dis(!on) +
      '><i' + (j <= i ? ' class="on"' : '') + ' style="height:' + Math.round(8 + 32 * j / Math.max(1, n - 1)) + 'px"></i></button>';
  });
  return h + '</div></div>';
}

// Full, or reduced and why, with what a reduced bridge controls.
function edRow() {
  var i = S.info, red = i.edition === 'reduced';
  if (!i.edition) return '';
  return row(t('bi.ed'), t(red ? 'ed.' + (i.edition_reason || 'no_psram') : 'ed.full')) +
    (red ? noteRow(t('edNote')) : '');
}

V.unit = function () {
  var u = S.ud;
  if (!u) return wait(t('loading'));
  var h = health(u), bad = h === 'online' ? '' : 'x-' + h, el = since(u.rx);
  var html = '<div class="hdr un"><span class="dot big c-' + h + '"></span><h1' + langAttr(u.name) + '>' + esc(u.name) + '</h1></div>' +
    '<p class="lead sts x-' + h + '">' + esc(u.supported === false ? stateWord(u) : unitNote(u)) + '</p>';
  if (u.cloud) html += '<p class="note">' + ic('cloud', 14) + ' ' + T('cloudNote') + '</p>';
  if (u.supported !== false && platHides(u.kind)) html += hideNote();
  if (u.supported === false) html += '<div class="box">' + T(u.reason === 'needs_full' ? 'needsFullLong' : 'unsupLong') + '</div>';
  else html += controls(u) + '<p class="note">' + T('findHint') + '</p>' + (u.cool_only != null ? coolCard(u) : '') +
    (platHides(u.kind) || !S.info.platform || platOff() ? '' : presCard(u));
  html += hd(t('connHd')) + card((u.product ? row(t('ck.product'), u.product) : '') + (u.model ? row(t('ck.model'), u.model) : '') + row(t('ck.proto'), u.protocol) + row(t('ck.ip'), u.ip) + (u.mac ? macRow(t('ck.mac'), u.mac) : row(t('ck.id'), u.id.slice(u.id.indexOf(':') + 1))) + row(t('ck.afw'), u.firmware) +
    row(t('ck.last'), u.updated_s != null ? ago('agoAt', u.updated_s + el) : t('never')) + row(t('ck.resp'), u.resp_ms != null ? t('u.ms', {n: u.resp_ms}) : null) +
    row(t('ck.errs'), String(u.errors_today || 0), u.errors_today ? bad || 'warn' : '') +
    row(t('ck.lastErr'), u.last_error ? u.last_error + (u.last_error_s != null ? ' (' + ago('agoAt', u.last_error_s + el) + ')' : '') : t('noErr'), u.last_error ? bad || 'warn' : '') +
    urlRow(t('ck.topic'), u.mqtt_topic), 't0');
  var polling = S.pollId === u.id;
  html += '<div class="row2">' + btn(polling ? t('polling') : t('pollNow'), 'poll', {off: polling || u.supported === false, cls: 'sm'}) +
    btn(copyLabel('dbg', T('copyDbg')), 'copyDbg', {cls: 'b2 sm', html: 1}) + '</div>';
  return html + card(link(t('rename'), 'renameAsk') + link(t('remove'), 'removeAsk', null, 'bd'));
};
A.poll = function () {
  var id = S.ud.id;
  S.pollId = id;
  api('POST', '/api/units/' + enc(id) + '/poll').then(function (r) { if (!r.ok) { S.pollId = null; fail(r); } R(); });
  setTimeout(function () { if (S.pollId === id) { S.pollId = null; R(); } }, 10000);
};
A.copyDbg = function () {
  if (S.udbg) return copyText(S.udbg, 'dbg');
  api('GET', '/api/units/' + enc(S.ud.id) + '/debug').then(function (r) {
    if (r.ok) { S.udbg = String(r.data); S.sheet = {k: 'text', text: S.udbg}; } else fail(r);
    R();
  });
};
A.renameAsk = function () {
  S.v.rn = S.ud.name;
  S.sheet = {k: 'rename'};
  S.focusId = 'rn';
};
SHEETS.rename = function (sh) {
  var v = (S.v.rn || '').trim();
  return sheetHead(t('renameTitle'), t('renameLead')) + '<form data-f="rename" class="col"><label class="lbl" for="rn">' + T('nameLabel') + '</label>' +
    inp('rn', {cls: 'in', max: 63}) + errLine(sh.err) + sheetBtns(t('save'), null, {type: 'submit', off: !v || sh.busy}) + '</form>';
};
A.rename = function () {
  var sh = S.sheet, id = S.ud.id;
  sh.busy = true;
  api('PATCH', '/api/units/' + enc(id), {name: (S.v.rn || '').trim()}).then(function (r) {
    sh.busy = false;
    if (r.ok) { S.sheet = null; loadUnit(id).then(R); } else sh.err = errText(r);
    R();
  });
};
A.removeAsk = function () {
  ask(t('removeTitle', {name: S.ud.name}), t('removeLead', {app: te('pa.', S.info.platform || 'homekit')}), t('remove'), 'removeGo', true);
};
A.removeGo = function () {
  S.busy.ask = true;
  api('DELETE', '/api/units/' + enc(S.ud.id)).then(function (r) {
    S.busy.ask = false;
    if (r.ok) { S.sheet = null; up('#status'); toast(t('removed')); } else fail(r);
    R();
  });
};

// ---- Name & Network --------------------------------------------------------------

function loadBi() {
  return api('GET', '/api/bridge').then(function (r) {
    if (!r.ok) return;
    S.bi = r.data;
    S.bi.rx = Date.now();
    R();
    return 1;
  });
}
// The settings, read once when the page opens, so the live updates of the
// Wi-Fi signal never touch what is being typed. The address fields are
// named as in the API.
var IPF = [['ip', 'ck.ip'], ['netmask', 'bi.mask'], ['gateway', 'bi.gw'], ['dns', 'bi.dns']];
function loadNet() {
  return api('GET', '/api/network').then(function (r) {
    var n = S.net = r.ok && r.data, v = S.v, c;
    if (n) {
      c = n.ipv4.mode === 'static' ? n.ipv4 : n.current || {};
      v.hn = n.hostname;
      v.ipm = n.ipv4.mode;
      IPF.forEach(function (f) { v[f[0]] = c[f[0]]; });
    }
    return api('GET', '/api/timezone');
  }).then(function (r) {
    if ((S.tz = r.ok && r.data)) { S.v.tza = S.tz.auto; S.v.tzz = S.tz.name || tzHere(); }
  });
}
ENTER.net = function () {
  S.bi = null;
  S.hnErr = S.ipErr = null;
  loadNet().then(loadBi).then(R);
};
// The settings again only if they failed when the page opened.
POLL.net = [30000, 5000, function () { return S.bi && !S.net ? loadNet() : loadBi(); }];

// Saves a settings card (k: hn, ip or tz), then(data) on success.
function saveCard(k, path, body, then) {
  S.busy[k] = true;
  api('PUT', path, body).then(function (r) {
    S.busy[k] = false;
    S.sheet = null;
    if (r.ok) then(r.data);
    else if (r.error === 'bad_hostname') S.hnErr = 1;
    else if (r.error === 'bad_address') S.ipErr = 1;
    else fail(r);
    R();
  });
}
// A page open at the bridge's old address (in lower case, as browsers give
// it) follows it to url.
function follow(old, url, then) {
  if (old && location.hostname === old) return waitRestart(t('waitMove'), then, url) || 1;
}
function saved(d) { S.net = d; toast(t('mqPwSaved')); }

function utc(o) { var a = Math.abs(o); return 'UTC' + (o < 0 ? '−' : '+') + two(a / 60 | 0) + ':' + two(a % 60); }
// Time zones to pick from, the saved one and this browser's first, each
// with its UTC offset now: built once, as the page redraws every second.
function zones() {
  if (!S.zl) {
    var l = [S.v.tzz, tzHere()], ms = Date.now();
    try { l = l.concat(Intl.supportedValuesOf('timeZone')); } catch (e) { /* only this browser's own */ }
    S.zl = l.filter(function (z, i) { return z && l.indexOf(z) === i; }).map(function (z) {
      var o = '';
      try { o = utc(tzOff(z, ms)) + ' '; } catch (e) { /* a zone this browser doesn't know */ }
      return '<option value="' + esc(z) + '">' + o + esc(z.replace(/_/g, ' ')) + '</option>';
    }).join('');
  }
  return S.zl.replace('"' + esc(S.v.tzz) + '"', '$& selected');
}
// A card's heading, its rows and the buttons right under it.
function setCard(title, rows, btns) { return hd(title) + rows + '<div class="row2">' + btns + '</div>'; }
// What is set about the bridge itself.
V.net = function () {
  var h = head(t('netTitle'));
  if (!S.bi) return h + card(skel(t('loading'), 4), 't0');
  var n = S.net, z = S.tz, v = S.v, st = v.ipm === 'static', bad = S.ipErr, w = S.bi.network || {};
  if (n) {
    h += setCard(t('nameLabel'), hostField(), btn(t('hostDef'), 'hnDef', {cls: 'b2 sm', off: v.hn === n.default_hostname}) +
      btn(t('save'), 'hnSave', {cls: 'sm', off: !hostOk(v.hn) || v.hn === n.hostname || S.busy.hn}));
    h += setCard(t('ck.ip'), card('<div role="radiogroup" aria-label="' + T('ck.ip') + '">' + ['dhcp', 'static'].map(function (m, i) {
      return '<button type="button" class="r" role="radio" aria-checked="' + (v.ipm === m) + '" data-a="ipm" data-v="' + m + '"><span class="tx">' +
        T(i ? 'ipStatic' : 'ipDhcp') + '</span><span class="ring"></span></button>';
    }).join('') + '</div>' + (st ? '<div class="grp"></div>' + IPF.map(function (f) {
      return mqField(f[0], t(f[1]), {mode: 'decimal', max: 15, bad: bad === f[0], ph: f[0] === 'dns' ? v.gateway : ''});
    }).join('') : ''), 't0') + (bad ? errLine(t('ipBad')) : ''), btn(t('save'), 'ipSave', {cls: 'sm', off: S.busy.ip || !st && n.ipv4.mode === 'dhcp'}));
  }
  h += hd(t('sumWifi')) + card(row(w.ssid, rssiText(w.rssi, lvlOf(w.rssi))) + link(t('chgNet'), 'chgNet'), 't0');
  var pw = adm() === 'set';
  h += hd(t('pwHd')) + card(row(t('adminPw'), t(pw ? 'onV' : 'offV')) + (S.info.stay ? row(t('stayRow'), S.info.stay) + link(t('outAll'), 'outAsk') : '') + (pw ? link(t('pwRm'), 'pwRmAsk', null, 'bd') : link(t('setPw'), 'setPw')), 't0');
  if (z) {
    h += setCard(t('tzHd'), card('<div class="f"><label for="tza">' + T('tzAuto') + '<span class="t2">' + esc((z.name ? z.name.replace(/_/g, ' ') + ' · ' : '') +
      utc(z.offset_min || 0)) + '</span></label>' + sw(v.tza, 'tzA', null, null, 'tza') + '</div>' + (v.tza ? '' : '<div class="f"><label class="vh" for="tzz">' +
      T('tzHd') + '</label><select id="tzz" data-i="v">' + zones() + '</select></div>'), 't0'),
      btn(t('save'), 'tzSave', {cls: 'sm', off: S.busy.tz || (v.tza ? z.auto : !z.auto && v.tzz === z.name)}));
  }
  return h;
};
A.hnDef = function () { S.v.hn = S.net.default_hostname; };
A.hnSave = function () { saveHost(S.v.hn, '#net', saved); };
A.ipm = function (m) { S.v.ipm = m; S.ipErr = null; };
// The static address field that is wrong, if any: dotted IPv4 addresses, a
// contiguous mask, an address that is neither the subnet's network nor its
// broadcast address, a gateway on the subnet, and nothing on the setup
// hotspot's 192.168.4.0/24.
function ip4(x) {
  var m = /^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/.exec(x || ''), n = 0;
  for (var i = 1; m && i < 5; i++) { if (m[i] > 255) return null; n = n * 256 + +m[i]; }
  return m ? n : null;
}
function ipCheck() {
  var v = S.v, a = ip4(v.ip), m = ip4(v.netmask), g = ip4(v.gateway), inv = ~m >>> 0, host = (a & inv) >>> 0;
  return a == null ? 'ip' : !m || (inv + 1) & inv ? 'netmask' : !host || host === inv || !(((a ^ 0xC0A80400) & m & 0xFFFFFF00) >>> 0) ? 'ip' :
    g == null || ((g ^ a) & m) >>> 0 ? 'gateway' : v.dns && ip4(v.dns) == null ? 'dns' : '';
}
A.ipSave = function () {
  var ip = S.v.ip;
  if (S.v.ipm !== 'static') A.ipGo();
  else if (!(S.ipErr = ipCheck())) ask(t('ck.ip'), t('ipAsk', {ip: ip}), t('save'), 'ipGo');
};
// The bridge answers, then changes its address a second later.
A.ipGo = function () {
  var v = S.v, b = {mode: v.ipm}, old = (S.net.current || {}).ip;
  if (b.mode === 'static') IPF.forEach(function (f) { b[f[0]] = v[f[0]] || ''; });
  saveCard('ip', '/api/network', {ipv4: b}, function (d) {
    if (!follow(old, 'http://' + (b.ip || S.info.hostname), '#net')) saved(d);
  });
};
A.chgNet = function () { S.chg = true; go('wifi'); };
// Removing the admin password asks for it once more; the bridge then goes
// without one, as when it was skipped in setup.
A.pwRmAsk = function () { S.v.rmpw = ''; S.show.rmpw = false; S.sheet = {k: 'pwRm'}; S.focusId = 'rmpw'; };
SHEETS.pwRm = function (sh) {
  return sheetHead(t('pwRmTitle'), t('noPwLead')) + '<form data-f="pwRm" class="col">' + userField() + '<label class="lbl" for="rmpw">' + T('adminPw') + '</label>' +
    inp('rmpw', {cls: 'in', pw: 1, ac: 'current-password', bad: !!sh.err}) + errLine(sh.err) +
    sheetBtns(t('remove'), null, {type: 'submit', cls: 'bred', off: !S.v.rmpw || sh.busy}) + '</form>';
};
A.pwRm = function () {
  var sh = S.sheet;
  sh.busy = true;
  sh.err = null;
  api('DELETE', '/api/admin/password', {password: S.v.rmpw || ''}, {quiet: 1}).then(function (r) {
    sh.busy = false;
    if (r.ok) { S.sheet = null; S.v.rmpw = ''; toast(t('pwRmDone')); boot(); } else if (r.status === 401) needLogin();
    else if (S.sheet === sh) sh.err = errText(r);
    R();
  });
};
A.tzA = function () { S.v.tza = !S.v.tza; };
// Automatic takes this browser's zone at once.
A.tzSave = function () {
  var z = S.v.tzz, b = {auto: S.v.tza};
  if (!b.auto) { b.name = z; b.rule = tzRule(z); }
  saveCard('tz', '/api/timezone', b, function () {
    toast(t('mqPwSaved'));
    (b.auto ? sendTime() : Promise.resolve()).then(function () { return api('GET', '/api/timezone'); }).then(function (r) { if (r.ok) S.tz = r.data; R(); });
  });
};

// ---- Bridge information ----------------------------------------------------------

function loadInfo() {
  return loadBi().then(function (ok) {
    return ok && api('GET', '/api/bridge/debug').then(function (d) { if (d.ok) S.bdbg = String(d.data); });
  });
}
ENTER.info = function () {
  S.bi = null;
  S.bdbg = '';
  loadInfo().then(R);
};
POLL.info = [30000, 5000, loadInfo];

// What the bridge is and how it does. Of the settings only the usage
// statistics' switch is here, after everything there is to read.
V.info = function () {
  var b = S.bi, h = head(t('infoTitle'));
  if (!b) return h + card(skel(t('loading'), 4), 't0');
  var f = b.firmware || {}, ru = b.running || {}, hw = b.hardware || {}, me = b.memory || {}, n = b.network || {}, sv = b.services || {}, mq = sv.mqtt || {};
  var grp = function (title, rows) { return hd(title) + card(rows, 't0'); };
  h += grp(t('ig.fw'), row(t('bi.ver'), t('fwRun', {v: f.version, s: f.slot})) + row(t('bi.built'), f.built) + row('ESP-IDF', f.idf) +
    row('esp-matter', f.matter) + row('esp-homekit-sdk', f.homekit) +
    row(t('bi.img'), f.image_size && f.slot_size ? t('imgV', {a: kb(f.image_size), b: kb(f.slot_size), p: Math.round(f.image_size * 100 / f.slot_size)}) : null) + siteLink());
  h += grp(t('ig.run'), row(t('bk.up'), dur(ru.uptime_s + since(b.rx))) + row(t('bi.started'), ru.clock_synced === false ? t('notSynced') : when(ru.started_at)) +
    row(t('bi.reason'), te('rr.', ru.restart_reason || 'unknown')) + row(t('bi.boots'), ru.boot_count) +
    (ru.brownouts ? row(t('bi.bo'), ru.brownout_at ? t('boLast', {n: tn('boCount', ru.brownouts), t: when(ru.brownout_at)}) : tn('boCount', ru.brownouts), 'warn') : '') +
    row(t('bi.clock'), t(ru.clock_synced ? 'synced' : 'unsynced')));
  // Low voltage restarts the bridge and can corrupt its memory, so the
  // crashes it causes look like the firmware's: say what to check.
  if (ru.brownouts) h += '<div class="alert w"><span class="warn">' + ic('bang', 22) + '</span><span class="tx">' + T('boTip') + '</span></div>';
  h += grp(t('ig.hw'), row(t('bi.chip'), t('chipV', {chip: hw.chip, rev: hw.revision, cores: hw.cores, mhz: hw.mhz})) + row(t('bi.flash'), mb(hw.flash)) +
    row('PSRAM', hw.psram ? mb(hw.psram) : t('none')) + edRow() + (hw.mac ? macRow(t('bi.mac'), hw.mac, t('macV', {mac: hw.mac, id: hw.bridge_id})) : row(t('bi.mac'), null)));
  h += grp(t('ig.mem'), row(t('bi.heap'), kbOf(me.heap_free, me.heap_total)) + row(t('bi.low'), kbOf(me.heap_min, me.heap_total)) + row(t('bi.big'), kb(me.heap_largest)) +
    (me.psram_free != null ? row(t('bi.psram'), kbOf(me.psram_free, hw.psram)) : ''));
  h += grp(t('ig.net'), row(t('sumWifi'), n.ssid) + row(t('bk.rssi'), rssiText(n.rssi, lvlOf(n.rssi))) + row(t('bi.chan'), n.channel) + row('BSSID', n.bssid) +
    row(t('bi.host'), n.hostname) + row(t('ck.ip'), n.ip) + row(t('bi.mask'), n.netmask) + row(t('bi.gw'), n.gateway) + row(t('bi.dns'), n.dns) +
    row(t('sumHotspot'), t(n.hotspot ? 'onV' : 'offV')));
  var ints = (sv.integrations || []).map(function (g) { return row(g.brand, tn('nUnits', g.units || 0)); }).join('');
  h += grp(t('ig.svc'), row(t('bk.plat'), platText(sv.platform, sv.controllers)) + row(t('tab.mqtt'), te('mq.', mq.state || 'off')) +
    (mq.broker ? row(t('bi.broker'), mq.broker) + row('TLS', t(mq.tls ? 'onV' : 'offV')) + row(t('bi.client'), mq.client_id) : '') + ints);
  return h + usSettings() + '<div class="ac">' + btn(copyLabel('info', T('copyInfo')), 'copyInfo', {cls: 'b2 sm', html: 1}) + '</div>';
};
A.copyInfo = function () {
  if (S.bdbg) return copyText(S.bdbg, 'info');
  api('GET', '/api/bridge/debug').then(function (r) {
    if (r.ok) { S.bdbg = String(r.data); S.sheet = {k: 'text', text: S.bdbg}; } else fail(r);
    R();
  });
};
A.restartAsk = function () { ask(t('restartTitle'), t('restartLead'), t('restart'), 'restartGo'); };
A.restartGo = function () {
  S.busy.ask = true;
  api('POST', '/api/restart').then(function (r) {
    S.busy.ask = false;
    // From setup's pair, setup continues where it was.
    if (r.ok) waitRestart(t('waitRestart'), S.scr === 'pair' ? '' : S.scr === 'pairing' ? '#pairing' : '#settings'); else fail(r);
    R();
  });
};

// ---- Time zones --------------------------------------------------------------

// The bridge gets a zone as a POSIX TZ rule, made here from the browser's
// own zone data, so it needs no table of zones (docs/http-api.md#time-zone).
// Zone z's UTC offset at time ms, in minutes east. The calendar and digits
// are pinned, so the phone's language can't change the numbers.
function tzOff(z, ms) {
  var p = {}, n = 'numeric';
  new Intl.DateTimeFormat(undefined, {timeZone: z, hourCycle: 'h23', calendar: 'gregory', numberingSystem: 'latn',
    year: n, month: n, day: n, hour: n, minute: n}).formatToParts(ms).forEach(function (x) { p[x.type] = +x.value; });
  return Math.round((Date.UTC(p.year, p.month - 1, p.day, p.hour % 24, p.minute) - Math.floor(ms / 6e4) * 6e4) / 6e4);
}
function two(n) { return (n < 10 ? '0' : '') + n; }
// <+01>, <-0330>; and the POSIX offset, west positive: -1, 3:30.
function tzAbbr(o) { var a = Math.abs(o); return '<' + (o < 0 ? '-' : '+') + two(a / 60 | 0) + (a % 60 ? two(a % 60) : '') + '>'; }
function tzP(o) { var a = Math.abs(o); return (o > 0 ? '-' : '') + (a / 60 | 0) + (a % 60 ? ':' + two(a % 60) : ''); }
// A change at time t, as Mm.w.d/time on the wall clock just before it
// (offset o). Week 5 is the month's last; /2 is the default time.
function tzM(t, o) {
  var d = new Date(t + o * 6e4), dd = d.getUTCDate(), m = d.getUTCMonth(), h = d.getUTCHours() * 60 + d.getUTCMinutes();
  return 'M' + (m + 1) + '.' + (dd + 7 > new Date(Date.UTC(d.getUTCFullYear(), m + 1, 0)).getUTCDate() ? 5 : Math.ceil(dd / 7)) + '.' +
    d.getUTCDay() + (h === 120 ? '' : '/' + (h / 60 | 0) + (h % 60 ? ':' + two(h % 60) : ''));
}
// The rule for zone z: this year's offsets, sampled weekly, each change
// found to the minute. A year without exactly two changes keeps the
// current offset all year.
function tzRule(z) {
  var y = new Date().getFullYear(), t = Date.UTC(y, 0, 1), e = Date.UTC(y + 1, 0, 1), o = tzOff(z, t), ch = [], n, u, lo, hi, mid;
  for (; t < e; t = u) {
    u = Math.min(t + 6048e5, e);
    if ((n = tzOff(z, u)) === o) continue;
    for (lo = t, hi = u; hi - lo > 6e4;) {
      mid = lo + Math.floor((hi - lo) / 12e4) * 6e4;
      if (tzOff(z, mid) === o) lo = mid; else hi = mid;
    }
    ch.push([hi, o, n]);
    o = n;
  }
  if (ch.length !== 2) return tzAbbr(o = tzOff(z, Date.now())) + tzP(o);
  // Daylight saving is the larger offset, whichever change comes first.
  var on = ch[0][2] > ch[0][1] ? ch[0] : ch[1], off = on === ch[0] ? ch[1] : ch[0], s = on[1], d = on[2];
  return tzAbbr(s) + tzP(s) + tzAbbr(d) + (d - s === 60 ? '' : tzP(d)) + ',' + tzM(on[0], s) + ',' + tzM(off[0], d);
}
// The browser's zone, or '' where Intl lacks time zones.
function tzHere() { try { return Intl.DateTimeFormat().resolvedOptions().timeZone || ''; } catch (e) { return ''; } }

// ---- Logs ------------------------------------------------------------------

var LOG_MAX = 500;
// The whole log at first, then only the lines after the last one here.
function loadLogs() {
  var after = S.logsLoaded ? S.logSeq : 0;
  return api('GET', '/api/logs' + (after ? '?after=' + after : '')).then(function (r) {
    if (!r.ok) return;
    var lines = r.data.lines || [];
    if (r.data.seq < after) S.logsLoaded = false; // restarted since: these are all its lines
    if (!S.logsLoaded) {
      S.logHold = [];
      S.logs = lines.slice(0, LOG_MAX);
      S.logSeq = lines.length ? lines[0].seq : 0;
      S.logsLoaded = true;
    } else {
      lines.slice().reverse().forEach(addLog);
    }
  });
}
// New lines go on top, or into the held list while paused.
function addLog(l) {
  if (l.seq != null && l.seq <= S.logSeq) return;
  S.logSeq = l.seq;
  var into = S.paused ? S.logHold : S.logs;
  into.unshift(l);
  if (into.length > LOG_MAX) into.length = LOG_MAX;
}
EV.log = function (m) { if (S.logsLoaded) addLog(m); };
ENTER.logs = function () { loadLogs().then(R); };
POLL.logs = [function () { return S.logsLoaded ? 0 : 4000; }, 4000, loadLogs];

V.logs = function () {
  var f = S.logF || 'all', hold = S.logHold.length;
  var h = '<div class="hdr"><h1 class="big">' + T('logsTitle') + '</h1><button type="button" class="pill" data-a="pause" aria-pressed="' + !!S.paused + '">' +
    (S.paused ? T('resume') + (hold ? ' · ' + Tn('newLines', hold) : '') : T('pause')) + '</button></div><div class="seg" role="group" aria-label="' + T('logFilter') + '">';
  ['all', 'warn', 'err'].forEach(function (k) {
    h += '<button type="button" data-a="logF" data-v="' + k + '" aria-pressed="' + (f === k) + '">' + T('lf.' + k) + '</button>';
  });
  h += '</div><div class="logs" lang="en" translate="no">';
  if (!S.logsLoaded) h += wait(t('loading'));
  S.logs.forEach(function (l) {
    if (f === 'warn' ? l.lv === 'I' : f === 'err' ? l.lv !== 'E' : false) return;
    h += '<div class="ll"><span class="q">' + esc(l.t) + '</span> <b class="lv-' + esc(l.lv) + '">' + esc(l.lv) + '</b> <span class="g">' + esc(l.tag) +
      '</span> <span>' + esc(l.msg) + '</span></div>';
  });
  return h + '</div><p class="note">' + T('logsNote') + '</p>';
};
A.pause = function () {
  S.paused = !S.paused;
  if (!S.paused) { S.logs = S.logHold.concat(S.logs).slice(0, LOG_MAX); S.logHold = []; }
};
A.logF = function (v) { S.logF = v; };

// ---- MQTT ------------------------------------------------------------------

function mqForm(d) {
  S.v['mq-host'] = d.host || '';
  S.v['mq-port'] = String(d.port || (d.tls ? 8883 : 1883));
  S.v['mq-user'] = d.user || '';
  S.v['mq-pass'] = '';
  S.v['mq-topic'] = d.topic || '';
  S.v['mq-tele'] = String(d.telemetry_s || 60);
  S.mqOn = {en: !!d.enabled, tls: !!d.tls, ha: d.ha_discovery !== false};
  S.mqClear = false;
  S.mqErr = null;
  S.dropped = false;
}
ENTER.mqtt = function () {
  S.mq = null;
  return api('GET', '/api/mqtt').then(function (r) {
    if (r.ok) { S.mq = r.data; mqForm(r.data); }
    R();
    return S.units && S.units.length ? null : loadStatus();
  }).then(function () {
    var u = unitList().filter(function (x) { return x.supported !== false; })[0];
    if (!u) return;
    return api('GET', '/api/units/' + enc(u.id)).then(function (r) { if (r.ok) S.mqUnit = {name: r.data.name, topic: r.data.mqtt_topic, kind: r.data.kind || 'climate'}; });
  }).then(R);
};
POLL.mqtt = [function () { return S.mqSaving ? 2000 : S.mq ? 0 : 4000; }, function () { return S.mqSaving ? 1500 : S.mq ? 10000 : 4000; }, function () {
  if (!S.mq) return ENTER.mqtt();
  if (S.mqSaving && Date.now() > S.mqSaveUntil) S.mqSaving = false;
  return api('GET', '/api/mqtt').then(function (r) {
    if (!r.ok || !S.mq) return;
    S.mq.state = r.data.state;
    S.mq.error = r.data.error;
    if (r.data.state !== 'connecting') S.mqSaving = false;
  });
}];

function mqField(id, label, o) {
  // A field to fix shows it in its label too: an empty input has no text to colour.
  return '<div class="f' + (o && o.bad ? ' bad' : '') + '"><label for="' + id + '">' + esc(label) + '</label>' + inp(id, o || {}) + '</div>';
}
function mqSw(k, label) {
  return '<div class="f"><label for="mq-' + k + '">' + esc(label) + '</label>' + sw(S.mqOn[k], 'mqSw', k, null, 'mq-' + k) + '</div>';
}

V.mqtt = function () {
  var m = S.mq;
  var h = head(t('tab.mqtt'), t('mqLead'));
  if (!m) return h + wait(t('loading'));
  var st = m.state || 'off', hp = {h: m.host || '', p: m.port || ''};
  var cls = st === 'connected' ? 'ok' : st === 'connecting' ? 'warn' : st === 'error' ? 'bad' : '';
  h += '<div class="st ' + cls + '" role="status"><span class="dot"></span><span>' + esc(te('ms.', st, hp)) + (st === 'error' && m.error ? ' · ' + esc(te('mqErr.', m.error)) : '') + '</span></div>';
  // An empty device name means the default (docs/mqtt.md#topic-names).
  var tp = S.v['mq-topic'] || '', badTp = !/^[A-Za-z0-9_-]{0,32}$/.test(tp), e = S.mqErr;
  var pwSet = m.password && m.password.set && !S.mqClear;
  h += '<div class="card">' + mqSw('en', t('mf.en')) +
    mqField('mq-host', t('mf.host'), {bad: e === 'host', max: 63}) + mqField('mq-port', t('mf.port'), {mode: 'numeric', flt: 'd5', bad: e === 'port'}) +
    // A reduced bridge offers no TLS; the switch stays only to turn a restored one off.
    (S.info.edition !== 'reduced' || S.mqOn.tls ? mqSw('tls', t('mf.tls')) : '') + mqField('mq-user', t('mf.user'), {ac: 'off', max: 63}) +
    mqField('mq-pass', t('mf.pass'), {pw: 1, ac: 'new-password', max: 63, ph: pwSet ? t('mqPwSaved') : S.mqClear ? t('mqPwCleared') : ''}) +
    mqField('mq-topic', t('mf.topic'), {flt: 'pfx', max: 32, ac: 'off', ph: m.topic_default || '', bad: badTp || e === 'topic'}) +
    mqField('mq-tele', t('mf.tele'), {mode: 'numeric', flt: 'd4'}) + mqSw('ha', t('mf.ha')) + '</div>';
  // Characters the field took out say why, though what is left is valid.
  var bad = badTp || (S.dropped && !e) ? 'topic' : e;
  if (bad) h += errLine(t(mqWhy(bad)));
  if (pwSet) h += '<button type="button" class="tl lft" data-a="mqClear">' + T('mqPwClear') + '</button>';
  // Topics preview, with the device name as typed: each unit is a level
  // below it.
  var u = S.mqUnit, bt = tp || m.topic_default || m.topic || '', lines = [];
  if (u && u.topic && bt) {
    var ut = bt + '/' + u.topic.slice(u.topic.lastIndexOf('/') + 1);
    // The second command and the discovery component follow the unit's
    // kind (docs/mqtt.md).
    var ac = u.kind === 'climate', dh = u.kind === 'dehumidifier';
    lines = [['cmnd/' + ut + '/Power', 'ON | OFF'], ac ? ['cmnd/' + ut + '/SetTemp', '26'] : dh ? ['cmnd/' + ut + '/TargetHumidity', '55'] :
      ['cmnd/' + ut + '/FanSpeed', '1 … 5'], ['stat/' + ut + '/RESULT', 'JSON'],
      ['tele/' + ut + '/STATE', t('mqEvery', {n: S.v['mq-tele'] || '60'})], ['tele/' + ut + '/LWT', 'Online | Offline']];
    if (S.mqOn.ha) lines.push(['homeassistant/' + (ac ? 'climate' : dh ? 'humidifier' : 'fan') + '/' + ut + '/config', 'retain']);
  }
  if (bt) lines.push(['tele/' + bt + '/LWT', 'Online | Offline']);
  if (lines.length) {
    h += hd(u ? t('mqPreview', {name: u.name}) : t('mqPreviewBridge')) + '<div class="topics" lang="en" translate="no">' + lines.map(function (l) {
      // Long topics wrap after a "/", never inside a level.
      return '<div><span class="el tp">' + esc(l[0]).replace(/\//g, '/<wbr>') + '</span><span>' + esc(l[1]) + '</span></div>';
    }).join('') + '</div>';
  }
  return h + btn(S.mqSaving ? t('saving') : t('save'), 'mqSave', {off: S.mqSaving || badTp, cls: 'mt'});
};
A.mqSw = function (k) {
  var o = S.mqOn, p = S.v['mq-port'];
  o[k] = !o[k];
  if (k === 'tls') {
    if (o.tls && p === '1883') S.v['mq-port'] = '8883';
    else if (!o.tls && p === '8883') S.v['mq-port'] = '1883';
  }
};
function mqWhy(e) { return e === 'topic' ? 'mqBadTopic' : e === 'host' ? 'mqNeedHost' : 'mqBadPort'; }
// A save that fails says so where it is seen, whatever the scroll, and
// puts the cursor in the field to fix; the line under the form stays.
function mqFail() {
  toast(t('mqNotSaved', {why: t(mqWhy(S.mqErr))}));
  S.focusId = 'mq-' + S.mqErr;
}
A.mqClear = function () { S.mqClear = true; S.v['mq-pass'] = ''; };
A.mqSave = function () {
  var v = S.v, o = S.mqOn, port = +v['mq-port'];
  S.mqErr = o.en && !v['mq-host'].trim() ? 'host' : !(port >= 1 && port <= 65535) ? 'port' : null;
  if (S.mqErr) { mqFail(); return; }
  // The bridge takes 10 to 3600 s.
  var tele = Math.min(3600, Math.max(10, +v['mq-tele'] || 60));
  v['mq-tele'] = String(tele);
  var body = {enabled: o.en, host: v['mq-host'].trim(), port: port, tls: o.tls, user: v['mq-user'], topic: v['mq-topic'] || null,
    telemetry_s: tele, ha_discovery: o.ha};
  if (v['mq-pass']) body.password = v['mq-pass']; else if (S.mqClear) body.password = null;
  S.mqSaving = true;
  S.mqSaveUntil = Date.now() + 15000;
  api('PUT', '/api/mqtt', body).then(function (r) {
    if (r.ok) {
      for (var k in body) if (k !== 'password') S.mq[k] = body[k];
      S.mq.password = {set: body.password === undefined ? !!(S.mq.password && S.mq.password.set) : body.password !== null};
      S.mq.state = o.en ? 'connecting' : 'off';
      if (!o.en) S.mqSaving = false;
      v['mq-pass'] = '';
      v['mq-topic'] = S.mq.topic = body.topic || S.mq.topic_default;
      S.mqClear = false;
    } else {
      S.mqSaving = false;
      S.mqErr = {bad_topic: 'topic', bad_host: 'host', bad_port: 'port'}[r.error] || null;
      if (S.mqErr) mqFail(); else if (r.error === 'connection_limit') toast(t('mqLimit')); else fail(r);
    }
    R();
  });
};

// ---- Firmware --------------------------------------------------------------

function loadFw() {
  return api('GET', '/api/firmware', undefined, {timeout: 5000}).then(function (r) {
    var hold = S.fwHold;
    if (hold) {
      // A restart is expected: ignore answers until the bridge went away
      // and came back, or 40 s passed.
      if (!r.ok) { if (!r.status) hold.down = true; return; }
      if (!hold.down && Date.now() - hold.at < 40000) return;
      S.fwHold = null;
    }
    if (!r.ok) return;
    // Without a password no sign-in follows an update, which reads this again.
    if (S.fw && S.fw.version !== r.data.version) api('GET', '/api/info', undefined, {quiet: 1}).then(function (i) { if (i.ok) setInfo(i.data); });
    S.fw = r.data;
  });
}
// The page shows what the chosen channel offers, its notes included, so it
// asks the channel on arrival unless it asked a little while ago: each ask
// costs the bridge a TLS connection.
// After an install or upload too, once the bridge is idle again.
function autoChk() {
  var c = S.fwChk, f = S.fw;
  if (f && !fwBusy() && S.scr === 'fw' && (!c || c.ch !== f.channel || Date.now() - c.at > 600000)) fwAsk();
}
ENTER.fw = function () { loadFw().then(function () { autoChk(); R(); }); };
function fwPhase() { return S.up ? S.up.phase : S.fwHold ? 'restart' : S.fw && S.fw.ota && S.fw.ota.phase || 'idle'; }
function fwBusy() { return /^(download|upload|verify|restart|confirm)$/.test(fwPhase()); }
POLL.fw = [function () { return fwBusy() ? 2000 : S.fw ? 0 : 4000; }, function () { return fwBusy() ? 2000 : 10000; }, function () { return loadFw().then(autoChk); }];
EV.ota = function (m) {
  if (S.fw && !S.fwHold) { S.fw.ota = m; autoChk(); }
  foundUpdate(m.update);
};
// What the bridge has found, now or while this page was away (hello).
function foundUpdate(v) {
  if (v === undefined || v === S.info.update) return;
  S.info.update = v;
  if (S.busy.chk) return;
  S.fwChk = null; // older than that
  autoChk();
}

function rejText(e) {
  var x = e.error, k = 'rej.' + x;
  if (x === 'wrong_chip') return t(k, {img: e.image_chip || '?', chip: e.chip || S.fw.chip || '?'});
  if (x === 'wrong_build') return t(k, {img: e.image_flash || '?', have: e.flash || '?'});
  return k in BASE ? t(k) : t('e.generic', {code: x});
}

// A source or a topic breaks only after a "/", never inside a word.
function urlRow(k, v) {
  return v ? '<div class="r"><span class="k">' + esc(k) + '</span><span class="v url">' + esc(v).replace(/\//g, '/<wbr>') + '</span></div>' : '';
}
// What the chosen channel offers: its latest version with that version's
// notes, whether or not it is newer, and Update only when it is. A bridge
// that runs somebody's own build is offered it even then: the way back.
function relCard(f, chk) {
  var run = S.busy.chk, h = '<div class="lh"><span>' + T('fwRelHd', {ch: te('ch.', f.channel)}) + '</span>' +
    '<button type="button" class="tl" data-a="fwCheck"' + dis(run) + '>' + (run ? spin(16) + ' ' : '') + T('fwCheckAgain') + '</button></div>';
  if (run || !chk) {
    return h + card('<div role="status" aria-label="' + T('fwChecking') + '" class="rel"><i class="skl w40"></i><i class="skl"></i><i class="skl w70"></i></div>', 't0');
  }
  if (chk.err) return h + card('<div class="rel"><p class="bad" role="alert">' + esc(chk.err) + '</p></div>', 't0');
  var same = chk.latest === f.version, tag = chk.available ? (chk.back ? 'back' : 'new') : same ? 'run' : chk.newer ? 'nofile' : 'old';
  var b = '<div class="rel"><div class="rv"><span class="t1">' + esc(chk.latest) + '</span><span class="bdg ' + (chk.available ? 'bo' : 'bn') + '">' +
    T('fwTag.' + tag) + '</span></div>';
  var notes = chk.notes || [];
  b += notes.length ? '<div class="tips">' + notes.map(function (n) { return '<div>' + esc(n) + '</div>'; }).join('') + '</div>' :
    '<p class="note">' + T('fwNoNotes') + '</p>';
  if (tag !== 'new') b += '<p class="note">' + T('fwNote.' + tag) + '</p>';
  if (chk.available) b += btn(t(tag === 'back' ? 'fwBack' : 'fwUpdate', {v: chk.latest}), 'fwInstall', {cls: 'mt'});
  return h + card(b + '</div>', 't0');
}
// Whether only the project's own firmware is taken: at once, like every
// switch outside a form.
function fwOnly(f, busy) {
  var on = f.signed_only !== false;
  return card('<div class="r"><label class="tx" for="fw-only"><span class="t1">' + T('fwOnly') + '</span><span class="t2">' +
    T(on ? 'fwOnlyOn' : 'fwOnlyOff') + '</span></label>' + sw(on, 'fwOnly', null, null, 'fw-only', busy) + '</div>', 'm16');
}
A.fwOnly = function () {
  var on = S.fw.signed_only === false, was = S.fwRej;
  S.fw.signed_only = on;
  S.fwRej = null; // refused by the rule there was
  api('PUT', '/api/firmware', {signed_only: on}).then(function (r) {
    if (r.ok) S.fw = r.data;
    else { S.fw.signed_only = !on; S.fwRej = was; fail(r); }
    R();
  });
};
V.fw = function () {
  var f = S.fw, h = head(t('fwTitle'));
  if (!f) return h + wait(t('loading'));
  var ph = fwPhase(), busy = fwBusy(), o = f.ota || {}, chk = S.fwChk;
  // The channels are the bridge's ids; their names come from the tables.
  var chs = f.channels || [], ch = chs.length ? '<div class="r"><label class="k" for="fwch">' + T('fk.ch') + '</label><select id="fwch" class="v" data-i="fwCh"' +
    (busy || S.busy.ch ? ' disabled' : '') + '>' + chs.map(function (c) {
      return '<option value="' + esc(c) + '"' + (c === f.channel ? ' selected' : '') + '>' + esc(te('ch.', c)) + '</option>';
    }).join('') + '</select></div>' : '';
  h += card(row(t('fk.run'), t('fwRun', {v: f.version, s: f.slot})) + row(t('fk.prev'), f.previous || t('none')) + urlRow(t('fk.src'), f.source || t('fwSrcDefault')) + ch + siteLink(), 'm16');
  if (busy) {
    // A download from a server that names no size has no percentage: the
    // bar then moves without one.
    var dl = ph === 'download' || ph === 'upload', done = dl ? (S.up ? S.up.pct : o.pct) : null;
    if (done === undefined) done = null;
    var label = te('ph.', ph, {f: S.up ? S.up.file : '', v: o.version || ''});
    h += '<div class="pc"><div class="hdr"><span>' + esc(label) + '</span><span>' + (done != null ? t('u.pct', {n: done}) : '') + '</span></div>' +
      '<div class="prog' + (dl && done == null ? ' ind' : '') + '" role="progressbar" aria-valuemin="0" aria-valuemax="100"' + (done != null ? ' aria-valuenow="' + done + '"' : '') + ' aria-label="' + esc(label) + '">' +
      '<i' + (dl && done == null ? '' : ' style="width:' + (done != null ? done : 100) + '%"') + '></i></div><p class="note">' + T('fwKeepPower', {v: ph === 'confirm' && f.previous || f.version}) + '</p></div>';
  } else {
    // The bridge keeps reporting "done" until the next install; hide it once
    // the person moves on to another check or upload.
    // Its place stays when it goes, so what follows is not drawn anew and
    // the switch that clears a refusal keeps the focus.
    h += '<div>';
    if (ph === 'done' && S.fwAck !== f.version) {
      h += '<div class="alert g">' + ic('tick', 20) + '<span>' + T('fwDone', {v: o.version || f.version}) + '</span></div>';
    }
    var rej = S.fwRej || (ph === 'rejected' ? o : null);
    if (rej && rej.error) {
      h += '<div class="alert" role="alert"><span class="bad">' + ic('bang', 22) + '</span><span><b>' + T('fwRejTitle') + '</b>' + esc(rejText(rej)) +
        '<br><span class="sub">' + T('fwStill', {v: f.version}) + '</span></span></div>';
    }
    h += '</div>' + relCard(f, chk);
    h += '<div class="ac"><div class="upl">' + btn(t('fwUpload'), 'fwPick', {cls: 'b2 sm'}) +
      '<button type="button" class="ib" data-a="fwHelp" aria-label="' + T('fwHelpTitle') + '">' + ic('info', 24) + '</button></div></div>';
  }
  // The hotspot has no internet to follow a link with.
  return h + fwOnly(f, busy) + (S.info.via === 'home' ? support() : '');
};
// Which file to upload: the one of this bridge's build, named as every
// release names it, with where to get it and what else is safe to know.
var RELEASES = 'https://github.com/ctsite/KazeBridge32/releases';
A.fwHelp = function () { S.sheet = {k: 'fwHelp'}; };
SHEETS.fwHelp = function () {
  var f = S.fw || {}, h = sheetHead(t('fwHelpTitle'), t('fwHelpLead'));
  if (f.build) {
    h += card('<div class="r"><span class="tx mono">kazebridge32-' + esc(f.version) + '-' + esc(f.build) + '.bin</span></div>', 't0') +
      '<p class="note">' + T('fwHelpVer', {v: f.version}) + '</p>';
  }
  h += '<div class="tips"><div>' + T('fwHelpNot') + '</div><div>' + T('fwHelpSafe') + '</div><div>' + T('fwHelpOld') + '</div></div>';
  return h + '<div class="row2">' + btn(t('closeBtn'), 'close', {cls: 'b2'}) +
    '<a class="b" href="' + RELEASES + '" target="_blank" rel="noopener">' + T('fwHelpGo') + '</a></div>';
};

// Another channel: the bridge answers with its source, and the last check
// (the other channel's) no longer applies.
I.fwCh = function (v, el) {
  if (!S.fw || v === S.fw.channel) return;
  var was = S.fwChk;
  S.busy.ch = true;
  S.fwChk = null;
  api('PUT', '/api/firmware/channel', {channel: v}).then(function (r) {
    S.busy.ch = false;
    if (r.ok) { S.fw = r.data; fwAsk(); } else { S.fwChk = was; el.value = S.fw.channel; fail(r); }
    R();
  });
};
// Asked by hand (Check Again), the outcome of the last install or upload
// goes; asked by the page, after an update too, it stays.
A.fwCheck = function () { fwAsk(true); };
function fwAsk(hand) {
  if (S.busy.chk || !S.fw) return;
  var ch = S.fw.channel;
  S.busy.chk = true;
  if (hand) { S.fwAck = S.fw.version; S.fwRej = null; }
  api('POST', '/api/firmware/check', undefined, {timeout: 30000}).then(function (r) {
    S.busy.chk = false;
    S.fwChk = r.ok ? r.data : {available: false, err: r.error === 'check_failed' ? t('e.check_failed') : errText(r)};
    S.fwChk.ch = ch;
    S.fwChk.at = Date.now();
    if (r.ok) S.info.update = r.data.available && r.data.newer ? r.data.latest : null;
    R();
  });
}
// The notes are on the page already, so Update only asks once more
// (user's request, 2026-12-21). It names the version whose notes were
// shown, and the bridge installs only that one.
A.fwInstall = function () {
  var c = S.fwChk;
  if (!c || !c.available) return;
  ask(t(c.back ? 'fwBackTitle' : 'fwConfTitle', {v: c.latest}), t('fwConfLead'), t(c.back ? 'fwBackGo' : 'fwGo'), 'fwGo');
  S.sheet.v = c.latest;
};
A.fwGo = function () {
  var sh = S.sheet;
  if (!sh || !sh.v || S.busy.ask) return;
  S.busy.ask = true;
  R();
  // Another channel or a newer release since the check changes the
  // latest version: then read the firmware state again (the channel may
  // have changed elsewhere, which no event reports) and check again, so
  // the page shows the notes of what would be installed.
  api('POST', '/api/firmware/install', {version: sh.v}).then(function (r) {
    S.busy.ask = false;
    if (S.sheet === sh) S.sheet = null;
    if (r.ok) {
      S.fwChk = null;
      S.fwAck = S.fw && S.fw.version;
      S.fw.ota = {phase: 'download', pct: 0, version: sh.v};
    } else if (r.error === 'changed') {
      S.fwChk = null;
      toast(t('fwChanged'));
      loadFw().then(function () { fwAsk(); R(); });
    } else fail(r);
    R();
  });
};
A.fwPick = function () { document.getElementById('f-bin').click(); };
// Streams the file to the bridge. XMLHttpRequest, because fetch can't
// report upload progress.
function fwUpload(file) {
  // A factory image (-factory.bin) is for a first install over USB: it
  // holds the bootloader and partition table too, and the bridge would
  // only call it not firmware.
  if (/-factory\.bin$/i.test(file.name)) { S.fwRej = {error: 'factory'}; R(); return; }
  S.fwAck = S.fw && S.fw.version;
  S.fwRej = null;
  S.fwChk = null;
  S.up = {phase: 'upload', pct: 0, file: file.name};
  var x = new XMLHttpRequest();
  x.open('POST', '/api/firmware/upload');
  x.setRequestHeader('X-KazeBridge', '1');
  x.setRequestHeader('Content-Type', 'application/octet-stream');
  x.upload.onprogress = function (e) {
    if (e.lengthComputable && S.up) { S.up.pct = Math.min(100, Math.floor(e.loaded * 100 / e.total)); R(); }
  };
  x.upload.onload = function () { if (S.up) { S.up.phase = 'verify'; R(); } };
  x.onload = function () {
    var d = null;
    try { d = JSON.parse(x.responseText); } catch (e) { d = null; }
    S.up = null;
    if (x.status >= 200 && x.status < 300) S.fwHold = {at: Date.now(), down: false};
    else if (x.status === 401) needLogin();
    else S.fwRej = d && d.error ? d : {error: 'http_' + x.status};
    R();
  };
  // No answer after the whole file went up: most likely the bridge is
  // already restarting into it. The firmware status will tell.
  x.onerror = function () {
    var sent = S.up && S.up.phase === 'verify';
    S.up = null;
    if (sent) S.fwHold = {at: Date.now(), down: true}; else toast(t('e.network'));
    R();
  };
  x.send(file);
  R();
}

// Settings backup: the admin password again, then a JSON download. A
// bridge without a password sends it at once.
A.bkAsk = function () {
  S.v.bkp = '';
  S.show.bkp = false;
  S.sheet = null;
  if (adm() !== 'set') return A.backup();
  S.sheet = {k: 'backup'};
  S.focusId = 'bkp';
};
SHEETS.backup = function (sh) {
  return sheetHead(t('bkTitle'), t('bkLead')) + '<form data-f="backup" class="col">' + userField() + '<label class="lbl" for="bkp">' + T('adminPw') + '</label>' +
    inp('bkp', {cls: 'in', pw: 1, ac: 'current-password', bad: !!sh.err}) + errLine(sh.err) +
    '<div class="alert w warn">' + T('bkWarn') + '</div>' +
    sheetBtns(sh.busy ? t('bkBusy') : t('bkGo'), null, {type: 'submit', off: !S.v.bkp || sh.busy}) + '</form>';
};
A.backup = function () {
  var sh = S.sheet || {};
  sh.busy = true;
  api('POST', '/api/backup', {password: S.v.bkp}, {blob: 1, quiet: 1, timeout: 30000}).then(function (r) {
    sh.busy = false;
    if (r.ok) {
      var cd = r.headers.get('Content-Disposition') || '', m = /filename="?([^";]+)"?/.exec(cd);
      saveBlob(r.data, m ? m[1] : 'kazebridge32-' + String(S.info.bridge_id || '').toLowerCase() + '.json');
      S.sheet = null;
      S.v.bkp = '';
    } else if (r.status === 401) needLogin();
    else if (S.sheet) sh.err = errText(r);
    else fail(r);
    R();
  });
};
// Erase all settings (docs/settings-page.md#erase-all-settings), asked
// three times: what goes, the bridge ID and password typed, then 5 s to
// cancel before the request leaves. Closing the sheet stops the count.
A.erAsk = function () { S.v.erid = S.v.erpw = ''; S.sheet = {k: 'erase', n: 0}; };
A.erNext = function () { S.sheet.n = 1; S.focusId = 'erid'; };
function erAp() { return 'KazeBridge32-' + (S.info.bridge_id || ''); }
SHEETS.erase = function (sh) {
  var id = S.info.bridge_id || '', pw = adm() === 'set';
  if (sh.n === 2) {
    return sheetHead(t('erTitle')) + '<div class="hero badc">' + (sh.left > 0 ? '<b>' + sh.left + '</b>' : spin(40)) +
      '</div><p class="lead ctr" role="status">' + (sh.left > 0 ? T('erCount', {n: sh.left}) : T('waitTitle')) + '</p>' + (sh.left > 0 ? btn(t('cancel'), 'close', {cls: 'b2 mt'}) : '');
  }
  if (!sh.n) {
    return sheetHead(t('erTitle'), t('erLead', {ap: erAp()})) + '<div class="tips">' + tl('erList').map(function (x) { return '<div>' + esc(x) + '</div>'; }).join('') +
      '</div><p class="note">' + T('erAfter') + '</p><button type="button" class="tl lft" data-a="bkAsk">' + T('bkBtn') + '</button>' +
      sheetBtns(t('cont'), 'erNext', {cls: 'bred'});
  }
  return sheetHead(t('erTitle'), t('erType', {id: id})) + '<form data-f="erGo" class="col">' + userField() +
    '<label class="lbl" for="erid">' + T('rsr.id') + '</label>' + inp('erid', {cls: 'in', max: 8}) +
    (pw ? '<label class="lbl" for="erpw">' + T('adminPw') + '</label>' + inp('erpw', {cls: 'in', pw: 1, ac: 'current-password', bad: !!sh.err}) : '') + errLine(sh.err) +
    sheetBtns(t('erGo'), null, {type: 'submit', cls: 'bred', off: (S.v.erid || '').toUpperCase() !== id.toUpperCase() || pw && !S.v.erpw}) + '</form>';
};
A.erGo = function () {
  var sh = S.sheet;
  sh.n = 2;
  sh.left = 5;
  sh.err = null;
  var tm = setInterval(function () {
    if (S.sheet !== sh) return clearInterval(tm);
    if (--sh.left > 0) return R();
    clearInterval(tm);
    R();
    api('POST', '/api/factory-reset', {bridge_id: S.v.erid, password: S.v.erpw || ''}, {quiet: 1}).then(function (r) {
      if (r.ok) { wsStop(); go('erased'); } else if (S.sheet === sh) { sh.n = 1; sh.err = errText(r); }
      R();
    });
  }, 1000);
};
// Nothing more to do here: the bridge has left the network.
V.erased = function () {
  return '<div class="hero okc">' + ic('check', 40) + '</div><h1>' + T('erDone') + '</h1><p class="lead">' + T('erDoneLead', {ap: erAp()}) + '</p>';
};

A.rsrPick = function () { S.rsrBad = false; document.getElementById('f-bak').click(); };
// Shows what a backup holds before anything changes.
function restoreCheck(file) {
  S.rsrBad = false;
  api('POST', '/api/restore/check', file, {type: 'application/json', timeout: 30000}).then(function (r) {
    if (r.ok) S.sheet = {k: 'restore', d: r.data, file: file};
    else if (r.error === 'not_a_backup' || r.error === 'bad_request') S.rsrBad = true;
    else fail(r);
    R();
  });
}
SHEETS.restore = function (sh) {
  var d = sh.d, units = Array.isArray(d.units) ? d.units.length : d.units;
  var h = sheetHead(t('rsrTitle'), t('rsrLead')) + card(row(t('rsr.id'), d.bridge_id) + row(t('rsr.fw'), d.firmware) + row(t('rsr.made'), when(d.created_at)) +
    row(t('sumWifi'), d.network) + row(t('rsr.units'), units != null ? String(units) : null));
  if (!d.same_bridge) h += '<p class="note">' + T('rsrOther', {id: d.bridge_id, self: S.info.bridge_id}) + '</p>';
  if (d.newer) h += '<p class="note">' + T('rsrNewer') + '</p>';
  return h + '<p class="note">' + T('rsrPw') + '</p>' + sheetBtns(t('rsrGo'), 'rsrGo', {off: sh.busy});
};
A.rsrGo = function () {
  var sh = S.sheet;
  sh.busy = true;
  api('POST', '/api/restore', sh.file, {type: 'application/json', timeout: 30000}).then(function (r) {
    sh.busy = false;
    if (r.ok) waitRestart(t('waitRestore'), '#status');
    else if (r.error === 'not_a_backup') { S.sheet = null; S.rsrBad = true; } else fail(r);
    R();
  });
};
