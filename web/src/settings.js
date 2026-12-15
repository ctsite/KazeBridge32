// SPDX-License-Identifier: GPL-3.0-or-later
//
// Settings pages (docs/settings-page.md): admin password, Status, unit
// detail, Bridge information, Logs, MQTT and Firmware with the settings
// backup.

// ---- admin password ------------------------------------------------------------

// The admin password: created first on the home network during setup
// (protect), or after a button hold cleared it (create).
V.create = V.protect = function () {
  return '<div class="hero">' + ic('lock', 34) + '</div><h1>' + T('createTitle') + '</h1><p class="lead">' + T('createLead') + '</p>' +
    '<form class="col" data-f="create">' + userField() + pwField('apw', t('adminPw'), 'new-password') + errLine(S.err) +
    btn(t('createBtn'), null, {type: 'submit', cls: 'm16', off: (S.v.apw || '').length < 8 || S.busy.login}) +
    '<p class="note">' + T('resetNote') + '</p></form>';
};
V.login = function () {
  var wait = S.retryAt && S.retryAt > S.now ? Math.ceil((S.retryAt - S.now) / 1000) : 0;
  return '<div class="hero">' + ic('lock', 34) + '</div><h1>' + T('loginTitle') + '</h1><p class="lead">' + T('loginLead', {name: bridgeName()}) + '</p>' +
    '<form class="col" data-f="login">' + userField() + pwField('apw', t('adminPw'), 'current-password', ' ') +
    errLine(wait ? t('e.too_many_attempts', {n: wait}) : S.err) +
    btn(t('loginBtn'), null, {type: 'submit', cls: 'm16', off: !(S.v.apw || '').length || S.busy.login || wait}) +
    '<p class="note">' + T('resetNote') + '</p></form>';
};
// Lets password managers file the password under this bridge.
function userField() {
  return '<input type="text" name="username" autocomplete="username" value="' + esc(S.info.hostname || bridgeName()) + '" hidden>';
}
A.create = function () { signIn('/api/admin/password'); };
A.login = function () { signIn('/api/login'); };
function signIn(path) {
  S.busy.login = true;
  S.err = null;
  api('POST', path, {password: S.v.apw || ''}, {quiet: 1}).then(function (r) {
    S.busy.login = false;
    if (r.ok) {
      S.v.apw = '';
      S.info.admin_set = true;
      S.info.logged_in = true;
      // Sessions end with a restart, after which the log numbers start over.
      S.logsLoaded = false;
      // /api/info says more to a signed-in page (account names).
      boot();
    } else if (r.error === 'password_set') go('login');
    else if (r.error === 'too_many_attempts') S.retryAt = Date.now() + (r.data && r.data.retry_s || 60) * 1000;
    else S.err = errText(r);
    R();
  });
}
A.logout = function () {
  api('POST', '/api/logout', undefined, {quiet: 1}).then(function () {
    S.info.logged_in = false;
    wsStop();
    go('login');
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
ENTER.status = function () { loadStatus().then(R); };
POLL.status = [30000, 4000, loadStatus];

// The log lives in RAM, so after a restart its numbers start over.
EV.hello = function (m) {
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
    S.lastPoll = 0;
  }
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
function stateWord(u) { return u.supported === false ? t('unsupported') : t('h.' + health(u)); }
function unitNote(u) {
  var h = health(u), s = stateWord(u);
  if (u.supported === false) return t('unsupNote');
  // "no reply for 4 min" already says it isn't responding.
  if (h === 'offline') return u.silent_s != null ? ago('silent', u.silent_s + since(u.rx)) : s;
  if (h === 'unknown' || u.updated_s == null) return s;
  return s + ' · ' + ago('upd', u.updated_s + since(u.rx)) + (u.errors_today ? ' · ' + tn('errs', u.errors_today) : '');
}
function join(a) { return a.filter(function (x) { return x; }).join(' · '); }
// "Cooling to 26° · Room 27.5°" and the other kinds' equivalents.
function activity(u) {
  var s = u.state;
  if (!s) return t('noState');
  var on = s.power !== false, hum = s.humidity != null ? t('humV', {n: num(s.humidity)}) : '';
  if (u.kind === 'dehumidifier') {
    if (!on) return join([t('actOff'), hum]);
    return join([s.target_humidity != null ? t('dryTo', {n: num(s.target_humidity)}) : s.mode_name || t('actOn'), hum, s.tank_full ? t('tankFull') : '']);
  }
  if (u.kind === 'air_purifier') return join([on ? s.mode_name || t('actOn') : t('actOff'), s.pm25 != null ? t('pmV', {n: num(s.pm25)}) : '']);
  var room = s.room != null ? t('roomV', {t: num(s.room)}) : '';
  if (u.kind === 'ventilator' || u.kind === 'fan') return join([on ? s.mode_name || t('actOn') : t('actOff'), on && s.fan != null ? fanText(s.fan) : '', room]);
  if (!on || !s.mode) return join([t('actOff'), room]);
  var m = s.mode, sp = s.setpoint;
  var what = sp != null && (m === 'cool' || m === 'heat' || m === 'auto') ? te('to.', m, {t: num(sp)}) : te('doing.', m);
  return join([what, room, hum && m === 'dry' ? hum : '']);
}

function unitRow(u) {
  var h = health(u);
  return '<button type="button" class="r" data-a="nav" data-v="#unit/' + esc(enc(u.id)) + '"><span class="dot c-' + h + '"></span><span class="tx">' +
    '<span class="nm"><span class="t1 el"' + langAttr(u.name) + '>' + esc(u.name) + '</span><span class="pr">' + esc(u.protocol || u.brand || '') + cloudMark(u.cloud) + '</span></span>' +
    '<span class="t2">' + esc(u.supported === false ? t('unsupported') : activity(u)) + '</span><span class="t3 x-' + h + '">' + esc(unitNote(u)) + '</span></span>' + CHEV + '</button>';
}

V.status = function () {
  var b = S.bridge, us = S.units || [];
  var allAc = us.every(function (u) { return !u.kind || u.kind === 'climate'; });
  var h = '<div class="hdr"><h1 class="big">' + T('statusTitle') + '</h1><span class="live"><span class="dot' + (S.wsUp ? ' on' : '') + '"></span>' +
    T(S.wsUp ? 'live' : 'notLive') + '</span></div>' + accountAlerts() + hd(t(allAc ? 'unitsHd' : 'unitsHdAny'));
  if (!b) return h + card(wait(t('loading')), 't0');
  h += card((us.length ? us.map(unitRow).join('') : '<div class="r"><span class="tx t2" style="margin:0">' + T('noUnits') + '</span></div>') +
    link(t('addDevices'), 'nav', '#add', '', ic('plus', 22)), 't0') + accountRows();
  var plats = (S.info.platforms || []).length > 1, other = b.platform === 'matter' ? 'homekit' : 'matter';
  h += hd(t('bridgeHd')) + card(row(t('bk.fw'), b.version) + row(t('bk.up'), dur(b.uptime_s + since(b.rx))) +
    row(t('bk.rssi'), rssiText(b.rssi, lvlOf(b.rssi))) + row(t('bk.heap'), t('heapV', {v: kb(b.heap_free), m: kb(b.heap_min)})) +
    row(t('bk.plat'), platText(b.platform, b.controllers)) + row(t('bk.mqtt'), te('mq.', b.mqtt || 'off')) +
    (b.platform ? link(t('pairCode'), 'nav', '#pairing') : '') +
    (plats && b.platform ? link(t('switchTo', {to: t('pn.' + other)}), 'platAsk') : '') +
    link(t('infoLink'), 'nav', '#info'), 't0');
  return h + btn(t('signOut'), 'logout', {cls: 'b3 mt'});
};

A.platAsk = function () {
  var from = S.bridge.platform, to = from === 'matter' ? 'homekit' : 'matter';
  ask(t('switchTitle', {to: t('pn.' + to)}), t('switchLead', {to: t('pn.' + to), from: t('pn.' + from), app: t('pa.' + from), name: bridgeName()}),
    t('switchBtn'), 'platGo');
  S.sheet.to = to;
};
A.platGo = function () {
  var to = S.sheet.to;
  S.busy.ask = true;
  api('PUT', '/api/platform', {platform: to}).then(function (r) {
    S.busy.ask = false;
    if (r.ok) waitRestart(t('waitPlat', {to: t('pn.' + to)}), '#pairing'); else fail(r);
    R();
  });
};

// ---- unit detail ---------------------------------------------------------------

function loadUnit(id) {
  return api('GET', '/api/units/' + enc(id)).then(function (r) {
    if (r.ok) { S.ud = r.data; S.ud.rx = Date.now(); R(); }
    else if (r.status === 404) { nav('#status'); return; }
    return api('GET', '/api/units/' + enc(id) + '/debug').then(function (d) { if (d.ok) S.udbg = String(d.data); });
  });
}
ENTER.unit = function (id) {
  S.ud = null;
  S.udbg = '';
  loadUnit(id).then(R);
};
POLL.unit = [15000, 4000, function () { return loadUnit(S.arg); }];

function fanText(f) { return f == null ? '—' : /^\d$/.test(f) ? t('fanLvl', {n: f}) : te('fan.', f); }
function stateRows(u) {
  var s = u.state;
  if (!s) return row(t('st.power'), null);
  var onoff = s.power === false ? t('offV') : t('onV'), r = row(t('st.power'), onoff);
  if (u.kind === 'dehumidifier') {
    return r + row(t('st.mode'), s.mode_name) + row(t('st.target'), s.target_humidity != null ? pct(s.target_humidity) : null) +
      row(t('st.hum'), s.humidity != null ? pct(s.humidity) : null) + row(t('st.tank'), t(s.tank_full ? 'tankFull' : 'tankOk'), s.tank_full ? 'warn' : '');
  }
  if (u.kind === 'air_purifier') return r + row(t('st.mode'), s.mode_name) + row(t('st.pm'), s.pm25 != null ? t('u.pm', {n: num(s.pm25)}) : null);
  if (u.kind === 'ventilator') {
    return r + row(t('st.mode'), s.mode_name) + row(t('st.fan'), fanText(s.fan)) + row(t('st.room'), s.room != null ? deg(s.room) : null) +
      row(t('st.out'), s.outdoor != null ? deg(s.outdoor) : null);
  }
  if (u.kind === 'fan') {
    var osc = u.caps && (u.caps.swing_h || u.caps.swing_v) ? row(t('st.osc'), t(s.swing_h || s.swing_v ? 'onV' : 'offV')) : '';
    return r + row(t('st.mode'), s.mode_name) + row(t('st.fan'), fanText(s.fan)) + osc;
  }
  var m = s.mode ? te('mode.', s.mode) + (s.setpoint != null && s.mode !== 'fan' && s.mode !== 'dry' ? ' ' + deg(s.setpoint) : '') : s.mode_name;
  return r + row(t('st.mode'), m) + row(t('st.fan'), fanText(s.fan)) + row(t('st.room'), s.room != null ? deg(s.room) : null) +
    row(t('st.out'), s.outdoor != null ? deg(s.outdoor) : null) + (s.humidity != null ? row(t('st.hum'), pct(s.humidity)) : '');
}

V.unit = function () {
  var u = S.ud;
  if (!u) return wait(t('loading'));
  var h = health(u), bad = h === 'online' ? '' : 'x-' + h, el = since(u.rx);
  var html = '<div class="hdr" style="justify-content:flex-start"><span class="dot big c-' + h + '"></span><h1' + langAttr(u.name) + '>' + esc(u.name) + '</h1></div>' +
    '<p class="lead x-' + h + '" style="font-weight:600;margin-top:6px">' + esc(stateWord(u)) + '</p>';
  if (u.cloud) html += '<p class="note">' + ic('cloud', 14) + ' ' + T('cloudNote') + '</p>';
  if (u.supported === false) html += '<div class="box">' + T('unsupLong') + '</div>';
  html += hd(t('connHd')) + card(row(t('ck.proto'), u.protocol) + row(t('ck.ip'), u.ip) + row(t('ck.mac'), u.mac) + row(t('ck.afw'), u.firmware) +
    row(t('ck.last'), u.updated_s != null ? ago('agoAt', u.updated_s + el) : t('never')) + row(t('ck.resp'), u.resp_ms != null ? t('u.ms', {n: u.resp_ms}) : null) +
    row(t('ck.errs'), String(u.errors_today || 0), u.errors_today ? bad || 'warn' : '') +
    row(t('ck.lastErr'), u.last_error ? u.last_error + (u.last_error_s != null ? ' (' + ago('agoAt', u.last_error_s + el) + ')' : '') : t('noErr'), u.last_error ? bad || 'warn' : '') +
    row(t('ck.topic'), u.mqtt_topic), 't0');
  if (u.supported !== false) html += hd(t('stateHd')) + card(stateRows(u), 't0');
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
    if (r.ok) { S.sheet = null; nav('#status'); toast(t('removed')); } else fail(r);
    R();
  });
};

// ---- Bridge information ----------------------------------------------------------

function loadInfo() {
  return api('GET', '/api/bridge').then(function (r) {
    if (!r.ok) return;
    S.bi = r.data;
    S.bi.rx = Date.now();
    R();
    return api('GET', '/api/bridge/debug').then(function (d) { if (d.ok) S.bdbg = String(d.data); });
  });
}
ENTER.info = function () {
  S.bi = null;
  S.bdbg = '';
  loadInfo().then(R);
};
POLL.info = [30000, 5000, loadInfo];

V.info = function () {
  var b = S.bi, h = head(t('infoTitle'));
  if (!b) return h + wait(t('loading'));
  var f = b.firmware || {}, ru = b.running || {}, hw = b.hardware || {}, me = b.memory || {}, n = b.network || {}, sv = b.services || {}, mq = sv.mqtt || {};
  var grp = function (title, rows) { return hd(title) + card(rows, 't0'); };
  h += grp(t('ig.fw'), row(t('bi.ver'), t('fwRun', {v: f.version, s: f.slot})) + row(t('bi.built'), f.built) + row('ESP-IDF', f.idf) +
    row('esp-matter', f.matter) + row('esp-homekit-sdk', f.homekit) +
    row(t('bi.img'), f.image_size && f.slot_size ? t('imgV', {a: kb(f.image_size), b: kb(f.slot_size), p: Math.round(f.image_size * 100 / f.slot_size)}) : null));
  h += grp(t('ig.run'), row(t('bk.up'), dur(ru.uptime_s + since(b.rx))) + row(t('bi.started'), ru.clock_synced === false ? t('notSynced') : when(ru.started_at)) +
    row(t('bi.reason'), te('rr.', ru.restart_reason || 'unknown')) + row(t('bi.boots'), ru.boot_count) +
    row(t('bi.clock'), t(ru.clock_synced ? 'synced' : 'unsynced')));
  h += grp(t('ig.hw'), row(t('bi.chip'), t('chipV', {chip: hw.chip, rev: hw.revision, cores: hw.cores, mhz: hw.mhz})) + row(t('bi.flash'), mb(hw.flash)) +
    row('PSRAM', hw.psram ? mb(hw.psram) : t('none')) + row(t('bi.mac'), hw.mac ? t('macV', {mac: hw.mac, id: hw.bridge_id}) : null));
  h += grp(t('ig.mem'), row(t('bi.heap'), kb(me.heap_free)) + row(t('bi.low'), kb(me.heap_min)) + row(t('bi.big'), kb(me.heap_largest)) +
    (me.psram_free != null ? row(t('bi.psram'), kb(me.psram_free)) : ''));
  h += grp(t('ig.net'), row(t('sumWifi'), n.ssid) + row(t('bk.rssi'), rssiText(n.rssi, lvlOf(n.rssi))) + row(t('bi.chan'), n.channel) + row('BSSID', n.bssid) +
    row(t('bi.host'), n.hostname) + row(t('ck.ip'), n.ip) + row(t('bi.mask'), n.netmask) + row(t('bi.gw'), n.gateway) + row(t('bi.dns'), n.dns) +
    row(t('sumHotspot'), t(n.hotspot ? 'onV' : 'offV')));
  var ints = (sv.integrations || []).map(function (g) { return row(g.brand, tn('nUnits', g.units || 0)); }).join('');
  h += grp(t('ig.svc'), row(t('bk.plat'), platText(sv.platform, sv.controllers)) + row(t('tab.mqtt'), te('mq.', mq.state || 'off')) +
    (mq.broker ? row(t('bi.broker'), mq.broker) + row('TLS', t(mq.tls ? 'onV' : 'offV')) + row(t('bi.client'), mq.client_id) : '') + ints);
  return h + '<div class="ac">' + btn(copyLabel('info', T('copyInfo')), 'copyInfo', {cls: 'b2 sm', html: 1}) +
    btn(t('restart'), 'restartAsk', {cls: 'b3 bd'}) + '</div>';
};
A.copyInfo = function () {
  if (S.bdbg) return copyText(S.bdbg, 'info');
  api('GET', '/api/bridge/debug').then(function (r) {
    if (r.ok) { S.bdbg = String(r.data); S.sheet = {k: 'text', text: S.bdbg}; } else fail(r);
    R();
  });
};
A.restartAsk = function () { ask(t('restartTitle'), t('restartLead'), t('restart'), 'restartGo', true); };
A.restartGo = function () {
  S.busy.ask = true;
  api('POST', '/api/restart').then(function (r) {
    S.busy.ask = false;
    if (r.ok) waitRestart(t('waitRestart'), '#info'); else fail(r);
    R();
  });
};

// ---- Logs ------------------------------------------------------------------

var LOG_MAX = 500;
function loadLogs() {
  return api('GET', '/api/logs').then(function (r) {
    if (!r.ok) return;
    var lines = r.data.lines || [];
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
POLL.logs = [0, 4000, loadLogs];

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
  S.v['mq-prefix'] = d.prefix || 'kaze';
  S.v['mq-tele'] = String(d.telemetry_s || 60);
  S.mqOn = {en: !!d.enabled, tls: !!d.tls, ha: d.ha_discovery !== false};
  S.mqClear = false;
  S.mqErr = null;
}
ENTER.mqtt = function () {
  S.mq = null;
  api('GET', '/api/mqtt').then(function (r) {
    if (r.ok) { S.mq = r.data; mqForm(r.data); }
    R();
    return S.units && S.units.length ? null : loadStatus();
  }).then(function () {
    var u = (S.units || []).filter(function (x) { return x.supported !== false; })[0];
    if (!u) return;
    return api('GET', '/api/units/' + enc(u.id)).then(function (r) { if (r.ok) S.mqUnit = {name: r.data.name, topic: r.data.mqtt_topic, kind: r.data.kind || 'climate'}; });
  }).then(R);
};
POLL.mqtt = [function () { return S.mqSaving ? 2000 : 0; }, function () { return S.mqSaving ? 1500 : 10000; }, function () {
  if (S.mqSaving && Date.now() > S.mqSaveUntil) S.mqSaving = false;
  return api('GET', '/api/mqtt').then(function (r) {
    if (!r.ok || !S.mq) return;
    S.mq.state = r.data.state;
    S.mq.error = r.data.error;
    if (r.data.state !== 'connecting') S.mqSaving = false;
  });
}];

// The topic with the prefix as typed, before it is saved.
function withPrefix(topic, prefix) {
  var old = S.mq.prefix || '';
  return topic && old && topic.indexOf(old + '_') === 0 ? prefix + topic.slice(old.length) : topic;
}
function mqField(id, label, o) {
  return '<div class="f"><label for="' + id + '">' + esc(label) + '</label>' + inp(id, o || {}) + '</div>';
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
  var pfx = S.v['mq-prefix'] || '', badPfx = !/^[A-Za-z0-9_-]+$/.test(pfx), e = S.mqErr;
  var pwSet = m.password && m.password.set && !S.mqClear;
  h += '<div class="card" style="margin-top:10px">' + mqSw('en', t('mf.en')) +
    mqField('mq-host', t('mf.host'), {bad: e === 'host', max: 63}) + mqField('mq-port', t('mf.port'), {mode: 'numeric', flt: 'd5', bad: e === 'port'}) +
    mqSw('tls', t('mf.tls')) + mqField('mq-user', t('mf.user'), {ac: 'off', max: 63}) +
    mqField('mq-pass', t('mf.pass'), {type: 'password', ac: 'new-password', max: 63, ph: pwSet ? t('mqPwSaved') : S.mqClear ? t('mqPwCleared') : ''}) +
    mqField('mq-prefix', t('mf.prefix'), {flt: 'pfx', max: 16, bad: badPfx || e === 'prefix'}) +
    mqField('mq-tele', t('mf.tele'), {mode: 'numeric', flt: 'd4'}) + mqSw('ha', t('mf.ha')) + '</div>';
  if (badPfx || e) h += errLine(t(badPfx || e === 'prefix' ? 'mqBadPrefix' : e === 'host' ? 'mqNeedHost' : 'mqBadPort'));
  if (pwSet) h += '<button type="button" class="tl" data-a="mqClear" style="align-self:flex-start">' + T('mqPwClear') + '</button>';
  // Topics preview, with the prefix as typed.
  var u = S.mqUnit, bt = withPrefix(m.bridge_topic, pfx), lines = [];
  if (u && u.topic) {
    var ut = withPrefix(u.topic, pfx);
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
      return '<div><span class="el">' + esc(l[0]) + '</span><span>' + esc(l[1]) + '</span></div>';
    }).join('') + '</div>';
  }
  return h + btn(S.mqSaving ? t('saving') : t('save'), 'mqSave', {off: S.mqSaving || badPfx, cls: 'mt'});
};
A.mqSw = function (k) {
  var o = S.mqOn, p = S.v['mq-port'];
  o[k] = !o[k];
  if (k === 'tls') {
    if (o.tls && p === '1883') S.v['mq-port'] = '8883';
    else if (!o.tls && p === '8883') S.v['mq-port'] = '1883';
  }
};
A.mqClear = function () { S.mqClear = true; S.v['mq-pass'] = ''; };
A.mqSave = function () {
  var v = S.v, o = S.mqOn, port = +v['mq-port'];
  S.mqErr = o.en && !v['mq-host'].trim() ? 'host' : !(port >= 1 && port <= 65535) ? 'port' : null;
  if (S.mqErr) return;
  // The bridge takes 10 to 3600 s.
  var tele = Math.min(3600, Math.max(10, +v['mq-tele'] || 60));
  v['mq-tele'] = String(tele);
  var body = {enabled: o.en, host: v['mq-host'].trim(), port: port, tls: o.tls, user: v['mq-user'], prefix: v['mq-prefix'],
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
      S.mqClear = false;
    } else {
      S.mqSaving = false;
      S.mqErr = {bad_prefix: 'prefix', bad_host: 'host', bad_port: 'port'}[r.error] || null;
      if (!S.mqErr) fail(r);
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
    if (r.ok) S.fw = r.data;
  });
}
ENTER.fw = function () { loadFw().then(R); };
function fwPhase() { return S.up ? S.up.phase : S.fwHold ? 'restart' : S.fw && S.fw.ota && S.fw.ota.phase || 'idle'; }
function fwBusy() { return /^(download|upload|verify|restart|confirm)$/.test(fwPhase()); }
POLL.fw = [function () { return fwBusy() ? 2000 : 0; }, function () { return fwBusy() ? 2000 : 10000; }, loadFw];
EV.ota = function (m) { if (S.fw && !S.fwHold) S.fw.ota = m; };

