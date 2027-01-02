// SPDX-License-Identifier: GPL-3.0-or-later
//
// First-time setup: welcome to joined on the hotspot, then protect, name,
// choose, discover, pair and done on the home network
// (docs/setup-flow.md). The discover screen is reused as "Add Devices" from
// the settings pages, and the Wi-Fi screens as Change Network.

// ---- welcome -------------------------------------------------------------

V.welcome = function () {
  var h = '<div class="hero app">' + ic('hero', 50) + '</div><h1 class="big">' + T('welcomeTitle') + '</h1><p class="lead">' +
    T(multi() ? 'welcomeLeadAny' : 'welcomeLead') + '</p><div class="card m24">';
  for (var i = 1; i <= 5; i++) {
    h += '<div class="r"><span class="num">' + i + '</span><span class="tx"><span class="t1">' + T('intro' + i) +
      '</span><span class="t2">' + T('intro' + i + 'Sub') + '</span></span></div>';
  }
  return h + '</div><div class="grow"></div>' + btn(t('start'), 'start') +
    '<p class="note ctr">' + T('hotspotLine', {ap: S.info.hotspot || ''}) + '</p>';
};
A.start = function () { go('wifi'); };

// ---- wifi ----------------------------------------------------------------

ENTER.wifi = function () { scan(); };
function scan() {
  S.scanning = true;
  api('POST', '/api/wifi/scan').then(function (r) {
    if (!r.ok && r.status) { S.scanning = false; fail(r); }
  });
}
A.scan = scan;
POLL.wifi = [1000, 1000, function () {
  if (!S.scanning) return Promise.resolve();
  return api('GET', '/api/wifi/scan').then(function (r) {
    if (r.ok) { S.nets = r.data.networks || []; S.scanning = !!r.data.scanning; }
  });
}];

function bars(level) {
  var o = function (n) { return level >= n ? '1' : '.22'; };
  return '<svg width="20" height="16" viewBox="0 0 20 16" role="img" aria-label="' + T('sig' + level) + '" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round">' +
    '<path d="M1.5 5.5a12 12 0 0 1 17 0" opacity="' + o(3) + '"/><path d="M4.5 8.6a7.6 7.6 0 0 1 11 0" opacity="' + o(2) + '"/>' +
    '<path d="M7.5 11.6a3.4 3.4 0 0 1 5 0"/><circle cx="10" cy="14.2" r="1.3" fill="currentColor" stroke="none"/></svg>';
}
var LOCK = '<svg width="13" height="17" viewBox="0 0 13 17" role="img" aria-label="%"><rect x="1" y="7" width="11" height="9" rx="2" fill="var(--sub)"/>' +
  '<path d="M3.5 7V5a3 3 0 0 1 6 0v2" fill="none" stroke="var(--sub)" stroke-width="1.8"/></svg>';

// Change Network (S.chg) says first that the bridge leaves its network.
function chgLead() { return t('chgLead', {net: S.info.wifi_ssid || ''}); }
V.wifi = function () {
  var h = head(t('wifiTitle'), S.chg ? chgLead() : t(S.info.mode === 'setup' ? 'wifiLead' : 'wifiLost')) + '<div class="lh"><span>' + T('nearby') + '</span><button type="button" class="tl" data-a="scan"' +
    dis(S.scanning) + '>' + T('rescan') + '</button></div><div class="card t0">';
  var nets = S.nets || [];
  if (S.scanning) h += wait(t('scanning'));
  else if (!nets.length) h += '<div class="wait">' + T('noNets') + '</div>';
  else nets.forEach(function (n, i) {
    var lvl = Math.max(1, Math.min(3, n.level || 1));
    h += '<button type="button" class="r net" data-a="pick" data-v="' + i + '"><span class="tx el"' +
      langAttr(n.ssid) + '>' + esc(n.ssid) + '</span>' + (n.secure ? LOCK.replace('%', T('secured')) : '') + bars(lvl) + CHEV + '</button>';
  });
  // A hidden network, or one the scan missed.
  return h + link(t('otherWifi'), 'pick', -1) + '</div><div class="box">' + T('wifiTip') + '</div>';
};
A.pick = function (i) {
  var n = (S.nets || [])[+i] || {secure: 1};
  S.other = i < 0;
  S.ssid = n.ssid;
  S.secure = !!n.secure;
  S.v.pw = '';
  if (n.secure) { go('pw'); S.focusId = S.other ? 'ssid' : 'pw'; } else go('connecting');
};

// ---- pw ------------------------------------------------------------------

// Other Network asks for the name too, 1 to 32 bytes; its password may
// stay empty for an open network.
V.pw = function () {
  var o = S.other, n = encodeURIComponent(S.v.ssid || '').replace(/%../g, '.').length, p = (S.v.pw || '').length;
  return head(o ? t('otherTitle') : t('pwTitle', {net: S.ssid}), t('pwLead')) + '<form class="col" data-f="join">' +
    (o ? '<div class="pw"><label for="ssid">' + T('ssidLbl') + '</label>' + inp('ssid', {max: 32}) + '</div>' : '') +
    pwField('pw', t('pwLabel'), 'current-password', o && t('pwOpen')) +
    btn(t('connect'), null, {type: 'submit', cls: 'm16', off: p < 8 && !(o && !p) || o && (!n || n > 32)}) + '</form>';
};
A.join = function () {
  if (S.other) { S.ssid = S.v.ssid; S.secure = !!S.v.pw; }
  go('connecting');
};

// ---- connecting ------------------------------------------------------------

ENTER.connecting = function (resume) {
  S.wifi = {phase: 'joining', ssid: S.ssid};
  S.connFails = 0;
  S.connAt = Date.now();
  clearTimeout(S.connNext);
  S.connNext = 0;
  if (!resume) {
    api('POST', '/api/wifi/connect', {ssid: S.ssid, password: S.secure ? S.v.pw || '' : ''}).then(function (r) {
      if (!r.ok && r.status) { fail(r); go(S.secure ? 'pw' : 'wifi'); }
    });
  }
};
POLL.connecting = [1000, 1000, function () {
  return api('GET', '/api/wifi/status', undefined, {timeout: 4000}).then(function (r) {
    if (!r.ok) { S.connFails++; return; }
    S.connFails = 0;
    wifiState(r.data);
  });
}];
EV.wifi = function (m) { if (S.scr === 'connecting') wifiState(m); };

// The hotspot may hop channel while the bridge joins, so a failed request
// only means "keep asking". A result counts once the join had time to start.
function wifiState(d) {
  // Before a change of network starts, the bridge still reports the old one.
  if (!d || d.phase === 'idle' || S.connNext || d.ssid && d.ssid !== S.ssid) return;
  var end = d.phase === 'joined' || d.phase === 'failed';
  if (end && Date.now() - S.connAt < 1500) return;
  for (var k in d) if (d[k] != null || k === 'error') S.wifi[k] = d[k];
  if (d.phase === 'joined') S.connNext = setTimeout(function () { S.connNext = 0; go('joined'); }, 900);
  else if (d.phase === 'failed') S.connNext = setTimeout(function () { S.connNext = 0; go('error'); }, 1500);
}

V.connecting = function () {
  var w = S.wifi, ph = w.phase, e = w.error;
  var r1 = ph === 'failed' ? (e === 'no_ip' ? 'done' : 'fail') : ph === 'dhcp' || ph === 'joined' ? 'done' : 'active';
  var r2 = ph === 'joined' ? 'done' : ph === 'dhcp' ? 'active' : ph === 'failed' && e === 'no_ip' ? 'fail' : 'todo';
  var rows = [[r1, t('conn1', {net: S.ssid}), t('conn1Sub')], [r2, t('conn2'), t('conn2Sub')]];
  var h = '<div class="hero bare">' + spin(64) + '</div><h1>' + T('connTitle') + '</h1><p class="lead">' + esc(S.chg ? chgLead() : t('connLead')) + '</p><div class="card m24">';
  rows.forEach(function (r) {
    h += '<div class="r"><span class="mk">' + mark(r[0]) + '</span><span class="tx"><span class="t1' +
      (r[0] === 'fail' ? ' bad' : '') + '">' + esc(r[1]) + '</span><span class="t2">' + esc(r[2]) + '</span></span></div>';
  });
  h += '</div>';
  if (S.connFails > 4) h += '<p class="note ctr">' + (S.chg ? T('chgLost', {net: S.ssid, host: S.info.hostname || ''}) : T('connLost', {ap: S.info.hotspot || ''})) + '</p>';
  return h;
};

// ---- error -----------------------------------------------------------------

