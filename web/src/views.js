// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shared view pieces: icons, rows, buttons, the header, the tab bar, sheets
// and the language menu. Helpers that take text escape it themselves;
// helpers that take html say so.

// [viewBox size, stroke width, inner SVG]
var ICONS = {
  page: [24, 2, '<rect x="3" y="4.5" width="18" height="15" rx="2.5"/><path d="M3 9.5h18"/>'],
  copy: [24, 2, '<rect x="8.5" y="8.5" width="12" height="12" rx="2.5"/><path d="M15.5 5V4a1.5 1.5 0 0 0-1.5-1.5H5A1.5 1.5 0 0 0 3.5 4v9A1.5 1.5 0 0 0 5 14.5"/>'],
  back: [20, 2.4, '<path d="M13 3 6 10l7 7"/>'],
  globe: [20, 1.6, '<circle cx="10" cy="10" r="8"/><path d="M2 10h16M10 2c2.4 2.4 2.4 13.6 0 16M10 2c-2.4 2.4-2.4 13.6 0 16"/>'],
  chev: [14, 2, '<path d="m5 1.5 5 5.5-5 5.5"/>'],
  ac: [48, 3.4, '<rect x="5" y="11" width="38" height="15" rx="4"/><path d="M11 21h26"/><path class="air" d="M14 32c0 3 2 3 2 6M24 32c0 3 2 3 2 6M34 32c0 3 2 3 2 6"/>'],
  hero: [48, 2.6, '<rect x="5" y="11" width="38" height="15" rx="4"/><path d="M11 21h26"/><path class="air" d="M14 32c0 3 2 3 2 6M24 32c0 3 2 3 2 6M34 32c0 3 2 3 2 6"/>'],
  drop: [24, 2, '<path d="M12 3s6 6.5 6 11a6 6 0 0 1-12 0c0-4.5 6-11 6-11Z"/><path class="wv" d="M9 15c1-.8 2-.8 3 0s2 .8 3 0"/>'],
  // A brand's own device mark ('i.<integration>'), drawn from the product's
  // form, never a logo; kindIcon prefers it to the kind's mark. Dyson: a
  // solid tower, the loop with its open slot over a base that cradles it,
  // with the base's light as a dot; the slot and the gap stay open at 24 px.
  // While it runs, an arch of air ripples outward from the loop.
  'i.dyson': [24, 2, '<path fill="currentColor" stroke="none" fill-rule="evenodd" d="M8 5a4 4 0 0 1 8 0v6a4 4 0 0 1-8 0ZM10.7 5.5a1.3 1.3 0 0 1 2.6 0v5a1.3 1.3 0 0 1-2.6 0ZM8 14.9V21a2 2 0 0 0 2 2h4a2 2 0 0 0 2-2v-6.1A5.6 5.6 0 0 1 8 14.9ZM13.4 19.6a1.4 1.4 0 1 1-2.8 0 1.4 1.4 0 1 1 2.8 0Z"/>' +
    '<path class="rip" stroke-width="1.5" d="M6 11V5a6 6 0 0 1 12 0v6"/>'],
  fan: [24, 2, '<circle cx="12" cy="12" r="2"/><path d="M12 10c0-4 1-7 4-7s3 4-2 7M14 12c4 0 7 1 7 4s-4 3-7-2M12 14c0 4-1 7-4 7s-3-4 2-7M10 12c-4 0-7-1-7-4s4-3 7 2"/>'],
  home: [24, 2.2, '<path d="M3 10.5 12 3l9 7.5V20a1 1 0 0 1-1 1h-5v-6h-6v6H4a1 1 0 0 1-1-1Z"/>'],
  matter: [24, 2.2, '<circle cx="12" cy="5" r="2.5"/><circle cx="5" cy="18" r="2.5"/><circle cx="19" cy="18" r="2.5"/><path d="M10.8 7.2 6.2 15.8M13.2 7.2l4.6 8.6M7.5 18h9"/>'],
  lock: [24, 2, '<rect x="4.5" y="10.5" width="15" height="10" rx="2.5"/><path d="M8 10.5V7.5a4 4 0 0 1 8 0v3"/>'],
  cloud: [24, 2, '<path d="M7 18h10a4 4 0 0 0 .6-8A6 6 0 0 0 6 11.3 3.4 3.4 0 0 0 7 18Z"/>'],
  plus: [24, 2.2, '<path d="M12 5v14M5 12h14"/>'],
  minus: [24, 2.2, '<path d="M5 12h14"/>'],
  power: [24, 2.2, '<path d="M12 3v8M6.9 6.9a8 8 0 1 0 10.2 0"/>'],
  check: [40, 4, '<path d="m10 21 7 7 14-15"/>'],
  tick: [16, 2.2, '<path d="m3 8.5 3.2 3.2L13 4.8"/>'],
  bang: [36, 3.4, '<path d="M18 9v11M18 26.5h.01"/>'],
  st: [24, 2, '<path d="M3 12h4l3-7 4 14 3-7h4"/>'],
  logs: [24, 2, '<path d="M8 6h12M8 12h12M8 18h12M4 6h.01M4 12h.01M4 18h.01"/>'],
  mqtt: [24, 2, '<path d="M4 18a14 14 0 0 1 14-14M4 12a8 8 0 0 1 8-8M4 6a2 2 0 0 1 2-2M20 6a14 14 0 0 1-14 14M20 12a8 8 0 0 1-8 8M20 18a2 2 0 0 1-2 2"/>'],
  // The Settings tab, as in the sibling projects: two sliders.
  set: [24, 2, '<path d="M4 7h9M17 7h3M4 17h3M11 17h9"/><circle cx="15" cy="7" r="2.2"/><circle cx="9" cy="17" r="2.2"/>'],
  wifi: [24, 2.2, '<path d="M4 9.5a12 12 0 0 1 16 0M7 13a7.5 7.5 0 0 1 10 0M10 16.4a3 3 0 0 1 4 0M12 19.6h.01"/>'],
  fw: [24, 2, '<path d="M12 4v11M7.5 10.5 12 15l4.5-4.5M4 16v2.5A1.5 1.5 0 0 0 5.5 20h13a1.5 1.5 0 0 0 1.5-1.5V16"/>'],
  eye: [22, 1.8, '<path d="M1 11s3.6-6.5 10-6.5S21 11 21 11s-3.6 6.5-10 6.5S1 11 1 11Z"/><circle cx="11" cy="11" r="3"/>'],
  eyeOff: [22, 1.8, '<path d="M1 11s3.6-6.5 10-6.5S21 11 21 11s-3.6 6.5-10 6.5S1 11 1 11Z"/><circle cx="11" cy="11" r="3"/><path d="M3 19 19 3"/>'],
  restart: [24, 2, '<path d="M20 12a8 8 0 1 1-2.3-5.7M20 4v4h-4"/>'],
  info: [24, 2, '<circle cx="12" cy="12" r="9"/><path d="M12 11v5.5M12 7.5h.01"/>'],
  // Adding the page to a home screen, and what the browsers' own marks
  // look like: Share, the menus and the entry to tap.
  phone: [24, 2, '<rect x="6" y="2.5" width="12" height="19" rx="3"/><path d="M12 8.5v6M9 11.5h6"/>'],
  share: [24, 2, '<path d="M8.5 9.5H7A1.5 1.5 0 0 0 5.5 11v8A1.5 1.5 0 0 0 7 20.5h10a1.5 1.5 0 0 0 1.5-1.5v-8A1.5 1.5 0 0 0 17 9.5h-1.5M12 14.5V3M8.5 6.5 12 3l3.5 3.5"/>'],
  add: [24, 2, '<rect x="4" y="4" width="16" height="16" rx="4"/><path d="M12 8.5v7M8.5 12h7"/>'],
  lines: [24, 2, '<path d="M4 7h16M4 12h16M4 17h9"/>'],
  more: [24, 3, '<path d="M5 12h.01M12 12h.01M19 12h.01"/>'],
  dots: [24, 3, '<path d="M12 5v.01M12 12v.01M12 19v.01"/>']
};

// An icon. With a label it is announced; without, hidden from readers.
function ic(name, size, label) {
  var d = ICONS[name];
  return '<svg width="' + size + '" height="' + size + '" viewBox="0 0 ' + d[0] + ' ' + d[0] +
    '" fill="none" stroke="currentColor" stroke-width="' + d[1] + '" stroke-linecap="round" stroke-linejoin="round"' +
    (label ? ' role="img" aria-label="' + esc(label) + '"' : ' aria-hidden="true"') + '>' + d[2] + '</svg>';
}
function spin(n) {
  return '<svg class="spin" width="' + n + '" height="' + n + '" viewBox="0 0 26 26" aria-hidden="true">' +
    '<circle cx="13" cy="13" r="10" fill="none" stroke="var(--fill)" stroke-width="3"/>' +
    '<path d="M13 3a10 10 0 0 1 10 10" fill="none" stroke="var(--accent)" stroke-width="3" stroke-linecap="round"/></svg>';
}
// Progress row marks: done, failed, in progress, not started.
function mark(kind) {
  var lbl = ' role="img" aria-label="' + T('mk.' + kind) + '"';
  if (kind === 'active') return spin(22).replace('aria-hidden="true"', lbl.slice(1));
  if (kind === 'todo') return '<svg width="22" height="22" viewBox="0 0 22 22"' + lbl + '><circle cx="11" cy="11" r="9" fill="none" stroke="var(--sep)" stroke-width="2"/></svg>';
  var ok = kind === 'done';
  return '<svg width="26" height="26" viewBox="0 0 26 26"' + lbl + '><circle cx="13" cy="13" r="12" fill="var(--' + (ok ? 'ok' : 'bad') + ')"/>' +
    '<path d="' + (ok ? 'm8 13.5 3.4 3.4L18.5 9.5' : 'm9 9 8 8M17 9l-8 8') + '" fill="none" stroke="#fff" stroke-width="2.4" stroke-linecap="round" stroke-linejoin="round"/></svg>';
}
var CHEV = '<span class="chev">' + ic('chev', 14) + '</span>';

function dis(off) { return off ? ' disabled' : ''; }
function attrs(o) {
  var h = '';
  for (var k in o) if (o[k] != null && o[k] !== false) h += ' ' + k + '="' + esc(o[k]) + '"';
  return h;
}
// A button. o: {cls, v (data-v), off (disabled), type, html (label is html)}
function btn(label, act, o) {
  o = o || {};
  return '<button' + attrs({type: o.type || 'button', 'class': 'b' + (o.cls ? ' ' + o.cls : ''), 'data-a': act, 'data-v': o.v}) +
    dis(o.off) + '>' + (o.html ? label : esc(label)) + '</button>';
}
function head(title, lead) {
  return '<h1>' + esc(title) + '</h1>' + (lead ? '<p class="lead">' + esc(lead) + '</p>' : '');
}
function hd(text) { return '<div class="hd">' + esc(text) + '</div>'; }
// html: the card's rows
function card(html, cls) { return '<div class="card' + (cls ? ' ' + cls : '') + '">' + html + '</div>'; }
// A key/value row. cls colours the value.
function row(k, v, cls) {
  return '<div class="r"><span class="k">' + esc(k) + '</span><span class="v' + (cls ? ' ' + cls : '') + '">' + esc(v == null || v === '' ? '—' : v) + '</span></div>';
}
// A MAC address, with a button that copies the address alone; text is the
// line it is shown in. Too long for one line, it breaks before what follows
// the address, then in the address's middle.
function macRow(k, mac, text) {
  return '<div class="r"><span class="k">' + esc(k) + '</span><span class="v">' + esc(text || mac).replace(/^((?:[0-9a-f]{2}:){3})([0-9a-f:]+)(\s*)(.*)$/i, '$1<wbr>$2$3<span class="wh">$4</span>') + '</span>' +
    '<button type="button" class="ib cp" data-a="copyMac" data-v="' + esc(mac) + '" aria-label="' + T('copyMac') + '">' + ic('copy', 22) + '</button></div>';
}
A.copyMac = function (v) { if (copyText(v, 'mac')) toast(t('copied')); };
// A row that opens another site in a new tab, with its address (or what
// stands for it) under the label.
function outLink(label, url, shown) {
  return '<a class="r lnk" href="' + esc(url) + '" target="_blank" rel="noopener"><span class="tx">' + esc(label) +
    '<span class="t2">' + esc((shown || url).replace(/^https:\/\/|\/$/g, '')) + '</span></span></a>';
}
// The project site, for news and guides; its folder follows the page's
// language (i18n/languages.json "site").
var SITE = 'https://kazebridge32.ctsite.cc/';
function siteLink() { return outLink(t('siteLink'), SITE + ((LANGS[S.lang] || {}).site || ''), SITE); }
// The same two ways to support the project as on the site: the text, the
// address and the picture, drawn here so that the page loads nothing. The
// boba is site/assets/boba.png as vectors; PayPal's is its own mark, on
// a pale tile because its navy is lost on a dark page.
var SUPPORT = [
  ['supBoba', 'https://tasict.bobaboba.me', '0 0 240 240', '<path fill="#F3E6D6" d="M0 0h240v240H0z"/><circle cx="120" cy="132" r="96" fill="#EBD6BF"/>' +
    '<g stroke="#4A2E22" stroke-width="5" stroke-linecap="round" stroke-linejoin="round"><path stroke-width="16" d="m137 66 8-37"/><path stroke="#2F8F83" stroke-width="8" d="m137 66 8-37"/>' +
    '<path fill="#FBF7FF" d="M78 79q42-31 84 0"/><path fill="#E7B98A" d="m75.5 93 11.5 115q1 8 9 8h48q8 0 9-8l11.5-115z"/><rect x="66" y="80" width="108" height="13" rx="6.5" fill="#FBF7FF"/>' +
    '<path stroke="#EFD0B2" d="m82.5 101 5 40"/><path fill="none" stroke-width="3" d="M114.5 120q5.5 5 11 0M109 199v-53m0 3 24 7v32l-24 7"/>' +
    '<path stroke-width="8.4" d="M104 114.3h0M136 114.3h0"/><path stroke="#EE9981" stroke-width="6.4" d="M92.5 122.7h5.5M142 122.7h5.5"/>' +
    '<path stroke="#3A2219" stroke-width="15" d="M109 146h0M109 172.3h0M109 199h0M133 161h0M133 184h0"/></g>'],
  ['supPaypal', 'https://paypal.me/tasict', '-7.3 -7.5 66 66', '<path fill="#E6F1FF" d="M-8-8h68v68H-8z"/>' +
    '<path fill="#002991" d="M38.914 13.35c0 5.574-5.144 12.15-12.927 12.15H18.49l-.368 2.322L16.373 39H7.056l5.605-36h15.095c5.083 0 9.082 2.833 10.555 6.77a9.687 9.687 0 0 1 .603 3.58z"/>' +
    '<path fill="#60CDFF" d="M44.284 23.7A12.894 12.894 0 0 1 31.53 34.5h-5.206L24.157 48H14.89l1.483-9 1.75-11.178.367-2.322h7.497c7.773 0 12.927-6.576 12.927-12.15 3.825 1.974 6.055 5.963 5.37 10.35z"/>' +
    '<path fill="#008CFF" d="M38.914 13.35C37.31 12.511 35.365 12 33.248 12h-12.64L18.49 25.5h7.497c7.773 0 12.927-6.576 12.927-12.15z"/>']
];
function support() {
  return hd(t('supHd')) + '<div class="sup">' + SUPPORT.map(function (s) {
    return '<a class="b" href="' + s[1] + '" target="_blank" rel="noopener"><svg viewBox="' + s[2] + '" fill="none" aria-hidden="true">' + s[3] + '</svg>' + T(s[0]) + '</a>';
  }).join('') + '</div><p class="note">' + T('supNote') + '</p>';
}
// A row that leads to a page: its mark, its name with what is worth knowing
// under it (sub, coloured by cls), and a short value at the right. to: the
// page's hash, or the action that goes there.
function navRow(icon, name, to, sub, cls, val) {
  return '<button type="button" class="r" data-a="' + (to.charAt(0) === '#' ? 'nav" data-v="' + to : to) + '"><span class="mg">' + ic(icon, 22) + '</span><span class="tx"><span class="t1">' + esc(name) + '</span>' +
    (sub ? '<span class="t2' + (cls ? ' ' + cls : '') + '">' + esc(sub) + '</span>' : '') + '</span>' + (val ? '<span class="v">' + esc(val) + '</span>' : '') + CHEV + '</button>';
}
// A tappable row that opens something.
function link(label, act, v, cls, icon) {
  return '<button' + attrs({type: 'button', 'class': 'r lnk' + (cls ? ' ' + cls : ''), 'data-a': act, 'data-v': v}) + '>' +
    (icon || '') + '<span class="tx">' + esc(label) + '</span></button>';
}
function sw(on, act, v, label, id, off) {
  return '<button' + attrs({type: 'button', 'class': 'sw', role: 'switch', 'aria-checked': on ? 'true' : 'false',
    'data-a': act, 'data-v': v, 'aria-label': label, id: id}) + dis(off) + '><i></i></button>';
}
function wait(text) { return '<div class="wait">' + spin(26) + '<span>' + esc(text) + '</span></div>'; }
function steps(list) {
  var h = '<ol class="steps">';
  list.forEach(function (s, i) { h += '<li><span class="num">' + (i + 1) + '</span><span>' + esc(s) + '</span></li>'; });
  return h + '</ol>';
}
// A list string table entry with placeholders filled.
function tl(k, v) {
  var a = t(k);
  return (Array.isArray(a) ? a : [a]).map(function (s) {
    return s.replace(/\{(\w+)\}/g, function (m, n) { return v && v[n] != null ? v[n] : m; });
  });
}

// A text input bound to S.v[id]. o: {type, ac (autocomplete), flt (filter),
// mode (inputmode), ph (placeholder), max, cls, bad, pw}. pw: a password,
// with a button that shows it.
function inp(id, o) {
  o = o || {};
  if (o.pw) {
    var shown = !!S.show[id];
    var c = {};
    for (var k in o) c[k] = o[k];
    c.pw = 0;
    c.type = shown ? 'text' : 'password';
    return '<span class="pwi">' + inp(id, c) + eyeBtn(id, shown) + '</span>';
  }
  return '<input' + attrs({id: id, 'data-i': 'v', type: o.type || 'text', value: S.v[id] || '', autocomplete: o.ac || 'off',
    autocapitalize: 'off', autocorrect: 'off', spellcheck: 'false', 'data-flt': o.flt, inputmode: o.mode,
    placeholder: o.ph, maxlength: o.max, 'class': (o.cls || '') + (o.bad ? ' badb' : '') || null,
    'aria-invalid': o.bad ? 'true' : null, 'aria-describedby': o.desc}) + '>';
}
function eyeBtn(id, shown) {
  return '<button type="button" class="ib" data-a="eye" data-v="' + id + '" aria-pressed="' + shown + '" aria-label="' +
    T(shown ? 'hidePw' : 'showPw') + '">' + ic(shown ? 'eyeOff' : 'eye', 22) + '</button>';
}
// A password field with a show/hide button, in a card.
function pwField(id, label, ac, ph) {
  var shown = !!S.show[id];
  return '<div class="pw"><label for="' + id + '">' + esc(label) + '</label>' +
    inp(id, {type: shown ? 'text' : 'password', ac: ac, ph: ph || t('pwPh'), max: 64}) + eyeBtn(id, shown) + '</div>';
}
function errLine(msg) { return msg ? '<p class="fe" role="alert">' + esc(msg) + '</p>' : ''; }

// ---- Page frame ----------------------------------------------------------

// Setup's five steps (Wi-Fi, Password, Bridge, Devices, Home App), shown as
// a bar captioned with the step's name. Only in setup mode.
var STEP = {wifi: 1, pw: 1, connecting: 1, error: 1, joined: 1, protect: 2, login: 2, name: 3, choose: 3, discover: 4, pair: 5};
var BACK = {wifi: 'welcome', pw: 'wifi', error: 'pw', choose: 'name', discover: 'choose', pair: 'discover',
  unit: '#status', add: '#status', setpw: '#status', fw: '#settings', net: '#settings', info: '#settings', pairing: '#settings'};
var TABS = [['status', 'st'], ['mqtt', 'mqtt'], ['settings', 'set'], ['logs', 'logs']];
var TAB_OF = {status: 'status', unit: 'status', add: 'status', mqtt: 'mqtt', settings: 'settings', fw: 'settings', net: 'settings', info: 'settings', pairing: 'settings', logs: 'logs'};
var SHEETS = {};

function view() {
  var s = S.wait ? 'wait' : S.scr, tab = !S.wait && TAB_OF[s];
  var body = S.wait ? waitView() : V[s] ? V[s]() : '';
  return header(s) + '<main class="main' + (tab ? ' tabbed' : '') + '"><div class="scr" data-k="' + esc(s + (S.arg || '')) + '">' +
    body + '</div></main>' + (tab ? tabs(tab) : '') + sheetView() + menuView() +
    '<div class="toast" role="status" aria-live="polite">' + esc(S.toast) + '</div>';
}

function header(s) {
  var setup = S.info.mode === 'setup', step = setup && !S.wait ? STEP[s] : null, h = '<header class="top">';
  // Outside setup, Wi-Fi is chosen again after the network was lost, with
  // nothing to go back to, or from Change Network, back to its page.
  var back = BACK[s] && !S.wait && (setup || s !== 'wifi' || S.chg);
  h += back ? '<button type="button" class="ib" data-a="back" aria-label="' + T('back') + '">' + ic('back', 20) + '</button>' : '<div class="sp"></div>';
  h += '<div class="stp">';
  if (step) {
    // With the platform off there is no home app to add the bridge to.
    var names = tl('stepNames');
    if (platOff()) names = names.slice(0, -1);
    h += '<div class="bar" aria-hidden="true">';
    for (var i = 1; i <= names.length; i++) h += '<i' + (i <= step ? ' class="on"' : '') + '></i>';
    h += '</div><span>' + T('stepOf', {n: step, m: names.length, name: names[step - 1]}) + '</span>';
  } else if (!S.wait && s !== 'status' && TAB_OF[s] && S.wsLost && S.now - S.wsLost > 5000) {
    // Status says it beside its list; the other settings pages say it here.
    h += '<div class="live"><span class="dot"></span>' + T('notLive') + '</div>';
  }
  h += '</div>';
  var hs = hsBtn(s);
  h += hs;
  // An image built with one language has nothing to choose.
  if (Object.keys(LANGS).length < 2) return h + (hs ? '' : '<div class="sp"></div>') + '</header>';
  return h + '<button type="button" class="ib" id="langbtn" data-a="menu" aria-haspopup="true" aria-expanded="' + S.menu +
    '" aria-label="' + T('langTitle') + ': ' + esc(LANGS[S.lang].name) + '">' + ic('globe', 20) + '<span>' + esc(LANGS[S.lang].label) + '</span></button></header>';
}

function tabs(cur) {
  var h = '<nav class="tabs" aria-label="' + T('settingsNav') + '">';
  TABS.forEach(function (b) {
    // Every page has the tabs, so the mark for a new version is on the one
    // that leads to it (user's decision, 2026-12-27).
    var nw = b[0] === 'settings' && S.info.update;
    h += '<button type="button" data-a="nav" data-v="#' + b[0] + '"' + (cur === b[0] ? ' aria-current="page"' : '') +
      (nw ? ' aria-label="' + T('tabNew', {tab: t('tab.' + b[0])}) + '"' : '') + '><b class="ni">' + ic(b[1], 24) +
      (nw ? '<i class="nd"></i>' : '') + '</b><span>' + T('tab.' + b[0]) + '</span></button>';
  });
  return h + '</nav>';
}

function sheetView() {
  var sh = S.sheet;
  if (!sh || !SHEETS[sh.k]) return '';
  return '<div class="scrim" data-a="close" data-k="sh-' + sh.k + '"><div class="sheet" role="dialog" aria-modal="true" aria-labelledby="sh-t" data-a="stay">' +
    SHEETS[sh.k](sh) + '</div></div>';
}
// Title, lead and the body of a sheet. html: body
function sheetHead(title, lead) {
  return '<h2 id="sh-t">' + esc(title) + '</h2>' + (lead ? '<p class="lead">' + esc(lead) + '</p>' : '');
}
// Cancel plus a primary button. o as in btn().
function sheetBtns(label, act, o) {
  return '<div class="row2">' + btn(t('cancel'), 'close', {cls: 'b2'}) + btn(label, act, o) + '</div>';
}

