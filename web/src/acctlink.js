// SPDX-License-Identifier: GPL-3.0-or-later
//
// Accounts signed in to on the service's own page (account.link,
// docs/setup-flow.md#signing-in-on-the-services-page): the sheet opens that page in a
// new tab, or shows its address as a QR code on a wide screen, and goes on
// to the account's devices once the bridge has heard that somebody signed
// in there. The region can be chosen before and after that; "" lets the
// bridge find the one with devices.

// A phone may drop this page while the other one is open. The tab then
// comes back to the sheet it left.
var LKKEY = 'kb.link';
function lkKeep(id) {
  try {
    if (id) sessionStorage.setItem(LKKEY, id);
    else sessionStorage.removeItem(LKKEY);
  } catch (e) { /* not every browser keeps it */ }
}
function lkResume() {
  var id = null;
  try { id = sessionStorage.getItem(LKKEY); } catch (e) { /* as above */ }
  var g = id && !S.sheet && integration(id);
  if (!g || !(g.account || {}).link) return;
  A.acct(id);
  if (g.account.state === 'connected') lkDone(S.sheet);
}

function lkOpen(sh, a) {
  S.v.lkr = a.region || '';
  if (a.state !== 'connected' || sh.again) lkAsk(sh, 'POST');
  else refreshInfo().then(function () {
    // Signed out from elsewhere since this page last looked.
    if (S.sheet === sh && !sh.step && !sh.ask && ((integration(sh.id) || {}).account || {}).state !== 'connected') lkAsk(sh, 'POST');
  });
}
// Starting it again while it runs only changes the region, so that the
// page somebody has open already stays good.
function lkAsk(sh, method) {
  var n = sh.ask = (sh.ask || 0) + 1, url = '/api/accounts/' + enc(sh.id) + '/link';
  if (method === 'POST') lkKeep(sh.id);
  api(method, url, method === 'POST' ? {region: S.v.lkr || ''} : undefined, {quiet: 1}).then(function (r) {
    if (S.sheet !== sh) {
      // Closed, by whatever way: nobody waits for it any more.
      var on = S.sheet && S.sheet.k === 'acct' && S.sheet.id === sh.id;
      if (!on && !sh.left) { sh.left = true; lkKeep(); api('DELETE', url, undefined, {quiet: 1}); }
      return;
    }
    if (sh.step || n !== sh.ask) return;
    if (r.status === 401) return needLogin(); // and back to this sheet after that
    var d = r.ok && r.data || {}, st = d.state;
    if (!r.status && sh.lk) st = 'waiting'; // the bridge missed one question
    else if (r.ok) sh.lk = d;
    if (st === 'done') return lkDone(sh);
    if (st === 'opening' || st === 'waiting') {
      setTimeout(function () { if (n === sh.ask) lkAsk(sh, 'GET'); }, st === 'opening' ? 800 : 2000);
    } else if (d.error === 'code_expired' && (sh.renewed = (sh.renewed || 0) + 1) < 3 && !document.hidden) {
      // The page is good for a few minutes only. Somebody still here gets
      // a new one without asking.
      return lkAsk(sh, 'POST');
    } else {
      var g = integration(sh.id);
      sh.lk = null;
      sh.err = d.error === 'code_expired' || st === 'none' ? t('lkExpired') : acctErr(r.ok ? {status: 200, error: d.error} : r, g);
    }
    R();
  });
}
A.lkAgain = function () { var sh = S.sheet; sh.err = null; sh.renewed = 0; lkAsk(sh, 'POST'); };
function lkDone(sh) {
  lkKeep();
  sh.err = null;
  sh.step = 'devs';
  S.focusId = 'sh-t';
  refreshInfo();
  devsPoll(sh);
  R();
}