V.error = function () {
  var e = S.wifi.error;
  if (e !== 'not_found' && e !== 'no_ip') e = 'wrong_password';
  var x = tl('ew.' + e, {net: S.ssid});
  var h = '<div class="hero badc">' + ic('bang', 36) + '</div><h1>' + esc(x[0]) + '</h1><p class="lead">' + esc(x[1]) + '</p>' +
    '<div class="card tips m24"><div class="h">' + T('tryThis') + '</div>';
  for (var i = 3; i < x.length; i++) h += '<div>' + esc(x[i]) + '</div>';
  return h + '</div><div class="grow"></div>' + btn(x[2], 'retry', {v: e}) + btn(t('otherNet'), 'otherNet', {cls: 'b3'});
};
A.retry = function (e) {
  if (e === 'no_ip') go('connecting');
  else if (e === 'not_found') go('wifi');
  else { go(S.secure ? 'pw' : 'wifi'); S.focusId = 'pw'; }
};
A.otherNet = function () { go('wifi'); };

// ---- joined ----------------------------------------------------------------

ENTER.joined = function () {
  if (S.info.mode !== 'setup') return;
  api('GET', '/api/wifi/status').then(function (r) { if (r.ok) S.wifi = r.data; });
};
function joinedAt() {
  var w = S.wifi || {}, i = S.info;
  return {ip: w.ip || i.ip, host: w.hostname || i.hostname, net: w.ssid || i.wifi_ssid || S.ssid || ''};
}
// The page moves to the bridge's home address once the bridge says this
// phone reaches it from the home network, not through the hotspot. No
// custom header, so the cross-origin request needs no preflight.
POLL.joined = [2000, 2000, function () {
  var a = joinedAt();
  if (!a.ip) return Promise.resolve();
  return reach('http://' + a.ip).then(function (d) { if (d && d.via === 'home') location.href = 'http://' + a.ip + '/'; });
}];

V.joined = function () {
  var a = joinedAt(), set = S.info.mode !== 'setup' && !S.chg;
  var h = '<div class="hero okc">' + ic('check', 40) + '</div><h1>' + (set ? T('joinedSetTitle') : T('joinedTitle', {net: a.net})) + '</h1>' +
    '<p class="lead">' + T('joinedLead') + '</p>';
  if (a.ip) {
    h += '<a class="addr" href="http://' + esc(a.ip) + '/">http://' + esc(a.ip) + (a.host ? '<small>' + T('joinedAlt', {host: a.host}) + '</small>' : '') + '</a>';
  }
  h += steps([t('joinedStep1', {net: a.net}), t('joinedStep2')]) +
    '<div class="live">' + spin(16) + '<span>' + T('joinedWait', {net: a.net}) + '</span></div>' +
    (S.chg ? '' : '<p class="note">' + T('joinedKeep') + '</p>') + '<div class="grow"></div>';
  if (!set) h += btn(t('otherNet'), 'otherNet', {cls: 'b3'});
  return h;
};

// ---- discover (and Add Devices) ------------------------------------------------

// What the last finished search found, kept in the browser per bridge, so
// the list shows at once on a reload; each row is marked as being checked
// until the search the page runs finishes, and then the bridge's answer
// replaces the list (user's request, 2026-12-21).
var DISC_KEEP_MS = 7 * 864e5;
function discKey() { return 'kbDisc.' + (S.info.bridge_id || ''); }
function discCacheRead() {
  try {
    var o = JSON.parse(localStorage.getItem(discKey()) || 'null');
    return o && o.c && o.c.length && Date.now() - o.t < DISC_KEEP_MS ? o.c : null;
  } catch (e) { return null; }
}
function discCacheSave(list) {
  var j = JSON.stringify(list);
  if (j === S.discSaved) return;
  S.discSaved = j;
  try { localStorage.setItem(discKey(), '{"t":' + Date.now() + ',"c":' + j + '}'); } catch (e) { /* private mode, full */ }
}
// The bridge's list is final: keep it, unless it is empty only because the
// bridge forgot an earlier search (15 minutes after it) and none ran since.
function discSettle(d) {
  var list = d.candidates || [], ran = S.discRunSeen;
  S.discSettled = true;
  S.discRunSeen = false;
  if (!list.length && !ran) return;
  S.discPrev = list;
  discCacheSave(list);
}
function cands() {
  var fresh = S.disc && S.disc.candidates || [];
  if (!S.discPrev || S.discSettled) return fresh;
  var have = {};
  fresh.forEach(function (c) { have[c.id] = 1; });
  return fresh.concat(S.discPrev.filter(function (c) { return !have[c.id]; }).map(function (c) {
    var o = {};
    for (var k in c) o[k] = c[k];
    o.stale = true;
    return o;
  }));
}
function cand(id) {
  var l = cands();
  for (var i = 0; i < l.length; i++) if (l[i].id === id) return l[i];
  return null;
}
function selectable(c) { return !c.stale && !c.added && (c.status === 'ready' || !!c.credential_ok); }
function isSel(c) { return selectable(c) && S.sel[c.id] !== false; }

function loadDisc() {
  return api('GET', '/api/units/discovered').then(function (r) {
    if (r.ok) {
      var had = S.disc && !S.disc.running && (S.disc.candidates || []).length, d = r.data;
      S.disc = d;
      if (d.running) S.discRunSeen = true;
      probeSeen();
      // The bridge forgets a list nobody has read for a while (a phone put
      // away and picked up again): search again, over the rows shown.
      if (had && S.discReady && !S.discRunSeen && !d.candidates.length && !d.probe) {
        S.discSettled = false;
        startDisc();
        return;
      }
      if (S.discReady && !S.discPosting && !r.data.running) discSettle(r.data);
    }
  });
}
function startDisc() {
  S.discRan = true;
  S.disc = S.disc || {candidates: []};
  S.disc.running = S.discRunSeen = true;
  S.discPosting = true;
  return api('POST', '/api/units/discover').then(function (r) {
    S.discPosting = false;
    if (!r.ok && r.status && r.status !== 409) { S.disc.running = false; fail(r); }
  });
}
ENTER.discover = ENTER.add = function () {
  if (S.scr === 'discover') putScreen('discover');
  S.discReady = S.discSettled = false;
  S.discPrev = S.discPrev || discCacheRead();
  loadDisc().then(function () {
    var fresh = S.disc.candidates || [];
    if (S.scr === 'add' || !S.discRan || !fresh.length) { if (!S.disc.running) startDisc(); }
    S.discReady = true;
    if (!S.disc.running) discSettle(S.disc);
    R();
  });
};
POLL.discover = POLL.add = [function () { return S.disc.running || probing() ? 1500 : 6000; }, 1500, loadDisc];
EV.discovery = function (m) {
  var shown = S.scr === 'discover' || S.scr === 'add' || S.scr === 'done' || devsOpen();
  // A list on screen goes on looking until the read below brings what the
  // search ended with: until then it would say that nothing was found.
  if (S.disc && (m.running || !shown)) S.disc.running = !!m.running;
  if (m.running) S.discRunSeen = true;
  if (shown) discNews();
};
// A search tells of each device it finds, many at once: one read at a time,
// and one more for what came meanwhile.
var discBusy = false, discMore = false;
function discNews() {
  if (discBusy) { discMore = true; return; }
  discBusy = true;
  loadDisc().then(function () {
    discBusy = false;
    if (discMore) { discMore = false; discNews(); }
    R();
  });
}
EV.account = function (m) {
  // Each change tells of every account, so most of them say nothing new.
  var g = integration(m.integration);
  if (g && g.account) {
    if (g.account.state === m.state) return;
    g.account.state = m.state;
  }
  if (m.state === 'connected' || m.state === 'none') refreshInfo();
};
function refreshInfo() {
  return api('GET', '/api/info', undefined, {quiet: 1}).then(function (r) { if (r.ok) setInfo(r.data); R(); });
}

// Devices are grouped by how the bridge reaches them, not by brand (user's
// request, 2026-12-21): what answered on the network in one list, then each
// signed-in account with its devices, then one card to sign in to another
// app's account. Brands nobody uses take no room, however many the image
// has (docs/setup-flow.md#discover).
function viaAcct(c) {
  var g = integration(c.integration), a = g && g.account;
  return !!a && (a.state || 'none') !== 'none' && !(c.credential && c.credential.type === 'account');
}
function intOrder(id) {
  var l = integrations();
  for (var i = 0; i < l.length; i++) if (l[i].id === id) return i;
  return l.length;
}
// What can be added first, then what needs a key or a sign-in, what is
// added, and what can't be used; brands in /api/info order within each.
function rank(c) { return selectable(c) ? 0 : c.added ? 2 : c.status === 'unsupported' ? 3 : 1; }
function sorted(list) {
  return list.map(function (c, i) { return [rank(c), intOrder(c.integration), i, c]; })
    .sort(function (a, b) { return a[0] - b[0] || a[1] - b[1] || a[2] - b[2]; }).map(function (x) { return x[3]; });
}
// n skeleton rows (2 when not given) while a list loads.
function skel(label, n) {
  var r = '<div class="r sk" aria-hidden="true"><span class="tile"></span><span class="tx"><i></i><i></i></span></div>';
  return '<div role="status" aria-label="' + esc(label) + '">' + new Array((n || 2) + 1).join(r) + '</div>';
}
function noteRow(text, cls) { return '<div class="r"><span class="tx t2' + (cls ? ' ' + cls : '') + '">' + esc(text) + '</span></div>'; }
// An account whose device list came back empty; a brand may say where its
// devices come from.
function acctNone(id) {
  var k = 'acctNone.' + id;
  return t(k in BASE ? k : 'acctNone');
}
function acctIds(st) {
  return integrations().filter(function (g) { return g.account && (st ? (g.account.state || 'none') === st : true); });
}

