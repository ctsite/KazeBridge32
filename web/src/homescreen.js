// SPDX-License-Identifier: GPL-3.0-or-later
//
// Adding the page to a phone's home screen: which phones and browsers get
// the mark beside the language, and the steps in the words of each. A page
// can't add itself: over plain http no browser offers it a way to ask.

// Where the page is open: 'ios' (iPadOS too), 'android', or '' where there
// is nothing to add: a computer, the page started from the home screen, and
// the browsers inside other apps, and the demo on the website, in a frame.
function hsKind() {
  var n = navigator, ua = n.userAgent || '', mm = window.matchMedia;
  if (window.top !== window || n.standalone || (mm && mm('(display-mode: standalone)').matches)) return '';
  if (/\bLine\/|FBA[NV]|Instagram|MicroMessenger|GSA\/|; wv\)/.test(ua)) return '';
  if (isIOS()) return /Safari\//.test(ua) ? 'ios' : '';
  // A tablet's Chrome asks for desktop pages and says only Linux.
  return /Android/.test(ua) || (/Linux/.test(ua) && n.maxTouchPoints > 1 && mm && mm('(hover: none)').matches) ? 'android' : '';
}
// On Status alone, so that the icon opens there: a phone keeps the address
// as it is when the page is added.
function hsBtn(s) {
  return s === 'status' && S.info.mode === 'normal' && S.info.via === 'home' && hsKind() ?
    '<button type="button" class="ib" id="hsbtn" data-a="hs" aria-haspopup="dialog" aria-label="' + T('hsTitle') + '">' + ic('phone', 22) + '</button>' : '';
}
// The bridge's name on the network when the page is open at its IP address,
// which the router may change.
function hsHost() {
  var h = String(S.info.hostname || '').toLowerCase();
  return h && h !== location.hostname ? h : '';
}
// The steps, as string keys and the marks to look for in them.
function hsSteps() {
  var ua = navigator.userAgent || '', v = +(/Version\/(\d+)/.exec(ua) || [])[1], chrome = /Chrome\//.test(ua) && !/SamsungBrowser|EdgA|OPR\//.test(ua);
  if (hsKind() === 'android') return chrome ? [['hsAnd1', 'dots'], ['hsAnd2']] : [['hsAny1'], ['hsAny2']];
  // Safari on an iPhone keeps Share in a menu since version 26: three dots
  // at first, lines beside the address since 27.
  return [/iPhone|iPod/.test(ua) && v >= 26 ? ['hsMenu', v > 26 ? 'lines' : 'more'] : ['hsShare'], ['hsAdd'], ['hsOk']];
}
SHEETS.hs = function (sh) {
  var ios = hsKind() === 'ios', host = hsHost();
  return sheetHead(t('hsTitle'), t(ios ? 'hsLead' : 'hsLeadTab')) +
    (host ? card('<div class="r"><span class="tx t2">' + T('hsIp', {ip: location.hostname}) + '</span></div>' +
      '<button type="button" class="r lnk" id="hsuse" data-a="hsUse"' + (sh.busy ? ' disabled' : '') + '><span class="tx">' +
      (sh.busy ? spin(16) + ' ' + T('hsBusy') : T('hsUse', {host: host})) + '</span></button>') + errLine(sh.err) : '') +
    '<ol class="steps">' + hsSteps().map(function (s, i) {
      // {share}, {add} and {menu}, the last as this browser draws it.
      var mark = function (m, n) { return '<span class="gl">' + ic(n === 'menu' ? s[1] : n, 20) + '</span>'; };
      return '<li><span class="num">' + (i + 1) + '</span><span>' + T(s[0]).replace(/\{(\w+)\}/g, mark) + '</span></li>';
    }).join('') + '</ol><div class="row2 sbar">' + btn(t('closeBtn'), 'close', {cls: 'b2'}) + '</div>';
};
A.hs = function () { S.sheet = {k: 'hs'}; };
// Moves to the address that stays, if this phone finds it, and goes on
// with the steps there.
A.hsUse = function () {
  var sh = S.sheet, host = hsHost();
  sh.busy = true;
  sh.err = null;
  reach('http://' + host).then(function (d) {
    if (S.sheet !== sh) return; // closed meanwhile: stay here
    sh.busy = false;
    if (d) location.href = 'http://' + host + '/#status/add';
    else sh.err = t('hsNoHost', {host: host});
    R();
  });
};