// The region: while signing in it goes along with the sign-in; afterwards
// the bridge lists that region's devices at once.
I.lkr = function (v, el) {
  I.v(v, el);
  var sh = S.sheet, a = integration(sh.id).account;
  if (!sh.step && (a.state !== 'connected' || sh.again)) { A.lkAgain(); return; }
  sh.step = 'devs';
  sh.loaded = false;
  S.disc.candidates = cands().filter(function (c) { return c.integration !== sh.id; });
  api('PUT', '/api/accounts/' + enc(sh.id), {region: v}).then(function (r) {
    if (!r.ok) { sh.loaded = true; fail(r); R(); return; }
    a.region = v;
    setTimeout(function () { devsPoll(sh); }, 300);
  });
};
function lkName(c) {
  var k = 'region.' + c, n = c;
  if (k in BASE) return t(k);
  try { n = new Intl.DisplayNames([LANGS[S.lang].html], {type: 'region'}).of(c) || c; } catch (e) { /* the code, then */ }
  return n;
}
function lkSel(a, cls, off) {
  return '<select id="lkr" class="' + cls + '" data-i="lkr"' + dis(off) + '><option value="">' + T('lkAuto') + '</option>' + a.regions.map(function (c) {
    return '<option value="' + esc(c) + '"' + (c === S.v.lkr ? ' selected' : '') + '>' + esc(lkName(c)) + '</option>';
  }).join('') + '</select>';
}
function lkRow(a, off) { return card('<div class="r"><label class="k" for="lkr">' + T('lkRegion') + '</label>' + lkSel(a, 'v', off) + '</div>', 't0'); }

function lkView(sh, g) {
  var a = g.account, v = {brand: g.brand, user: a.user || ''}, lead = 'acctLead.' + sh.id, tip = 'acctTip.' + sh.id;
  var left = btn(t(sh.back ? 'back' : 'cancel'), sh.back ? 'acctBack' : 'close', {cls: 'b2'});
  if (a.state === 'connected' && !sh.again) {
    return sheetHead(t('acctName', v), t('acctAs', v)) + lkRow(a) + '<p class="note">' + T('lkMissing') + '</p>' +
      '<div class="row2">' + left + btn(t('lkDevs'), 'lkDevs') + '</div>' +
      '<button type="button" class="tl ctr" data-a="acctOutAsk">' + T('acctOut') + '</button>';
  }
  var lk = sh.lk || {}, url = /^https?:\/\//.test(lk.url || '') && !sh.err && lk.url;
  return sheetHead(t('acctTitle', v), t(lead in BASE ? lead : 'lkLead', v)) +
    (a.regions ? '<label class="lbl" for="lkr">' + T('lkRegion') + '</label>' + lkSel(a, 'in') : '') +
    (sh.err ? '' : '<div class="card mid lkq' + (url ? '' : ' sk') + '">' + (url && lk.qr ? qrSvg(lk.qr) : '<i></i>') + '<span class="note">' + T('lkQr') + '</span></div>') +
    errLine(sh.err) + '<div class="row2">' + left + (sh.err ? btn(t('lkAgain'), 'lkAgain') :
      url ? '<a class="b" href="' + esc(url) + '" target="_blank" rel="noopener">' + T('lkGo') + '</a>' : btn(t('lkPrep'), null, {off: true})) + '</div>' +
    (sh.err ? '' : '<p class="live ctr lkw' + (url ? '' : ' wt') + '" role="status"><span class="dot on"></span><span>' + T('lkWait') + '</span></p>') +
    '<p class="note priv">' + ic('lock', 16) + '<span>' + T('lkPriv', v) + '</span></p>' +
    (tip in BASE ? '<div class="box">' + T(tip) + '</div>' : '') +
    (a.state && a.state !== 'none' && a.user ? '<button type="button" class="tl ctr" data-a="acctOutAsk">' + T('acctOutOf', v) + '</button>' : '');
}
A.lkDevs = function () { S.sheet.step = 'devs'; S.focusId = 'sh-t'; A.devsAgain(); };