// Text that couldn't be copied automatically, to copy by hand.
SHEETS.text = function (sh) {
  return sheetHead(t('copyTitle'), t('copyLead')) + '<textarea class="in" readonly id="cptext" aria-labelledby="sh-t">' + esc(sh.text) + '</textarea>' +
    '<div class="row2">' + btn(t('closeBtn'), 'close', {cls: 'b2'}) + '</div>';
};

// A yes/no question: sh = {k: 'ask', title, lead, label, act, red}
SHEETS.ask = function (sh) {
  return sheetHead(sh.title, sh.lead) + sheetBtns(sh.label, sh.act, {cls: sh.red ? 'bred' : '', off: S.busy.ask});
};
function ask(title, lead, label, act, red) {
  S.sheet = {k: 'ask', title: title, lead: lead, label: label, act: act, red: red};
}

function menuView() {
  if (!S.menu) return '';
  var h = '<div class="menu-bg" data-a="menuClose"></div><div class="menu" role="menu" aria-label="' + T('langTitle') + '"><div class="h">' + T('langTitle') + '</div>';
  Object.keys(LANGS).forEach(function (c) {
    var on = S.lang === c;
    h += '<button type="button" role="menuitemradio" id="lm-' + c + '" aria-checked="' + on + '" lang="' + LANGS[c].html + '" data-a="lang" data-v="' + c + '"><span>' +
      esc(LANGS[c].name) + '</span>' + (on ? '<span class="tk">' + ic('tick', 16) + '</span>' : '') + '</button>';
  });
  return h + '</div>';
}

// A restart, or a move to another address (url), named as the title.
function waitView() {
  var w = S.wait;
  return '<div class="hero">' + spin(40) + '</div><h1>' + (w.url ? esc(w.url.slice(7)) : T('waitTitle')) + '</h1><p class="lead">' + esc(w.msg) + '</p>' +
    (S.now - w.from > 60000 ? '<p class="note">' + T('offLead') + '</p>' : '');
}

// ---- Shared bits ---------------------------------------------------------

function integrations() { return S.info.integrations || []; }
function integration(id) {
  var l = integrations();
  for (var i = 0; i < l.length; i++) if (l[i].id === id) return l[i];
  return null;
}
// More than one brand in this image: copy names no brand or device kind.
function multi() { return integrations().length > 1; }
// A device of a kind this firmware doesn't know (an unsupported row from an
// account, such as a washer) gets the warning mark, not an appliance; one
// of a brand with a mark of its own gets that, whatever its kind.
function kindGlyph(kind, integ) {
  return kind === 'unknown' ? 'bang' : ICONS['i.' + integ] ? 'i.' + integ : kind === 'dehumidifier' ? 'drop' :
    kind === 'air_purifier' || kind === 'ventilator' || kind === 'fan' ? 'fan' : 'ac';
}
function kindIcon(kind, n, integ) { return ic(kindGlyph(kind, integ), n || 24); }
// A brand's mark: its first letter on a tinted tile, not a vendor logo.
function mono(brand) {
  return '<span class="mg" aria-hidden="true">' + esc(String(brand || '?').charAt(0).toUpperCase()) + '</span>';
}
function cloudMark(on) {
  return on ? ' <span class="cl">' + ic('cloud', 14) + T('viaCloud') + '</span>' : '';
}
function isIOS() {
  var ua = navigator.userAgent || '';
  return /iPhone|iPad|iPod/.test(ua) || (/Macintosh/.test(ua) && navigator.maxTouchPoints > 1);
}
function lvlOf(r) { return r == null ? null : r >= -50 ? 'excellent' : r >= -60 ? 'good' : r >= -70 ? 'fair' : 'weak'; }

// Remembers the setup screen reached, so reopening the page continues there.
function putScreen(s) {
  if (S.info.mode === 'setup' && S.info.setup_screen !== s) {
    S.info.setup_screen = s;
    return api('PUT', '/api/setup/screen', {screen: s}, {quiet: 1});
  }
  return Promise.resolve();
}
// The admin password: unset, set or declined. Older bridges sent only
// admin_set.
function adm() { var i = S.info; return i.admin || (i.admin_set ? 'set' : 'unset'); }
// An image that carries one platform has it chosen from the start.
function onePlat() { return (S.info.platforms || []).length === 1; }
// Turned off: no home app, only the web UI and MQTT.
function platOff() { return (S.info || {}).platform === 'off'; }
