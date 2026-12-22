// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the settings page's logic, run on the page as it ships: node
// test/web/page_test.js [web/dist/index.html], after tools/build_web.py.
// The page's own functions draw their HTML with answers given here, so
// every state a device or an account can be in is checked for the button
// that leads on from it. No browser and no packages are needed.
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const file = process.argv[2] || path.join(__dirname, '../../web/dist/index.html');
const page = fs.readFileSync(file, 'utf8');
const js = page.slice(page.indexOf('<script>') + 8, page.lastIndexOf('</script>'));
const NAMES = ['S', 'A', 'V', 'SHEETS', 'POLL', 'ENTER', 'candRow', 'netCard', 'cands', 'loadDisc', 'view', 't', 'T', 'BASE'];
const end = /start\(\);\s*\}\)\(\);\s*$/;
if (!end.test(js)) throw new Error('the page no longer ends with start();');

// A fresh page, with a bridge that answers `routes` ("GET /api/info": body,
// or [status, body], or a function returning either) and notes each call.
function load(routes) {
  const calls = [];
  const store = {};
  const box = {
    console, Promise, Date, JSON, Math, Intl, encodeURIComponent, calls,
    setTimeout: (f, ms) => (ms > 3000 ? 0 : setTimeout(f, 0)), clearTimeout: () => {},
    navigator: {languages: ['en-US'], language: 'en-US'},
    location: {hash: '', href: 'http://bridge/', host: 'bridge', protocol: 'http:', hostname: 'bridge'},
    localStorage: {getItem: (k) => (k in store ? store[k] : null), setItem: (k, v) => { store[k] = v; }, removeItem: (k) => { delete store[k]; }},
    document: {title: '', documentElement: {}, getElementById: () => null, addEventListener: () => {}},
    fetch: (url, init) => {
      const key = init.method + ' ' + url;
      calls.push([key, init.body ? JSON.parse(init.body) : null]);
      let a = routes[key];
      if (typeof a === 'function') a = a(init.body ? JSON.parse(init.body) : null);
      if (a === undefined) a = [404, {error: 'not_found'}];
      const [status, body] = Array.isArray(a) ? a : [200, a];
      return Promise.resolve({ok: status < 300, status, headers: {get: () => 'application/json'}, json: () => Promise.resolve(body)});
    }
  };
  box.addEventListener = () => {};
  box.window = box;
  box.requestAnimationFrame = () => 1; // drawing is asked for by the tests
  vm.runInNewContext(js.replace(end, 'window.T_ = {' + NAMES.map((n) => n + ':' + n).join(',') + '};})();'), box);
  // What start() sets up before the first screen.
  Object.assign(box.T_.S, {v: {}, show: {}, sel: {}, wifi: {}});
  return Object.assign({calls}, box.T_);
}

const settle = async () => { for (let i = 0; i < 40; i++) await new Promise((r) => setImmediate(r)); };
let failed = 0, passed = 0;
function ok(cond, what) {
  if (cond) passed++; else { failed++; console.error('FAIL: ' + what); }
}
const buttons = (html) => (html.match(/<button[^>]*>/g) || []).map((b) => (/data-a="(\w+)"/.exec(b) || [])[1]);

// ---- What the brands report -------------------------------------------------

const BRANDS = [
  {id: 'daikin', brand: 'Daikin', probe: true},
  {id: 'panasonic', brand: 'Panasonic', account: {state: 'none'}},
  {id: 'hitachi', brand: 'Hitachi', account: {state: 'none', cloud: true}},
  {id: 'mhi', brand: 'Mitsubishi Heavy Industries', probe: true},
  {id: 'dyson', brand: 'Dyson', account: {state: 'none', code: true, keeps_password: false, user_label: 'email', regions: ['GB', 'TW']}},
  {id: 'melec', brand: 'Mitsubishi Electric', probe: true, account: {state: 'none', cloud: true}}
];
function info(dyson) {
  const l = JSON.parse(JSON.stringify(BRANDS));
  if (dyson) Object.assign(l[4].account, dyson);
  return {mode: 'normal', logged_in: true, bridge_id: 'TEST', platform: 'matter', edition: 'full', integrations: l, platforms: ['homekit', 'matter']};
}
let serial = 0;
function dev(integration, o) {
  serial++;
  return Object.assign({id: integration + ':' + serial, integration, brand: BRANDS.find((b) => b.id === integration).brand, kind: 'climate',
    name: 'Unit ' + serial, protocol: 'P', ip: '192.0.2.' + serial, status: 'ready', credential: null, credential_ok: false,
    reason: null, cloud: false, added: false}, o);
}
const digits = () => dev('daikin', {status: 'needs_credential', credential: {type: 'digits', length: 13}});
const password = () => dev('daikin', {status: 'needs_credential', credential: {type: 'password'}});
const account = () => dev('dyson', {status: 'needs_credential', credential: {type: 'account'}});