// Everything found on the network, every brand in one list.
function netCard(list, run, m) {
  // Not .map(candRow): map's index and array would land in inAcct and bare.
  var rows = sorted(list).map(function (c) { return candRow(c); }).join('');
  // A search that failed is not one that found nothing.
  var bad = run ? [] : integrations().filter(function (g) {
    return (!g.account || (g.account.state || 'none') === 'none') && S.disc && (S.disc.failed || []).indexOf(g.id) >= 0;
  });
  if (run) rows += skel(t(m ? 'findingTextAny' : 'findingText'), list.length ? 1 : 2);
  else if (bad.length) {
    rows += '<div class="r"><span class="tx bad">' + T('searchFail', {brand: bad.map(function (g) { return g.brand; }).join(t('listSep'))}) +
      '</span><button type="button" class="pill" data-a="disc">' + T('searchAgain') + '</button></div>';
  } else if (!list.length) rows += noteRow(t('noneHere'));
  if (integrations().some(function (g) { return g.probe; })) rows += link(t('probeOpen'), 'probe', '', '', ic('plus', 22));
  return card(rows, 't0');
}
// A signed-in account: its name heads its devices; tapping it offers sign-out.
function acctSection(g, list, run) {
  var a = g.account, st = a.state, rows = '';
  var sub = st === 'connecting' ? t('acctConnecting') : st === 'error' ? t('acctError') : t('acctAs', {user: a.user || ''});
  var h = '<section class="sec"><button type="button" class="sh shb" data-a="acct" data-v="' + esc(g.id) + '">' + mono(g.brand) +
    '<span class="tx"><span class="t1">' + esc(g.brand) + '</span><span class="t2' + (st === 'error' ? ' bad' : '') + '">' + esc(sub) + '</span></span>' +
    (st === 'connecting' ? spin(20) : CHEV) + '</button>';
  if (st === 'error') {
    rows += '<div class="r"><span class="tx bad">' + T('acctError') + '</span>' +
      '<button type="button" class="pill" data-a="acct" data-v="' + esc(g.id) + '">' + T('acctAgain') + '</button></div>';
  }
  rows += sorted(list).map(function (c) { return candRow(c, true); }).join('');
  if (!list.length && st === 'connected') {
    // "No devices on this account" only for a list that was read and came back empty.
    var failed = S.disc && (S.disc.failed || []).indexOf(g.id) >= 0;
    rows += run ? skel(t('findingTextAny')) : failed ?
      '<div class="r"><span class="tx bad">' + T('acctListFail', {brand: g.brand}) + '</span>' +
        '<button type="button" class="pill" data-a="disc">' + T('searchAgain') + '</button></div>' : noteRow(acctNone(g.id));
  }
  return h + (rows ? card(rows, 't0') : '') + '</section>';
}
// One way in to every account not signed in, however many brands there are.
function acctAddCard() {
  var none = acctIds('none');
  if (!none.length) return '';
  var one = none.length === 1 && acctIds().length === 1 ? none[0] : null;
  return card('<div class="r addacct"><span class="tile">' + ic('cloud', 24) + '</span><span class="tx"><span class="t1">' +
    T(one ? 'acctName' : 'acctAddT', {brand: one ? one.brand : ''}) + '</span><span class="t2">' +
    T(one ? 'acctHint' : 'acctAddL', {brand: one ? one.brand : ''}) + '</span></span>' +
    '<button type="button" class="pill" data-a="' + (one ? 'acct' : 'acctPick') + '"' + (one ? ' data-v="' + esc(one.id) + '"' : '') + '>' +
    T('signIn') + '</button></div>', 'mt');
}

V.discover = V.add = function () {
  var c = cands(), m = multi(), run = S.disc && S.disc.running, adding = S.scr === 'add';
  var title = adding ? t('addTitle') : run ? t(m ? 'discFindingAny' : 'discFinding') : tn(m ? 'foundAny' : 'found', c.length);
  var lead = adding || !S.info.wifi_ssid ? t('addLead') : t('discLead', {net: S.info.wifi_ssid});
  if (S.info.edition === 'reduced') lead += ' ' + t('discReduced');
  var net = c.filter(function (x) { return !viaAcct(x); });
  var h = head(title, lead) +
    '<div class="lh"><span>' + T('srcLocal') + '</span><button type="button" class="tl" data-a="disc"' + dis(run) + '>' +
    (run ? spin(16) + ' ' : '') + T('searchAgain') + '</button></div>' + netCard(net, run, m);
  integrations().forEach(function (g) {
    if (g.account && (g.account.state || 'none') !== 'none') {
      h += acctSection(g, c.filter(function (x) { return x.integration === g.id && viaAcct(x); }), run);
    }
  });
  h += acctAddCard();
  if (!c.length && !run) h += '<p class="note">' + T(m ? 'noneFoundAny' : 'noneFound') + '</p>';
  var n = c.filter(isSel).length, anyAdded = c.some(function (x) { return x.added; });
  var label = n ? tn(m ? 'addAny' : 'add', n) : anyAdded && !adding ? t('cont') : t('pickOne');
  // Setup never depends on a device: one may be off, unsupported or not
  // there yet, and Settings, updates included, open only after setup.
  return h + '<div class="grow"></div><div class="dock">' + btn(label, 'addUnits', {off: (!n && (adding || !anyAdded)) || S.busy.add}) +
    (adding || anyAdded ? '' : btn(t('addLater'), 'addLater', {cls: 'b3', off: S.busy.add})) + '</div>';
};

// A device without a local interface. The accounts of the same maker that
// may reach it are named: a brand that begins with this one's name and
// controls its devices through a cloud.
function cloudOnly(id) {
  var own = (integration(id) || {}).brand + ' ';
  var l = integrations().filter(function (x) { return x.account && x.account.cloud && x.brand.indexOf(own) === 0; });
  return l.length ? T('cloudOnly.by', {brands: l.map(function (x) { return x.brand; }).join(t('listSep'))}) : T('cloudOnly');
}

// A device: its own name, then (with several brands) the brand, its
// protocol and address. One that needs its brand's account offers that
// sign-in in place, except in a sheet (bare), which can't open another.
function candRow(c, inAcct, bare) {
  var unsup = c.status === 'unsupported', cr = c.credential || {}, pw = cr.type === 'password', ac = cr.type === 'account';
  var needKey = c.status === 'needs_credential' && !c.credential_ok && !c.added;
  var g = integration(c.integration) || {brand: c.brand};
  var b = multi() && !inAcct ? g.brand || c.brand : '';
  var meta = join([b, c.product, c.protocol !== b ? c.protocol : '', c.ip]);
  var h = '<div class="r' + (unsup || c.stale ? ' dim' : '') + '"><span class="tile">' + kindIcon(c.kind, 24, c.integration) + '</span><span class="tx">' +
    '<span class="t1 el"' + langAttr(c.name) + '>' + esc(c.name) + '</span><span class="t2">' + esc(meta) + cloudMark(c.cloud) + '</span>';
  if (c.added) h += '<span class="bdg bo">' + T('added') + '</span>';
  else if (needKey) h += '<span class="bdg bw">' + T(ac ? 'needAcct' : pw ? 'needPw' : 'needKey', {brand: g.brand || ''}) + '</span>';
  else if (c.credential_ok) h += '<span class="bdg bo">' + T(pw ? 'pwOk' : 'keyOk') + '</span>';
  if (unsup) h += '<span class="t2">' + (c.reason === 'cloud_only' ? cloudOnly(c.integration) : T(c.reason === 'needs_full' ? 'needsFull' : c.reason === 'tls' ? 'cantSecure' : c.reason === 'not_on_account' ? 'notOnAcct' : c.reason === 'offline' ? 'candOff' : 'cantUse')) + '</span>';
  else if (platHides(c.kind)) h += '<span class="t2 warn">' + T('hideRow', {platform: t('pn.' + S.info.platform)}) + '</span>';
  h += '</span>';
  if (needKey) {
    if (!bare) h += ac ? '<button type="button" class="pill" data-a="acct" data-again="1" data-v="' + esc(c.integration) + '">' + T('signIn') + '</button>' :
      '<button type="button" class="pill" data-a="key" data-v="' + esc(c.id) + '">' + T(pw ? 'enterPw' : 'enterKey') + '</button>';
  } else if (c.stale && !c.added) h += '<span class="pend" role="img" aria-label="' + esc(t('checking')) + '">' + spin(18) + '</span>';
  else if (selectable(c)) h += sw(isSel(c), 'sel', c.id, t('addAria', {name: c.name}));
  return h + '</div>';
}
A.sel = function (id) {
  var c = cand(id);
  if (c) S.sel[id] = !isSel(c);
};
A.disc = function () { startDisc(); };
// Without a device there is nothing to control, so nothing to pair yet.
A.addLater = function () { S.noDev = true; go('done'); };
A.addUnits = function () {
  var ids = cands().filter(isSel).map(function (c) { return c.id; }), scr = S.scr;
  var next = function () {
    // Left before the bridge answered: the screen stays.
    if (S.scr !== scr) toast(tn('addedToast', ids.length));
    else if (scr === 'add') { up('#status'); if (ids.length) toast(tn('addedToast', ids.length)); }
    else go(platOff() ? 'done' : 'pair');
  };
  if (!ids.length) return next();
  S.busy.add = true;
  api('PUT', '/api/units', {ids: ids}).then(function (r) {
    S.busy.add = false;
    if (r.ok && r.data && r.data.error) addedSome(ids, r.data).then(R);
    else if (r.ok) next();
    else fail(r);
    R();
  });
};