function rejText(e) {
  var x = e.error, k = 'rej.' + x;
  if (x === 'wrong_chip') return t(k, {img: e.image_chip || '?', chip: e.chip || S.fw.chip || '?'});
  if (x === 'wrong_build') return t(k, {img: e.image_flash || '?', have: e.flash || '?'});
  return k in BASE ? t(k) : t('e.generic', {code: x});
}

V.fw = function () {
  var f = S.fw, h = head(t('fwTitle'));
  if (!f) return h + wait(t('loading'));
  var ph = fwPhase(), busy = fwBusy(), o = f.ota || {}, chk = S.fwChk;
  h += card(row(t('fk.run'), t('fwRun', {v: f.version, s: f.slot})) + row(t('fk.prev'), f.previous || t('none')) + row(t('fk.src'), f.source || t('fwSrcDefault')), 'm16');
  if (busy) {
    var done = ph === 'download' || ph === 'upload' ? (S.up ? S.up.pct : o.pct) || 0 : null;
    var label = te('ph.', ph, {f: S.up ? S.up.file : '', v: o.version || ''});
    h += '<div class="pc"><div class="hdr"><span>' + esc(label) + '</span><span>' + (done != null ? t('u.pct', {n: done}) : '') + '</span></div>' +
      '<div class="prog" role="progressbar" aria-valuemin="0" aria-valuemax="100"' + (done != null ? ' aria-valuenow="' + done + '"' : '') + ' aria-label="' + esc(label) + '">' +
      '<i style="width:' + (done != null ? done : 100) + '%"></i></div><p class="note" style="margin:12px 0 0">' + T('fwKeepPower', {v: f.version}) + '</p></div>';
  } else {
    // The bridge keeps reporting "done" until the next install; hide it once
    // the person moves on to another check or upload.
    if ((ph === 'done' && S.fwAck !== f.version) || (S.fwRolledTo && f.version === S.fwRolledTo)) {
      h += '<div class="alert g">' + ic('tick', 20) + '<span>' + (S.fwRolledTo ? T('fwRolled', {v: f.version}) : T('fwDone', {v: o.version || f.version})) + '</span></div>';
    }
    var rej = S.fwRej || (ph === 'rejected' ? o : null);
    if (rej && rej.error) {
      h += '<div class="alert" role="alert"><span class="bad">' + ic('bang', 22) + '</span><span><b>' + T('fwRejTitle') + '</b>' + esc(rejText(rej)) +
        '<br><span style="color:var(--sub)">' + T('fwStill', {v: f.version}) + '</span></span></div>';
    }
    if (chk && chk.available) {
      h += '<div class="pc"><div style="font-size:17px;font-weight:600">' + T('fwAvail', {v: chk.latest}) + '</div><div class="tips" style="padding:4px 0 0">' +
        (chk.notes || []).map(function (n) { return '<div style="font-size:14px">' + esc(n) + '</div>'; }).join('') + '</div>' +
        btn(t('fwInstall', {v: chk.latest}), 'fwInstall', {cls: 'sm mt'}) + '</div>';
    }
    h += '<div class="ac">' + btn(S.busy.chk ? t('fwChecking') : t('fwCheck'), 'fwCheck', {off: S.busy.chk, cls: chk && chk.available ? 'b2 sm' : 'sm'}) +
      btn(t('fwUpload'), 'fwPick', {cls: 'b2 sm'}) + '</div>';
    if (chk && !chk.available) h += '<p class="note">' + (chk.err ? esc(chk.err) : T('fwLatest')) + '</p>';
  }
  h += '<p class="note">' + T('fwSigned') + '</p>';
  if (!busy && f.can_rollback && f.previous) h += btn(t('rollback', {v: f.previous}), 'rbAsk', {cls: 'b3 bd'});

  // Settings backup
  h += hd(t('bkHd')) + card(link(t('bkBtn'), 'bkAsk') + link(t('rsrBtn'), 'rsrPick'), 't0') + '<p class="note">' + T('bkNote') + '</p>';
  if (S.rsrBad) h += '<div class="alert" role="alert"><span class="bad">' + ic('bang', 22) + '</span><span>' + T('rsrBad') + '</span></div>';
  return h;
};
A.fwCheck = function () {
  S.busy.chk = true;
  S.fwAck = S.fw && S.fw.version;
  S.fwRej = null;
  S.fwRolledTo = null;
  api('POST', '/api/firmware/check', undefined, {timeout: 30000}).then(function (r) {
    S.busy.chk = false;
    S.fwChk = r.ok ? r.data : {available: false, err: r.error === 'check_failed' ? t('e.check_failed') : errText(r)};
    R();
  });
};
A.fwInstall = function () {
  var v = S.fwChk.latest;
  api('POST', '/api/firmware/install').then(function (r) {
    if (r.ok) { S.fwChk = null; S.fw.ota = {phase: 'download', pct: 0, version: v}; } else fail(r);
    R();
  });
};
A.fwPick = function () { document.getElementById('f-bin').click(); };
// Streams the file to the bridge. XMLHttpRequest, because fetch can't
// report upload progress.
function fwUpload(file) {
  S.fwAck = S.fw && S.fw.version;
  S.fwRej = null;
  S.fwChk = null;
  S.fwRolledTo = null;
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
A.rbAsk = function () { ask(t('rbTitle', {v: S.fw.previous}), t('rbLead', {v: S.fw.previous}), t('rbBtn'), 'rbGo', true); };
A.rbGo = function () {
  var v = S.fw.previous;
  S.busy.ask = true;
  api('POST', '/api/firmware/rollback').then(function (r) {
    S.busy.ask = false;
    if (r.ok) { S.sheet = null; S.fwRolledTo = v; S.fwRej = null; S.fwHold = {at: Date.now(), down: false}; } else fail(r);
    R();
  });
};

// Settings backup: the admin password again, then a JSON download.
A.bkAsk = function () {
  S.v.bkp = '';
  S.sheet = {k: 'backup'};
  S.focusId = 'bkp';
};
SHEETS.backup = function (sh) {
  return sheetHead(t('bkTitle'), t('bkLead')) + '<form data-f="backup" class="col">' + userField() + '<label class="lbl" for="bkp">' + T('adminPw') + '</label>' +
    inp('bkp', {cls: 'in', type: 'password', ac: 'current-password', bad: !!sh.err}) + errLine(sh.err) +
    '<div class="alert w" style="color:var(--warn)">' + T('bkWarn') + '</div>' +
    sheetBtns(sh.busy ? t('bkBusy') : t('bkGo'), null, {type: 'submit', off: !S.v.bkp || sh.busy}) + '</form>';
};
A.backup = function () {
  var sh = S.sheet;
  sh.busy = true;
  api('POST', '/api/backup', {password: S.v.bkp}, {blob: 1, quiet: 1, timeout: 30000}).then(function (r) {
    sh.busy = false;
    if (r.ok) {
      var cd = r.headers.get('Content-Disposition') || '', m = /filename="?([^";]+)"?/.exec(cd);
      saveBlob(r.data, m ? m[1] : 'kazebridge32-' + String(S.info.bridge_id || '').toLowerCase() + '.json');
      S.sheet = null;
      S.v.bkp = '';
    } else if (r.status === 401) needLogin();
    else sh.err = errText(r);
    R();
  });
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