// ---- Tests --------------------------------------------------------------------

function rows() {
  // Each kind of row leads on, wherever it stands in the list.
  const cases = [
    ['a key to enter', digits, 'key'],
    ['a password to enter', password, 'key'],
    ['an account to sign in to', account, 'acct'],
    ['ready to add', () => dev('mhi', {}), 'sel'],
    ['a checked key', () => dev('daikin', {credential_ok: true, credential: {type: 'digits', length: 13}}), 'sel']
  ];
  for (const scr of ['discover', 'add']) {
    for (const [what, make, action] of cases) {
      for (let before = 0; before < 3; before++) {
        const p = load({});
        p.S.info = info();
        p.S.scr = scr;
        const list = [];
        for (let i = 0; i < before; i++) list.push(make());
        list.push(make());
        const got = buttons(p.netCard(list, false, true)).filter((b) => b === action);
        ok(got.length === list.length, `${scr}: row ${before + 1} of devices with ${what} has its "${action}" control`);
      }
    }
  }
  const p = load({});
  p.S.info = info();
  for (const reason of [null, 'cloud_only', 'needs_full', 'tls']) {
    const h = p.candRow(dev('mhi', {status: 'unsupported', reason}));
    ok(buttons(h).length === 0 && h.length > 150, `a device that can't be used (${reason}) says so and offers nothing`);
  }
  const plain = p.candRow(dev('mhi', {status: 'unsupported'})), tls = p.candRow(dev('mhi', {status: 'unsupported', reason: 'tls'}));
  ok(plain.includes(p.T('cantUse')) && !tls.includes(p.T('cantUse')), 'an adapter the bridge has no secure connection to says that');
}

async function signInAgain() {
  // A signed-in brand's new device, or one whose password changed, needs
  // the sign-in form; "Sign In" must never open "Sign Out".
  for (const state of ['none', 'connected', 'error']) {
    const inf = info({state, user: state === 'none' ? null : 'user@example.com', region: 'TW', units: 1});
    const p = load({'GET /api/info': inf, 'POST /api/accounts/dyson': [202, {step: 'code'}]});
    p.S.info = inf;
    p.S.scr = 'add';
    const row = p.netCard([account()], false, true);
    const again = /data-a="acct"[^>]*data-again="1"/.test(row);
    ok(again, `account ${state}: the row's Sign In asks for a new sign-in`);
    p.A.acct('dyson', {getAttribute: (n) => (n === 'data-again' && again ? '1' : null)});
    let h = p.SHEETS.acct(p.S.sheet);
    ok(/id="acp"/.test(h) && !buttons(h).includes('acctOut'), `account ${state}: Sign In opens the sign-in form`);
    if (state !== 'none') ok(p.S.v.acu === 'user@example.com' && p.S.v.acr === 'TW', `account ${state}: the form keeps the user and country`);
    p.S.v.acu = 'user@example.com';
    p.S.v.acp = 'x';
    p.S.v.acr = 'TW';
    p.A.acctIn();
    await settle();
    h = p.SHEETS.acct(p.S.sheet);
    ok(/id="acc"/.test(h), `account ${state}: the emailed code can be entered`);
  }
  // Opened from Status, a connected account offers both.
  const inf = info({state: 'connected', user: 'user@example.com', region: 'TW', units: 1});
  const p = load({'GET /api/info': inf});
  p.S.info = inf;
  p.S.scr = 'status';
  p.A.acct('dyson', {getAttribute: () => null});
  let h = p.SHEETS.acct(p.S.sheet);
  ok(buttons(h).includes('acctOutAsk') && buttons(h).includes('acctRe'), 'a connected account that keeps no password offers a new sign-in and sign-out');
  p.A.acctOutAsk();
  ok(buttons(p.SHEETS.acct(p.S.sheet)).includes('acctOut'), 'signing out asks first');
  p.A.acctOutBack();
  p.A.acctRe();
  h = p.SHEETS.acct(p.S.sheet);
  ok(/id="acp"/.test(h), 'Sign In Again opens the form');
}

