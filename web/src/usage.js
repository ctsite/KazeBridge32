// SPDX-License-Identifier: GPL-3.0-or-later
//
// Usage statistics (docs/usage-statistics.md): the question on the first
// visit, the card that keeps it, the switch on Bridge information and what
// a report holds. The bridge sends the reports; this page only asks it.

// The choice, when this page may show anything about it: an image with the
// feature, after setup, from the home network.
function usInfo() {
  var i = S.info, u = i.usage;
  return u && u.ready !== false && i.mode === 'normal' && i.via === 'home' ? u : null;
}

// Asks once, on the first visit to a settings page, and once more when a
// report comes to tell more than it did (`again`), whatever the answer was.
// Right after a start, such as the one that ends an update, the bridge is
// still finding out whether it has the feature, so the page looks again a few
// times.
var usTries = 0, usTimer = 0;
function usAuto() {
  var u = S.info.usage;
  if (u && u.ready === false && !usTimer && usTries < 6) {
    usTries++;
    usTimer = setTimeout(function () {
      api('GET', '/api/info', undefined, {quiet: 1}).then(function (r) {
        usTimer = 0;
        if (r.ok) S.info.usage = r.data.usage;
        usAuto();
        R();
      });
    }, 10000);
  }
  u = usInfo();
  if (!u || u.share !== null || u.seen || S.busy.usAsk) return;
  S.busy.usAsk = true;
  api('GET', '/api/usage').then(function (r) {
    S.busy.usAsk = false;
    // Never over something the person opened meanwhile, nor over an update.
    if (!r.ok || usInfo() !== u || S.sheet || S.wait || !SET[S.scr] || fwBusy()) return;
    S.sheet = {k: 'usAsk', d: r.data};
    u.seen = true;
    api('PUT', '/api/usage', {seen: true}, {quiet: 1});
    R();
  });
}

// Opens a sheet that shows the report, and reads it.
function usOpen(k) {
  var sh = S.sheet = {k: k};
  api('GET', '/api/usage').then(function (r) {
    if (r.ok) sh.d = r.data; else sh.err = errText(r);
    R();
  });
}
function usPrivacy() {
  var u = SITE + ((LANGS[S.lang] || {}).site || '') + 'privacy/';
  return outLink(t('usPriv'), u + '#statistics', u);
}

A.usAsk = function () { usOpen('usAsk'); };
SHEETS.usAsk = function (sh) {
  var r = sh.d && sh.d.report, by = {}, wait = !r && !sh.err, off = S.busy.us || wait, rows = '';
  if (r) {
    r.groups.forEach(function (g) { by[g.brand] = (by[g.brand] || 0) + g.units; });
    var names = Object.keys(by).map(function (id) { return (integration(id) || {brand: id}).brand + ' ' + by[id]; });
    var models = r.groups.map(function (g) { return g.model; }).filter(function (m, i, all) { return m && all.indexOf(m) === i; });
    rows = row(t('usDev'), r.units) + (names.length ? row(t('usBrands'), names.join(t('listSep'))) : '') +
      (models.length ? row(t('usModels'), models.join(t('listSep'))) : '') +
      row(t('usFw'), r.firmware + t('listSep') + S.info.chip) + row(t('bk.up'), t('usHours', {n: r.uptime_h})) +
      row(t('usRst'), t('usRstNow')) + link(t('usWhole'), 'usWhat');
  }
  return sheetHead(t('usTitle'), t(S.info.usage.again ? 'usLeadAgain' : 'usLead')) + hd(t('usSends')) + card((wait ? skel(t('loading'), 2) : rows) + usPrivacy(), 't0') +
    '<p class="note">' + T('usNote') + '</p>' + errLine(sh.err) +
    '<div class="row2 sbar">' + btn(t('usNo'), 'usNo', {cls: 'b2', off: off}) + btn(t('usYes'), 'usYes', {off: off}) + '</div>';
};
// Only these two answer. Closing the sheet leaves the question open: nothing
// is sent, and the card on Status keeps it.
function usAnswer(on) {
  var sh = S.sheet;
  sh.err = null;
  usPut(on).then(function (r) {
    if (r.ok) {
      if (S.sheet === sh) S.sheet = null;
      toast(t(on ? 'usOnToast' : 'usOffToast'));
    } else sh.err = errText(r);
    R();
  });
}
A.usYes = function () { usAnswer(true); };
A.usNo = function () { usAnswer(false); };
function usPut(on) {
  S.busy.us = true;
  return api('PUT', '/api/usage', {share: on}).then(function (r) {
    S.busy.us = false;
    if (r.ok) S.info.usage = {share: on, seen: true};
    return r;
  });
}

// On Status, while the question has no answer.
function usCard() {
  var u = usInfo();
  if (!u || u.share !== null || !u.seen) return '';
  return card('<div class="r wr"><span class="tile">' + ic('info', 24) + '</span><span class="tx"><span class="t1">' + T('usTitle') + '</span><span class="t2">' +
    T('usCardSub') + '</span></span><button type="button" class="pill" data-a="usAsk">' + T('usChoose') + '</button></div>', 'm16');
}

// On Bridge information: at once, like every switch outside a form. While
// people are asked again it opens the question, which says what is new.
function usSettings() {
  var u = usInfo();
  if (!u) return '';
  return hd(t('usHd')) + card('<div class="r"><label class="tx" for="us-sw"><span class="t1">' + T('usSw') + '</span><span class="t2">' +
    T(u.share ? 'usOn' : 'usOff') + '</span></label>' + sw(u.share === true, 'usSw', null, null, 'us-sw', S.busy.us) + '</div>' + link(t('usWhat'), 'usWhat'), 't0');
}
A.usSw = function () {
  var u = S.info.usage, was = u.share;
  if (u.again) return A.usAsk();
  u.share = !was;
  usPut(u.share).then(function (r) {
    if (!r.ok) { u.share = was; fail(r); }
    R();
  });
};

// The report itself, as the bridge would send it now.
A.usWhat = function () {
  var from = S.sheet;
  if (from) S.sheet = {k: 'usWhat', d: from.d, back: from}; else usOpen('usWhat');
};
A.usBack = function () { S.sheet = S.sheet.back; };
SHEETS.usWhat = function (sh) {
  var d = sh.d, h = sheetHead(t('usWhat'), t('usWhatLead'));
  if (d) {
    h += '<textarea class="in" readonly id="us-rep" aria-labelledby="sh-t">' +
      esc(JSON.stringify(d.report, function (k, v) { return k === 'id' && v === null ? t('usIdNone') : v; }, 1)) + '</textarea>' +
      '<div class="tips">' + ['usTipVia', 'usTipIp', 'usTipId'].concat(d.report.units ? 'usTipModel' : [], d.report.crash_at ? 'usTipAt' : []).map(function (k) { return '<div>' + T(k) + '</div>'; }).join('') + '</div>' +
      card(row(t('usLast'), d.last_sent ? when(d.last_sent) : t('usNotYet')) + usPrivacy(), 'mt');
  } else h += sh.err ? errLine(sh.err) : card(skel(t('loading'), 3), 't0');
  return h + '<div class="row2">' + (sh.back ? btn(t('back'), 'usBack', {cls: 'b2'}) : btn(t('closeBtn'), 'close', {cls: 'b2'})) + '</div>';
};