// The bridge adds what it has room for and says how many, and why not all
// (d.error): the rest are no longer chosen, so the list can be left.
function addedSome(ids, d) {
  toast(t('addedSome', {added: tn('addedToast', d.added), why: errText({status: 200, error: d.error, data: d})}));
  S.toastUntil += 4000; // two sentences to read
  return loadDisc().then(function () {
    ids.forEach(function (id) { var c = cand(id); if (c && !c.added) S.sel[id] = false; });
  });
}

// ---- credential sheet ------------------------------------------------------------

function credOf(c) {
  var cr = c && c.credential || {type: 'digits', length: 13};
  return {dig: cr.type !== 'password', len: cr.length || (cr.type === 'password' ? 64 : 13)};
}
A.key = function (id) {
  S.v.kk = '';
  S.show.kk = false;
  S.sheet = {k: 'key', id: id};
  S.focusId = 'kk';
};
SHEETS.key = function (sh) {
  var c = cand(sh.id) || {name: ''}, cr = credOf(c), v = S.v.kk || '';
  var ready = cr.dig ? v.length === cr.len : v.length > 0;
  var err = sh.err ? '<span class="bad" id="kk-e" role="alert">' + esc(sh.err) + '</span>' : '<span></span>';
  return sheetHead(t(cr.dig ? 'keyTitle' : 'pwKeyTitle', {name: c.name}), cr.dig ? t('keyLead', {n: cr.len}) : t('pwKeyLead')) +
    '<form data-f="verify" class="col"><label class="lbl" for="kk">' + T(cr.dig ? 'keyLabel' : 'pwLabel') + '</label>' +
    inp('kk', cr.dig ? {cls: 'in key', mode: 'numeric', flt: 'd' + cr.len, ph: new Array(cr.len + 1).join('0'), bad: !!sh.err, desc: 'kk-e'}
      : {cls: 'in', pw: 1, max: cr.len, bad: !!sh.err, desc: 'kk-e'}) +
    '<div class="cnt">' + err + (cr.dig ? '<span>' + v.length + ' / ' + cr.len + '</span>' : '') + '</div>' +
    sheetBtns(sh.busy ? t('verifying') : t('verify'), null, {type: 'submit', off: !ready || sh.busy}) + '</form>';
};
A.verify = function () {
  var sh = S.sheet, id = sh.id, cr = credOf(cand(id));
  sh.busy = true;
  // The bridge gives the adapter up to 30 s to answer.
  api('POST', '/api/units/' + enc(id) + '/credential', {secret: S.v.kk || ''}, {timeout: 40000}).then(function (r) {
    sh.busy = false;
    if (r.ok) {
      var c = cand(id);
      if (c) c.credential_ok = true;
      delete S.sel[id];
      if (S.sheet === sh) S.sheet = null;
      loadDisc().then(R);
    } else {
      sh.err = r.error === 'credential_rejected' ? t(cr.dig ? 'keyErr' : 'keyErrPw') : r.error === 'unreachable' ? t('keyUnreach') : errText(r);
    }
    R();
  });
};

// ---- account sign-in ------------------------------------------------------------

// The accounts on Settings: those in use, and one row to sign in to
// another app's, however many brands the image has.
function accountRows() {
  var h = '', all = acctIds(), none = acctIds('none');
  if (!all.length) return '';
  all.forEach(function (g) {
    var st = g.account.state || 'none';
    if (st === 'none') return;
    var sub = st === 'connected' ? t('acctAs', {user: g.account.user || ''}) : st === 'connecting' ? t('acctConnecting') : t('acctError');
    h += '<button type="button" class="r" data-a="acct" data-v="' + esc(g.id) + '">' + mono(g.brand) + '<span class="tx">' +
      '<span class="t1">' + esc(g.brand) + '</span><span class="t2' + (st === 'error' ? ' bad' : '') + '">' +
      esc(sub) + '</span></span>' + (st === 'connecting' ? spin(20) : CHEV) + '</button>';
  });
  if (none.length) {
    var one = all.length === 1 ? none[0] : null;
    h += link(one ? t('signInTo', {brand: one.brand}) : t(none.length < all.length ? 'acctMore' : 'acctFirst'), one ? 'acct' : 'acctPick', one ? one.id : '', '', ic('plus', 22));
  }
  return '<div class="hd" id="accts" tabindex="-1">' + T('acctHd') + '</div>' + card(h, 't0');
}
// The way there from the devices on Status: some can't be added before
// their brand's account is signed in to. Names those in use.
function accountLink() {
  var all = acctIds(), used = all.filter(function (g) { return (g.account.state || 'none') !== 'none'; });
  return all.length ? card(navRow('cloud', t('acctHd'), 'accts', used.length ? used.map(function (g) { return g.brand; }).join(t('listSep')) : t('acctGo'))) : '';
}
A.accts = function () { navAt = 'accts'; nav('#settings'); };
// An account the bridge can no longer sign in to, shown above the units and
// opened from there. Several are one line that leads to their rows, so that
// the units stay in sight.
function accountAlerts() {
  var l = acctIds('error'), one = l.length === 1 ? l[0] : null;
  return l.length ? '<button type="button" class="alert w"' + attrs(one ? {'data-a': 'acct', 'data-v': one.id} : {'data-a': 'accts'}) +
    '><span class="warn">' + ic('cloud', 22) + '</span><span class="tx">' + (one ? T('acctAlert', {brand: one.brand}) : Tn('acctAlerts', l.length)) + '</span>' + CHEV + '</button>' : '';
}
// Which brand's account (user's wording, 2026-12-21): each row names the
// brand, with the app whose account it is under it, from the tables
// (app.<integration>), since the platform behind an app may not be the
// name people know (HOTAI Smart Home runs on Exosite).
A.acctPick = function () { S.sheet = {k: 'acctPick'}; };
SHEETS.acctPick = function () {
  var rows = acctIds().map(function (g) {
    var on = (g.account.state || 'none') !== 'none', app = 'app.' + g.id;
    return '<button type="button" class="r" data-a="acct" data-v="' + esc(g.id) + '" data-from="pick">' + mono(g.brand) + '<span class="tx">' +
      '<span class="t1">' + esc(g.brand) + '</span>' + (app in BASE && t(app) !== g.brand ? '<span class="t2">' + T('appOf', {app: t(app)}) + '</span>' : '') +
      (on ? '<span class="bdg bo">' + T('signedIn') + '</span>' : '') + '</span>' + CHEV + '</button>';
  }).join('');
  return sheetHead(t('pickTitle'), t('pickLead')) + card(rows, 't0 mt') +
    '<div class="row2">' + btn(t('closeBtn'), 'close', {cls: 'b2'}) + '</div>';
};
// One account per brand (user's decision, 2026-12-21). An account the
// bridge keeps but can't reach opens with its user filled in, to sign in
// again after a password change, and can be signed out from there.
// The country or region an account was registered in, for a service that
// asks (Dyson): the one it was signed in with, else this browser's, else
// none yet, so the person picks it.
function regionGuess(a) {
  var list = a.regions || [], ls = navigator.languages || [navigator.language || ''];
  if (a.region && list.indexOf(a.region) >= 0) return a.region;
  for (var i = 0; i < ls.length; i++) {
    var m = /-([A-Za-z]{2})(?:-|$)/.exec(ls[i] || ''), r = m && m[1].toUpperCase();
    if (r && list.indexOf(r) >= 0) return r;
  }
  return '';
}
// The service's codes, each named in the page's language by the browser
// and sorted by that name; the code itself where the browser can't.
function regionOpts(list, cur) {
  var lang = LANGS[S.lang].html, dn = null;
  try { dn = new Intl.DisplayNames([lang], {type: 'region'}); } catch (e) { dn = null; }
  var items = list.map(function (c) {
    var n = c;
    try { n = (dn && dn.of(c)) || c; } catch (e) { n = c; }
    return [c, n];
  });
  items.sort(function (x, y) { return x[1].localeCompare(y[1], lang); });
  return '<option value="" disabled' + (cur ? '' : ' selected') + '>' + T('acctRegionPick') + '</option>' + items.map(function (x) {
    return '<option value="' + esc(x[0]) + '"' + (x[0] === cur ? ' selected' : '') + '>' + esc(x[1]) + '</option>';
  }).join('');
}
A.acct = function (id, el) {
  var g = integration(id), a = g.account || {};
  S.v.acr = a.regions ? regionGuess(a) : '';
  S.v.acu = a.state && a.state !== 'none' && a.user || '';
  S.v.acp = '';
  S.v.acc = '';
  S.show.acp = false;
  var has = function (n) { return !!(el && el.getAttribute && el.getAttribute(n)); };
  // again: a device that needs a new sign-in opened it, so it shows the
  // form even while the account counts as connected (Dyson's always does).
  S.sheet = {k: 'acct', id: id, back: has('data-from'), again: has('data-again')};
  if (a.link) lkOpen(S.sheet, a);
  else if (a.state !== 'connected' || S.sheet.again) S.focusId = S.v.acu ? 'acp' : 'acu';
  // The count of devices a sign-out removes comes with /api/info, which
  // adding or removing units doesn't refresh.
  else refreshInfo();
};
A.acctBack = function () { A.acctPick(); };
A.acctStep1 = function () { var sh = S.sheet; sh.step = null; sh.err = null; sh.bad = false; S.focusId = 'acp'; };
A.acctRe = function () { S.sheet.again = true; S.focusId = 'acp'; };
A.acctOutAsk = function () { S.sheet.out = true; S.sheet.err = null; };
A.acctOutBack = function () { S.sheet.out = false; };
function acctBtns(label, o, sh) {
  return '<div class="row2">' + btn(t(sh.back ? 'back' : 'cancel'), sh.back ? 'acctBack' : 'close', {cls: 'b2'}) + btn(label, null, o) + '</div>';
}
SHEETS.acct = function (sh) {
  var g = integration(sh.id) || {account: {}}, a = g.account || {}, ul = a.user_label, tip = 'acctTip.' + sh.id;
  var kept = a.state && a.state !== 'none' && a.user;
  if (sh.step === 'devs') return devsView(sh, g);
  if (a.link && !sh.out) return lkView(sh, g);
  if (a.state === 'connected' && a.keeps_password === false && !sh.busy && !sh.again && !sh.out) {
    // An account that keeps no password can't renew by itself what its
    // devices need (a new device, a changed password): it offers a new
    // sign-in first, and signing out behind it.
    return sheetHead(t('acctName', {brand: g.brand}), t('acctAs', {user: a.user || ''})) +
      (sh.back ? '<p class="note">' + T('acctOne', {brand: g.brand}) + '</p>' : '') + '<p class="note">' + T('acctReLead', {brand: g.brand}) + '</p>' +
      '<div class="row2">' + btn(t(sh.back ? 'back' : 'cancel'), sh.back ? 'acctBack' : 'close', {cls: 'b2'}) + btn(t('acctAgain'), 'acctRe') + '</div>' +
      '<button type="button" class="tl ctr" data-a="acctOutAsk">' + T('acctOutOf', {user: a.user || ''}) + '</button>';
  }
  if ((a.state === 'connected' && !sh.busy && !sh.again) || sh.out) {
    // Signing out takes the account's devices off the bridge and the home
    // app. Opened from the picker, it says why there is no sign-in here.
    var app = t(S.info.platform === 'matter' ? 'appMt' : 'appHk'), n = (g.account && g.account.units != null ? g.account.units : g.units) || 0;
    return sheetHead(t('acctOutTitle', {brand: g.brand}), t('acctAs', {user: a.user || ''})) +
      (sh.back && !sh.out ? '<p class="note">' + T('acctOne', {brand: g.brand}) + '</p>' : '') +
      '<p class="note">' + Tn(platOff() && n ? 'acctOutOff' : 'acctOutLead', n, {brand: g.brand, app: app}) + '</p>' +
      (sh.out || sh.back ? '<div class="row2">' + btn(t('back'), sh.out ? 'acctOutBack' : 'acctBack', {cls: 'b2'}) +
        btn(t('acctOut'), 'acctOut', {cls: 'bred', off: sh.busy}) + '</div>' : sheetBtns(t('acctOut'), 'acctOut', {cls: 'bred', off: sh.busy}));
  }
  if (sh.step === 'code') {
    // The second step of a sign-in that takes a code.
    var cv = (S.v.acc || '').trim();
    return sheetHead(t('codeTitle'), t(sh.from === 'app' ? 'codeLeadApp' : sh.from === 'sms' ? 'codeLeadSms' : 'codeLead', {brand: g.brand, user: S.v.acu || ''})) + '<form data-f="acctIn" class="col">' +
      '<label class="lbl" for="acc">' + T('codeLabel') + '</label>' +
      inp('acc', {cls: 'in key', mode: 'numeric', ac: 'one-time-code', max: 12, bad: sh.bad}) + errLine(sh.err) +
      '<div class="row2">' + btn(t('back'), 'acctStep1', {cls: 'b2'}) +
      btn(sh.busy ? t('signingIn') : t('signIn'), null, {type: 'submit', off: !cv || sh.busy}) + '</div>' +
      // An authenticator app makes its codes by itself: nothing to send.
      (sh.from === 'app' ? '' : '<button type="button" class="tl ctr" data-a="acctResend"' + dis(sh.busy) + '>' + T('codeAgain') + '</button>') + '</form>';
  }
  var ready = (S.v.acu || '').length && (S.v.acp || '').length && (!a.regions || S.v.acr);
  var lead = 'acctLead.' + sh.id;
  return sheetHead(t('acctTitle', {brand: g.brand}), t(lead in BASE ? lead : a.cloud ? 'acctLeadCloud' : 'acctLead', {brand: g.brand})) + '<form data-f="acctIn" class="col">' +
    (a.regions ? '<label class="lbl" for="acr">' + T('acctRegion') + '</label><select id="acr" class="in" data-i="v" autocomplete="country">' +
      regionOpts(a.regions, S.v.acr) + '</select>' : '') +
    '<label class="lbl" for="acu">' + T(ul === 'email' ? 'acctEmail' : ul === 'phone' ? 'acctPhone' : ul === 'email_phone' ? 'acctEmailPhone' : 'acctUser') + '</label>' +
    inp('acu', {cls: 'in', type: ul === 'email' ? 'email' : ul === 'phone' ? 'tel' : 'text', ac: 'username', bad: sh.bad}) +
    '<label class="lbl" for="acp">' + T('pwLabel') + '</label>' + inp('acp', {cls: 'in', pw: 1, ac: 'current-password', bad: sh.bad}) +
    errLine(sh.err) + acctBtns(sh.busy ? t(a.code ? 'codeSending' : 'signingIn') : t(a.code ? 'cont' : 'signIn'), {type: 'submit', off: !ready || sh.busy}, sh) +
    '<p class="note priv">' + ic('lock', 16) + '<span>' + T(a.keeps_password === false ? 'acctPrivTok' : 'acctPriv', {brand: g.brand}) + '</span></p>' +
    (tip in BASE ? '<div class="box">' + T(tip) + '</div>' : '') +
    (kept ? '<button type="button" class="tl ctr" data-a="acctOutAsk"' + dis(sh.busy) + '>' + T('acctOutOf', {user: a.user}) + '</button>' : '') + '</form>';
};
// Signing in or out changes the brand's section and its devices.
function acctChanged() {
  refreshInfo().then(function () { return S.scr === 'discover' || S.scr === 'add' ? loadDisc() : null; }).then(R);
}
// Why a sign-in failed, apart from what was typed.
function acctErr(r, g) {
  var k = {unreachable: 'acctUnreach', account_terms: 'acctTerms', account_locked: 'acctLocked', too_many_codes: 'codeTooMany', other_account: 'acctOther'}[r.error];
  return k ? t(k, {brand: g.brand, user: (g.account || {}).user || ''}) : errText(r);
}
A.acctResend = function () { var sh = S.sheet; sh.step = null; S.v.acc = ''; A.acctIn(); };
A.acctIn = function () {
  var sh = S.sheet, g = integration(sh.id), code = sh.step === 'code' ? (S.v.acc || '').replace(/\s+/g, '') : '';
  sh.busy = true;
  sh.err = null;
  var body = {user: S.v.acu, password: S.v.acp};
  if (code) body.code = code;
  if ((g.account || {}).regions) body.region = S.v.acr;
  // The bridge gives the vendor's cloud up to 45 s to sign in.
  api('POST', '/api/accounts/' + enc(sh.id), body, {timeout: 55000}).then(function (r) {
    sh.busy = false;
    if (r.ok && r.data && r.data.step === 'code') {
      // The service emailed or texted a code, or wants the one an
      // authenticator app shows: the sheet asks for it.
      sh.step = 'code';
      sh.from = r.data.from;
      sh.bad = false;
      S.v.acc = '';
      S.focusId = 'acc';
    } else if (r.ok) {
      S.v.acp = '';
      S.v.acc = '';
      refreshInfo();
      if (S.sheet === sh) {
        sh.step = 'devs';
        sh.bad = false;
        sh.user = S.v.acu;
        S.focusId = 'sh-t';
        devsPoll(sh);
      } else {
        acctChanged();
        toast(t('acctOk', {brand: g.brand}));
      }
    } else {
      // Only a rejected account marks the fields: the other errors aren't about what was typed.
      sh.bad = r.error === 'account_rejected';
      sh.err = sh.bad ? t(!code ? (body.region ? 'acctRejectedRegion' : 'acctRejected') : (g.account || {}).code ? 'codeRejected' : 'codeWrong', {brand: g.brand}) :
        r.error === 'code_expired' ? t(sh.from === 'app' ? 'codeStale' : 'codeExpired') : acctErr(r, g);
    }
    R();
  });
};
A.acctOut = function () {
  var sh = S.sheet;
  sh.busy = true;
  api('DELETE', '/api/accounts/' + enc(sh.id)).then(function (r) {
    sh.busy = false;
    if (r.ok) {
      S.sheet = null;
      acctChanged();
      toast(t('acctOut'));
    } else fail(r);
    R();
  });
};

// ---- after a sign-in: the account's devices ------------------------------------

// The sign-in sheet's last step lists the devices on the account and offers
// to add them (user's request, 2026-12-21), wherever the sign-in started.
// The bridge starts looking for them before it answers the sign-in.
function acctDevs(id) { return sorted(cands().filter(function (c) { return c.integration === id; })); }
function devsOpen() { var sh = S.sheet; return !!sh && sh.k === 'acct' && sh.step === 'devs'; }
// The sheet reads the list itself, since most screens under it don't, and
// keeps reading while the search runs, also without the WebSocket.
function devsPoll(sh) {
  if (S.sheet !== sh || sh.step !== 'devs') return;
  api('GET', '/api/units/discovered').then(function (r) {
    if (r.ok) { S.disc = r.data; sh.loaded = true; }
    R();
    if (!sh.loaded || S.disc.running) setTimeout(function () { devsPoll(sh); }, 1500);
    // The region the bridge found the devices in.
    else if (S.v.lkr === '') refreshInfo().then(function () { S.v.lkr = ((integration(sh.id) || {}).account || {}).region || ''; R(); });
  });
}
function devsView(sh, g) {
  var a = g.account || {}, list = acctDevs(sh.id), run = !sh.loaded || !!S.disc.running, v = {brand: g.brand, user: sh.user || a.user || ''};
  var failed = !run && (S.disc.failed || []).indexOf(sh.id) >= 0, n = list.filter(isSel).length;
  var can = list.some(selectable), added = list.some(function (c) { return c.added; });
  var lead = can ? 'acctDevsL' : run ? 'acctDevsWait' : added ? 'acctDevsAll' : 'acctDevsIn';
  var rows = list.map(function (c) { return candRow(c, true, true); }).join('');
  if (run) rows += skel(t('acctDevsWait', v), list.length ? 1 : 2);
  else if (!list.length) {
    rows += failed ? '<div class="r"><span class="tx bad">' + T('acctListFail', v) + '</span>' +
      '<button type="button" class="pill" data-a="devsAgain">' + T('searchAgain') + '</button></div>' :
      noteRow(acctNone(sh.id));
  }
  // Something to add, or still looking: "Not Now" and "Add". Otherwise
  // the sheet has said all it can, and one button ends it.
  var bar = can || run ? btn(t('notNow'), 'close', {cls: 'b2'}) +
    btn(n ? tn('addAny', n) : t(can ? 'pickOne' : 'addDevices'), 'acctAdd', {off: !n || sh.busy}) :
    // Another region, or a device just added in the app: look once more.
    a.link && !list.length ? btn(t('closeBtn'), 'close', {cls: 'b2'}) + btn(t('searchAgain'), 'devsAgain') : btn(t('doneBtn'), 'close');
  return '<div class="okm" aria-hidden="true">' + mono(g.brand) + '<span class="okb">' + ic('tick', 12) + '</span></div>' +
    '<h2 id="sh-t">' + T('acctDevsT', v) + '</h2><p class="lead" aria-live="polite">' + T(lead, v) + '</p>' +
    (a.link && a.regions ? lkRow(a, run) : '') + card(rows, 't0 mt') +
    (('acctOnly.' + sh.id) in BASE ? '<p class="note">' + T('acctOnly.' + sh.id) + '</p>' : '') +
    errLine(sh.err) + '<div class="row2 sbar">' + bar + '</div>';
}
A.devsAgain = function () {
  var sh = S.sheet;
  sh.loaded = false;
  startDisc().then(function () { devsPoll(sh); });
};
A.acctAdd = function () {
  var sh = S.sheet, ids = acctDevs(sh.id).filter(isSel).map(function (c) { return c.id; });
  if (!ids.length) return;
  sh.busy = true;
  sh.err = null;
  api('PUT', '/api/units', {ids: ids}).then(function (r) {
    sh.busy = false;
    if (r.ok && S.sheet === sh) S.sheet = null;
    if (r.ok && r.data && r.data.error) addedSome(ids, r.data).then(R);
    else if (r.ok) {
      toast(tn('addedToast', ids.length));
    } else if (r.status !== 401) sh.err = errText(r);
    // The rows under the sheet, or left in it, say Added now, and Status
    // lists the new units.
    loadDisc().then(function () { return S.scr === 'status' || S.scr === 'settings' ? loadStatus() : null; }).then(R);
    R();
  });
};

// ---- add by address -------------------------------------------------------------

// One "Enter IP Address" for every brand that can look at an address; with
// more than one, the sheet asks which brand first.
function probeIds() { return integrations().filter(function (g) { return g.probe; }); }
function probing() { return S.sheet && S.sheet.k === 'probe' && S.sheet.busy; }
A.probe = function () {
  var l = probeIds();
  S.v.pra = '';
  S.sheet = {k: 'probe', id: l.length === 1 ? l[0].id : null};
  S.focusId = l.length === 1 ? 'pra' : null;
};
A.prb = function (id) { if (S.sheet && S.sheet.k === 'probe' && !S.sheet.busy) { S.sheet.id = id; S.sheet.err = null; } };
SHEETS.probe = function (sh) {
  var l = probeIds(), h = sheetHead(t('probeTitle'), t('probeLead')) + '<form data-f="probeGo" class="col">';
  if (l.length > 1) {
    h += '<div class="lbl" id="prb-l">' + T('probeBrand') + '</div><div class="card t0" role="radiogroup" aria-labelledby="prb-l">' + l.map(function (g) {
      var on = sh.id === g.id;
      return '<button type="button" class="r" role="radio" aria-checked="' + on + '" data-a="prb" data-v="' + esc(g.id) + '">' + mono(g.brand) +
        '<span class="tx t1">' + esc(g.brand) + '</span>' + (on ? '<span class="tk">' + ic('tick', 20) + '</span>' : '') + '</button>';
    }).join('') + '</div>';
  }
  // A brand may say where its address is found (probeTip.<integration>).
  var tip = sh.id ? 'probeTip.' + sh.id : '';
  h += '<label class="lbl" for="pra">' + T('probeLabel') + '</label>' + inp('pra', {cls: 'in', mode: 'url', ph: t('probePh'), bad: !!sh.err, max: 63}) +
    (sh.busy ? '<div class="live">' + spin(16) + '<span>' + T('probing', {address: sh.addr}) + '</span></div>' : errLine(sh.err)) +
    (tip in BASE ? '<div class="box">' + T(tip) + '</div>' : '');
  return h + sheetBtns(t('probeBtn'), null, {type: 'submit', off: !sh.id || !(S.v.pra || '').trim() || sh.busy}) + '</form>';
};
A.probeGo = function () {
  var sh = S.sheet, addr = (S.v.pra || '').trim();
  sh.busy = true;
  sh.addr = addr;
  sh.err = null;
  api('POST', '/api/units/probe', {integration: sh.id, address: addr}).then(function (r) {
    if (!r.ok) { sh.busy = false; sh.err = errText(r); }
    R();
  });
};
// Called whenever the candidates are re-read: settles a running look-up.
function probeSeen() {
  var sh = S.sheet, p = S.disc.probe;
  if (!probing() || !p || p.address !== sh.addr || p.result === 'running') return;
  sh.busy = false;
  if (p.result === 'found') { S.sheet = null; toast(t('probeFound')); } else sh.err = p.result === 'failed' ? errText({status: 200, error: p.error}) : t('probeNone', {address: sh.addr});
}

// ---- name ------------------------------------------------------------------

// The bridge's name is its hostname: letters, digits and hyphens, without one
// at either end. Capitals stay as typed; the address works with and without.
// Shared with the Name card on Name & Network.
function hostOk(v) { return /^[a-z0-9]([a-z0-9-]{0,30}[a-z0-9])?$/i.test(v || ''); }
function hostField(lbl) {
  var v = S.v.hn || '', bad = /[^a-z0-9-]/i.test(v) || S.hnErr;
  return '<div class="pw"><label for="hn"' + (lbl ? '' : ' class="vh"') + '>' + T('nameLabel') + '</label>' +
    inp('hn', {max: 32, bad: bad, desc: 'hn-e'}) + '<span class="sfx">.local</span></div>' +
    (bad ? '<p class="fe" id="hn-e" role="alert">' + T('hostBad') + '</p>' : '');
}
// Saves the name. A page open at the old .local name follows it there,
// where a bridge with a password asks to sign in again. With only its
// capitals changed the address is the same, and the page stays.
function saveHost(v, then, done) {
  var old = String(S.info.hostname || '').toLowerCase(), now = v + '.local';
  saveCard('hn', '/api/network', {hostname: v}, function (d) {
    S.info.hostname = now;
    setTitle();
    if (now.toLowerCase() === old || !follow(old, 'http://' + now, then)) done(d);
  });
}

ENTER.name = function () {
  putScreen('name');
  S.hnErr = 0;
  S.v.hn = String(S.info.hostname || '').replace(/\.local$/, '');
};
V.name = function () {
  var v = S.v.hn, p = S.info.platforms || [];
  return head(t('nameTitle'), t('nameLead', {name: hostOk(v) ? v + '.local' : S.info.hostname})) + '<form class="col" data-f="nameGo">' + hostField(1) +
    (onePlat() ? '<p class="note">' + T('onePlat', {p: t('pn.' + p[0]), q: t('pn.' + (p[0] === 'matter' ? 'homekit' : 'matter'))}) + '</p>' : '') +
    btn(t('cont'), null, {type: 'submit', cls: 'm16', off: !hostOk(v) || S.busy.hn}) + '</form>';
};
A.nameGo = function () {
  var v = S.v.hn, next = onePlat() ? 'discover' : 'choose';
  if (v + '.local' === S.info.hostname) return go(next);
  // Setup continues at the next screen, also at the new name.
  putScreen(next).then(function () { saveHost(v, '', function () { go(next); }); });
};

// ---- choose ----------------------------------------------------------------

ENTER.choose = function () {
  putScreen('choose');
  if (!S.plat) S.plat = S.info.platform;
};
V.choose = function () {
  return head(t('chooseTitle'), t('chooseLead')) + '<div class="radio" role="radiogroup" aria-label="' + T('platformsAria') + '">' +
    platOpt('homekit') + platOpt('matter') + platOpt('off') + '</div><div class="grow"></div>' +
    btn(t('cont'), 'platCont', {off: !S.plat || S.busy.plat, cls: 'mt'});
};
function platOpt(p) {
  var on = S.plat === p, x = t(p === 'matter' ? 'optMatter' : p === 'off' ? 'optOff' : 'optHome');
  var h = '<button type="button" class="opt" role="radio" aria-checked="' + on + '" data-a="plat" data-v="' + p + '">' +
    '<span class="tile">' + ic(p === 'matter' ? 'matter' : p === 'off' ? 'page' : 'home', 22) + '</span><span class="tx"><span class="t1">' + esc(x[0]) +
    '</span><span class="t2">' + esc(x[1]) + '</span><span class="fx">';
  for (var i = 2; i < x.length; i++) h += '<span><b class="' + (i < 4 ? 'ok">✓' : 'warn">!') + '</b>' + esc(x[i]) + '</span>';
  return h + '</span></span><span class="ring">' + (on ? ic('tick', 12) : '') + '</span></button>';
}
A.plat = function (p) { S.plat = p; };
// The choice is only stored; the platform starts at pair.
A.platCont = function () {
  var p = S.plat;
  if (S.info.platform === p) return go('discover');
  S.busy.plat = true;
  api('PUT', '/api/platform', {platform: p}).then(function (r) {
    S.busy.plat = false;
    if (!r.ok) fail(r);
    else {
      S.info.platform = p;
      // 202: another platform was already running, so the bridge
      // restarts into this choice. The page continues at discover afterwards.
      if (r.status === 202) { putScreen('discover'); waitRestart(p === 'off' ? t('waitRestart') : t('waitPlat', {to: t('pn.' + p)})); } else go('discover');
    }
    R();
  });
};

// ---- pair (and the settings pages' Pairing Code) -------------------------------

// Setup's pair starts the chosen platform, once the devices are on the
// bridge; a stack that failed halfway only starts again after a restart.
ENTER.pair = ENTER.pairing = function () {
  S.pairing = S.pfail = null;
  if (S.scr !== 'pair') return loadPairing();
  putScreen('pair');
  startPlat().then(function () { if (!S.pfail) loadPairing(); });
};
// Starts the chosen platform, unless it runs already.
function startPlat() {
  S.pfail = null;
  S.pstart = 1;
  return api('POST', '/api/platform/start', undefined, {timeout: 60000}).then(function (r) {
    S.pstart = 0;
    // No answer: the stack may still be starting, which pairing shows.
    if (!r.ok && r.error !== 'no_platform' && r.status) S.pfail = r;
    R();
  });
}
function platAlert(f) {
  return '<div class="alert" role="alert"><span class="bad">' + ic('bang', 22) + '</span><span>' +
    esc(f.error === 'platform_failed' ? t('platFail', {p: t('pn.' + S.info.platform)}) : errText(f)) + '</span></div>' +
    btn(t('restart'), 'restartGo', {cls: 'mt', off: S.busy.ask});
}
function loadPairing() {
  return api('GET', '/api/pairing').then(function (r) {
    if (r.ok) {
      S.pairing = r.data;
      // During setup, a controller pairing moves on by itself, after the
      // "paired" line had a moment on screen.
      if (S.scr === 'pair' && r.data.paired && !S.pairNext) {
        S.pairNext = setTimeout(function () { S.pairNext = 0; if (S.scr === 'pair') go('done'); }, 1800);
      }
    }
    // Turned off, or never chosen: there is no code to show.
    else if (r.error === 'no_platform') { if (S.scr === 'pair') go('choose'); else if (S.scr === 'pairing') up('#settings'); }
    else if (r.status && r.error !== 'not_ready') fail(r);
  });
}
// not_ready: the platform stack is still starting; ask again soon.
function pairEvery() { return S.pstart || S.pfail ? 0 : S.pairing ? 5000 : 1500; }
POLL.pair = POLL.pairing = [pairEvery, pairEvery, loadPairing];

// QR module matrix: base64, row by row, one bit per module, MSB first,
// rows padded to whole bytes.
function qrBit(q) {
  var bin = '';
  try { bin = atob(q.modules); } catch (e) { /* bad matrix: draws blank */ }
  var rb = Math.ceil(q.size / 8);
  return function (x, y) { return (bin.charCodeAt(y * rb + (x >> 3)) >> (7 - (x & 7))) & 1; };
}
function qrSvg(q) {
  var n = q.size, bit = qrBit(q), d = '', w = n + 8;
  for (var y = 0; y < n; y++) {
    for (var x = 0; x < n;) {
      if (!bit(x, y)) { x++; continue; }
      var s = x;
      while (x < n && bit(x, y)) x++;
      d += 'M' + s + ' ' + y + 'h' + (x - s) + 'v1h' + (s - x) + 'z';
    }
  }
  return '<svg class="qr" viewBox="-4 -4 ' + w + ' ' + w + '" role="img" aria-label="' + T('qrAria') + '" shape-rendering="crispEdges">' +
    '<rect x="-4" y="-4" width="' + w + '" height="' + w + '" fill="#fff"/><path d="' + d + '" fill="#000"/></svg>';
}

V.pair = V.pairing = function () {
  var p = S.pairing, setup = S.scr === 'pair', f = S.pfail, pl = S.info.platform;
  // The title comes first, so focus lands on it while the code loads.
  if (!p) {
    return head(t(!setup ? 'pairCode' : pl === 'matter' ? 'pairTitleMt' : 'pairTitleHk')) + (f ? platAlert(f) :
      '<div class="card mid sk" role="status" aria-label="' + T('loading') + '"><i></i><i></i></div>');
  }
  var hk = p.platform !== 'matter', name = bridgeName();
  var h = head(t(!setup ? 'pairCode' : hk ? 'pairTitleHk' : 'pairTitleMt'), setup ? '' : t('pairLead'));
  if (p.paired) h += '<div class="alert g">' + ic('tick', 20) + '<span>' + Tn(hk ? 'pairedHk' : 'pairedMt', p.controllers || 0) + '</span></div>';
  h += '<div class="card mid"><span class="note">' + T(hk ? 'codeHk' : 'codeMt') + '</span><span class="code" translate="no">' + esc(p.code) +
    '</span><button type="button" class="tl" data-a="copyCode">' + copyLabel('code', T('copyCode')) + '</button></div>';
  if (hk && p.setup_uri && isIOS()) {
    h += '<a class="b mt" href="' + esc(p.setup_uri) + '">' + ic('home', 22) + T('openHome') + '</a><p class="note ctr">' + T('openHomeNote') + '</p>';
  }
  h += steps(tl(hk ? 'stepsHk' : 'stepsMt', {name: name}));
  if (p.qr && p.qr.size) {
    h += '<div class="card mid">' + qrSvg(p.qr) + '<button type="button" class="tl" data-a="saveQr">' + T('saveQR') + '</button>' +
      (p.factory ? '<span class="note">' + T('qrPrinted') + '</span>' : '') + '</div>';
  }
  if (setup) h += '<div class="grow"></div>' + btn(t('addedIt'), 'added', {cls: 'mt'}) + btn(t('pairLater'), 'pairLater', {cls: 'b3'});
  else if (p.paired) h += pairingRows(p) + card(link(t('unpairBtn'), 'unpairAsk', null, 'bd'));
  return h;
};
// Matter lists its pairings, one per fabric, each removable on its own
// (docs/settings-page.md#status). HomeKit lists none.
function vidName(v) { return ('vid.' + v) in BASE ? t('vid.' + v) : t('vidOther', {id: ('000' + Number(v).toString(16).toUpperCase()).slice(-4)}); }
function pairingRows(p) {
  var list = p.pairings || [], apple2 = false, h = '';
  list.forEach(function (f) {
    var app = vidName(f.vendor_id);
    apple2 = apple2 || f.vendor_id === 4996;
    h += '<div class="r"><span class="tx"><span class="t1">' + esc(app) + '</span>' +
      (f.label && f.label !== app ? '<span class="t2">' + esc(f.label) + '</span>' : '') + '</span>' +
      '<button type="button" class="tl bd" data-a="unpairOneAsk" data-v="' + f.id + '">' + T('remove') + '</button></div>';
  });
  return h ? hd(t('pairingsHd')) + card(h, 't0') + (apple2 ? '<p class="note">' + T('pairingsApple') + '</p>' : '') : '';
}
A.unpairOneAsk = function (id) {
  var f = (S.pairing.pairings || []).filter(function (x) { return String(x.id) === String(id); })[0];
  if (!f) return;
  var app = vidName(f.vendor_id);
  ask(t('unpairOneTitle', {app: app}), t('unpairOneLead', {app: app, name: bridgeName()}), t('remove'), 'unpairOneGo', true);
  S.sheet.id = f.id;
};
A.unpairOneGo = function () {
  var id = S.sheet.id;
  S.busy.ask = true;
  api('DELETE', '/api/pairing/' + id).then(function (r) {
    S.busy.ask = false;
    if (r.ok) { S.sheet = null; toast(t('unpaired1')); loadPairing().then(R); } else fail(r);
    R();
  });
};
// Remove every pairing from the bridge's side (docs/settings-page.md#pairing-code),
// for a home app that lost the bridge but left its pairing behind.
A.unpairAsk = function () {
  var hk = S.pairing.platform !== 'matter';
  ask(t('unpairTitle'), t('unpairLead', {app: t('pa.' + S.pairing.platform), name: bridgeName()}) + (hk ? ' ' + t('unpairRestart') : ''),
    t('unpairGo'), 'unpairGo', true);
};
A.unpairGo = function () {
  S.busy.ask = true;
  api('DELETE', '/api/pairing').then(function (r) {
    S.busy.ask = false;
    if (!r.ok) fail(r);
    else if (r.data.restart) waitRestart(t('waitRestart'), '#pairing');
    else { S.sheet = null; toast(t('unpaired')); loadPairing().then(R); }
    R();
  });
};
A.copyCode = function () { if (S.pairing) copyText(S.pairing.code, 'code'); };
A.saveQr = function () {
  var p = S.pairing, q = p.qr, n = q.size, sc = 10, w = (n + 8) * sc, bit = qrBit(q);
  var cv = document.createElement('canvas');
  cv.width = w;
  cv.height = w + 50;
  var g = cv.getContext('2d');
  g.fillStyle = '#fff';
  g.fillRect(0, 0, w, w + 50);
  g.fillStyle = '#000';
  for (var y = 0; y < n; y++) for (var x = 0; x < n; x++) if (bit(x, y)) g.fillRect((x + 4) * sc, (y + 4) * sc, sc, sc);
  g.font = 'bold 28px ui-monospace, Menlo, Consolas, monospace';
  g.textAlign = 'center';
  g.fillText(p.code, w / 2, w + 16);
  var file = 'kazebridge32-' + String(S.info.bridge_id || '').toLowerCase() + '-' + p.platform + '.png';
  if (cv.toBlob) cv.toBlob(function (b) { saveBlob(b, file); });
};
A.added = function () { S.later = false; go('done'); };
A.pairLater = function () { S.later = true; go('done'); };

// ---- done ------------------------------------------------------------------

// Reaching done ends setup: the settings pages take over, and the hotspot
// turns off five minutes later. The bridge also ends it by itself once a
// controller pairs.
ENTER.done = function () {
  putScreen('done');
  loadDisc().then(R);
  finishSetup().then(function () {
    // The pairing step, which starts the platform, was passed over.
    if (S.noDev && !platOff()) startPlat();
    refreshInfo();
  });
};
V.done = function () {
  var i = S.info, hk = i.platform !== 'matter', m = multi();
  var added = cands().filter(function (c) { return c.added; });
  var names = added.map(function (c) { return c.name; }).join(t('listSep'));
  // Added, but not in the home app: the platform has no place for their kind.
  var hidden = added.filter(function (c) { return platHides(c.kind); });
  // "Pair Later" leads here before any controller paired.
  var later = S.later && !(S.pairing && S.pairing.paired), app = {app: t(hk ? 'appHk' : 'appMt')};
  var none = S.noDev && !added.length;
  var h = '<div class="hero okc">' + ic('check', 40) + '</div><h1 class="big">' + T('doneTitle') + '</h1><p class="lead">' +
    (none ? T(platOff() ? 'doneNoneOff' : 'doneNone', app) : platOff() ? T('doneOff') : later ? T('doneLater', app) : Tn(m ? 'doneAny' : 'done', added.length - hidden.length, app)) + '</p>';
  if (none && S.pfail) h += platAlert(S.pfail);
  if (hidden.length) {
    h += '<div class="alert w"><span class="warn">' + ic('bang', 22) + '</span><span class="tx">' + T('doneHidden', {platform: t('pn.' + i.platform),
      names: hidden.map(function (c) { return c.name; }).join(t('listSep')), app: app.app}) + '</span></div>';
  }
  h += card(row(t('sumWifi'), i.wifi_ssid) + row(t(m ? 'sumUnitsAny' : 'sumUnits'), names || t('none')) +
    row(t('sumPlat'), t('pn.' + (platOff() ? 'off' : hk ? 'homekit' : 'matter'))) +
    '<div class="r"><span class="k">' + T('sumPage') + '</span><span class="v">' + esc(i.hostname || '') + '<br>' + esc(i.ip || '') + '</span></div>' +
    row(t('sumHotspot'), t('hotspotOff')), 'm24');
  h += '<p class="note">' + T('mgmtNote', {host: i.hostname || '', ip: i.ip || ''}) + '</p><p class="note">' + T('haNote') + '</p><div class="grow"></div>';
  return h + btn(t('openSettings'), 'openSettings', {cls: 'mt', off: S.busy.fin});
};
function finishSetup() {
  if (S.info.mode !== 'setup') return Promise.resolve(true);
  S.busy.fin = true;
  return api('POST', '/api/setup/finish').then(function (r) {
    S.busy.fin = false;
    R();
    if (r.ok || r.error === 'setup_finished') { S.info.mode = 'normal'; return true; }
    fail(r);
    return false;
  });
}
A.openSettings = function () {
  finishSetup().then(function (ok) { if (ok) { location.hash = '#status'; boot(); } });
};