async function locked() {
  const inf = info();
  const p = load({'GET /api/info': inf, 'POST /api/accounts/hitachi': [423, {error: 'account_locked'}]});
  p.S.info = inf;
  p.A.acct('hitachi', null);
  p.S.v.acu = 'user@example.com';
  p.S.v.acp = 'x';
  p.A.acctIn();
  await settle();
  ok(p.S.sheet.err === p.t('acctLocked', {brand: 'Hitachi'}) && !p.S.sheet.bad, "a locked account isn't blamed on the password");
}

async function codeSources() {
  // A brand that asks only some accounts for a code, and says where it is.
  for (const from of ['app', 'sms']) {
    const inf = info();
    const answers = [[202, {step: 'code', from}], [403, {error: 'account_rejected'}], from === 'app' ? [410, {error: 'code_expired'}] : [200, {}]];
    const p = load({'GET /api/info': inf, 'POST /api/accounts/hitachi': () => answers.shift()});
    p.S.info = inf;
    p.A.acct('hitachi', null);
    p.S.v.acu = 'user@example.com';
    p.S.v.acp = 'x';
    p.A.acctIn();
    await settle();
    let h = p.SHEETS.acct(p.S.sheet);
    ok(h.includes(p.T(from === 'app' ? 'codeLeadApp' : 'codeLeadSms', {brand: 'Hitachi'})), 'the code step says where the code is: ' + from);
    ok(buttons(h).includes('acctResend') === (from === 'sms'), 'a new code is offered only when one is sent: ' + from);
    p.S.v.acc = '123456';
    p.A.acctIn();
    await settle();
    ok(p.S.sheet.step === 'code' && p.S.sheet.err === p.t('codeWrong', {brand: 'Hitachi'}), "a wrong code isn't blamed on the password: " + from);
    p.S.v.acc = '654321';
    p.A.acctIn();
    await settle();
    if (from === 'app') ok(p.S.sheet.err === p.t('codeStale'), 'a sign-in that took too long starts again');
    else ok(p.S.sheet.step === 'devs', 'the right code signs in');
  }
  const inf = info();
  const p = load({'GET /api/info': inf, 'POST /api/accounts/hitachi': [409, {error: 'account_terms'}]});
  p.S.info = inf;
  p.A.acct('hitachi', null);
  p.S.v.acu = 'user@example.com';
  p.S.v.acp = 'x';
  p.A.acctIn();
  await settle();
  ok(p.S.sheet.err === p.t('acctTerms', {brand: 'Hitachi'}) && !p.S.sheet.bad, 'new terms are named as such');
}

async function codes() {
  const inf = info();
  const p = load({'GET /api/info': inf, 'POST /api/accounts/dyson': (b) => (b.code ? [410, {error: 'code_expired'}] : [202, {step: 'code'}])});
  p.S.info = inf;
  p.A.acct('dyson', null);
  p.S.v.acu = 'user@example.com';
  p.S.v.acp = 'x';
  p.S.v.acr = 'TW';
  p.A.acctIn();
  await settle();
  p.S.v.acc = '123456';
  p.A.acctIn();
  await settle();
  const h = p.SHEETS.acct(p.S.sheet);
  ok(p.S.sheet.err === p.t('codeExpired') && buttons(h).includes('acctResend'), 'an expired code says so and offers a new one');
}

async function adding() {
  // The bridge may add only some: the page says how many, and why.
  for (const scr of ['add', 'discover']) {
    const list = [dev('mhi', {}), dev('mhi', {}), dev('mhi', {})];
    const p = load({
      'GET /api/info': info(), 'GET /api/status': {units: []},
      'GET /api/units/discovered': {running: false, candidates: list, failed: [], probe: null},
      'PUT /api/units': () => { list[0].added = true; return {added: 1, error: 'unit_limit'}; }
    });
    p.S.info = info();
    p.S.scr = scr;
    p.S.disc = {running: false, candidates: list, failed: []};
    p.S.discSettled = p.S.discReady = p.S.discRan = true;
    p.A.addUnits();
    await settle();
    ok(p.S.scr === scr, `${scr}: a partial add stays on the list`);
    ok(p.S.toast.includes('1') && !p.S.toast.includes('3') && p.S.toast.includes(p.t('e.unit_limit')), `${scr}: a partial add says how many and why ("${p.S.toast}")`);
    ok(p.cands().filter((c) => !c.added && p.S.sel[c.id] !== false).length === 0, `${scr}: what couldn't be added is no longer chosen`);
  }
}

async function forgotten() {
  // The bridge forgets a search after a while; a page still showing the
  // list searches again and keeps the rows until then.
  const list = [digits()];
  let gone = false, posts = 0;
  const p = load({
    'GET /api/info': info(),
    'GET /api/units/discovered': () => ({running: false, candidates: gone ? [] : list, failed: [], probe: null}),
    'POST /api/units/discover': () => { posts++; return [202, {}]; }
  });
  p.S.info = info();
  p.S.scr = 'add';
  p.S.disc = {running: false, candidates: list, failed: []};
  p.S.discSettled = p.S.discReady = p.S.discRan = true;
  await p.loadDisc();
  gone = true;
  await p.loadDisc();
  await settle();
  ok(posts === 1 && p.cands().length === 1, 'a list the bridge has forgotten is searched for again, and stays meanwhile');
}

async function searches() {
  const p = load({'POST /api/units/probe': [202, {}]});
  p.S.info = info({state: 'connected', user: 'user@example.com'});
  p.S.scr = 'add';
  p.S.disc = {running: false, candidates: [], failed: ['daikin']};
  p.S.discSettled = true;
  ok(p.V.add().includes(p.T('searchFail', {brand: 'Daikin'})), 'a network search that failed is not called empty');
  p.S.disc.failed = ['dyson'];
  ok(!p.V.add().includes(p.T('searchFail', {brand: 'Dyson'})), "an account's failed list is not a failed network search");

  // Enter IP Address: each outcome has its own words.
  for (const [probe, want] of [
    [{result: 'not_found'}, p.t('probeNone', {address: '192.0.2.9'})],
    [{result: 'failed', error: 'tls_failed'}, p.t('e.tls_failed')],
    [{result: 'failed', error: 'not_ready'}, p.t('e.not_ready')]]) {
    const q = load({'POST /api/units/probe': [202, {}],
      'GET /api/units/discovered': {running: false, candidates: [], failed: [], probe: Object.assign({integration: 'mhi', address: '192.0.2.9'}, probe)}});
    q.S.info = info();
    q.S.scr = 'add';
    q.A.probe();
    q.S.sheet.id = 'mhi';
    q.S.v.pra = '192.0.2.9';
    q.A.probeGo();
    await q.loadDisc();
    ok(q.S.sheet && q.S.sheet.err === want, `an address look-up that ends "${probe.error || probe.result}" says so`);
  }
}

async function keys() {
  for (const [answer, want] of [
    [[403, {error: 'credential_rejected'}], 'keyErr'], [[504, {error: 'unreachable'}], 'keyUnreach'],
    [[502, {error: 'tls_failed'}], 'e.tls_failed'], [[409, {error: 'busy'}], 'e.busy']]) {
    const c = digits();
    const p = load({['POST /api/units/' + encodeURIComponent(c.id) + '/credential']: answer});
    p.S.info = info();
    p.S.scr = 'add';
    p.S.disc = {running: false, candidates: [c], failed: []};
    p.S.discSettled = true;
    p.A.key(c.id);
    p.S.v.kk = '0123456789012';
    p.A.verify();
    await settle();
    ok(p.S.sheet && p.S.sheet.err === p.t(want), `a key check that ends ${answer[1].error} says so`);
  }
}

function callbacks() {
  // A function given by name to map() and the like also gets the index and
  // the list: one that takes more than its first argument must be wrapped.
  const params = {};
  for (const m of js.matchAll(/function (\w+)\(([^)]*)\)/g)) params[m[1]] = m[2].split(',').filter((s) => s.trim()).length;
  for (const m of js.matchAll(/\.(map|forEach|filter|some|every)\((\w+)\)/g)) {
    ok(!(params[m[2]] > 1), `.${m[1]}(${m[2]}) passes the index into a second parameter`);
  }
}

(async () => {
  rows();
  await signInAgain();
  await codes();
  await locked();
  await codeSources();
  await adding();
  await forgotten();
  await searches();
  await keys();
  callbacks();
  console.log(`page_test: ${passed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });
