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
const NAMES = ['macRow', 'setTitle', 'hsBtn', 'hashRoute', 'S', 'A', 'I', 'V', 'SHEETS', 'POLL', 'ENTER', 'candRow', 'netCard', 'cands', 'loadDisc', 'view', 't', 'T', 'tl', 'esc', 'Tn', 'BASE', 'EV', 'go', 'loadLogs', 'onVisible', 'rest', 'tick', 'wsStart', 'settle', 'boot', 'api', 'usAuto', 'bridgeName', 'modeKey', 'doing'];
const end = /start\(\);\s*\}\)\(\);\s*$/;
if (!end.test(js)) throw new Error('the page no longer ends with start();');

// A fresh page, with a bridge that answers `routes` ("GET /api/info": body,
// or [status, body], or a function returning either) and notes each call.
function load(routes) {
  const calls = [];
  const store = {};
  const tab = {};
  const timers = []; // the long ones, which a test runs itself
  const box = {
    console, Promise, Date, JSON, Math, Intl, encodeURIComponent, calls,
    setTimeout: (f, ms) => (ms > 3000 ? timers.push(f) && 0 : setTimeout(f, 0)), clearTimeout: () => {},
    navigator: {languages: ['en-US'], language: 'en-US'},
    location: {hash: '', href: 'http://bridge/', host: 'bridge', protocol: 'http:', hostname: 'bridge', reload: () => calls.push(['reload']),
      replace: (h) => { calls.push(['replace', h]); box.location.hash = h; }},
    history: {state: null, replaceState: (st, _, url) => { box.history.state = st; if (url) box.history.url = url; }, back: () => calls.push(['back'])},
    sessionStorage: {getItem: (k) => (k in tab ? tab[k] : null), setItem: (k, v) => { tab[k] = v; }, removeItem: (k) => { delete tab[k]; }},
    localStorage: {getItem: (k) => (k in store ? store[k] : null), setItem: (k, v) => { store[k] = v; }, removeItem: (k) => { delete store[k]; }},
    document: {title: '', documentElement: {}, getElementById: () => null, querySelectorAll: (q) => (q === '.hsn' ? box.icons : []), addEventListener: () => {}},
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
  // Live updates that open when the test says so.
  box.sockets = [];
  box.WebSocket = function () { box.sockets.push(this); this.close = () => { this.closed = true; }; };
  box.heard = {};
  box.addEventListener = (k, f) => { box.heard[k] = f; };
  box.window = box.top = box;
  box.icons = [{}, {}]; // the icon's name, as iOS and Android read it
  box.requestAnimationFrame = () => 1; // drawing is asked for by the tests
  vm.runInNewContext(js.replace(end, 'window.T_ = {' + NAMES.map((n) => n + ':' + n).join(',') + '};})();'), box);
  // What start() sets up before the first screen.
  Object.assign(box.T_.S, {v: {}, show: {}, sel: {}, wifi: {}, disc: {candidates: []}});
  return Object.assign({calls, tab, timers, document: box.document, location: box.location, history: box.history, heard: box.heard, sockets: box.sockets,
    navigator: box.navigator, icons: box.icons, window: box, fetching: (f) => { box.fetch = f; }}, box.T_);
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
  for (const reason of [null, 'cloud_only', 'needs_full', 'tls', 'offline']) {
    const h = p.candRow(dev('mhi', {status: 'unsupported', reason}));
    ok(buttons(h).length === 0 && h.length > 150, `a device that can't be used (${reason}) says so and offers nothing`);
  }
  // An adapter without a local interface: the account that reaches it is
  // named, when this bridge has that integration.
  const cloud = () => p.candRow(dev('daikin', {status: 'unsupported', reason: 'cloud_only'}));
  ok(cloud().includes(p.T('cloudOnly')), 'a cloud-only adapter without an integration for its cloud says so');
  p.S.info.integrations.push({id: 'onecta', brand: 'Daikin Onecta', account: {state: 'none', cloud: true}});
  ok(cloud().includes('Daikin Onecta') && !cloud().includes(p.T('cloudOnly')), 'and with one names it');
  // Two of them, for different parts of the world: which one is the
  // person's to say, so both are named, and no other brand's.
  p.S.info.integrations.push({id: 'skyporthome', brand: 'Daikin SkyportHome', account: {state: 'none', cloud: true}});
  ok(cloud().includes('Daikin Onecta, Daikin SkyportHome') && !cloud().includes('Panasonic'), 'and with two names both');
  const off = p.candRow(dev('daikin', {integration: 'skyporthome', brand: 'Daikin SkyportHome', status: 'unsupported', reason: 'offline', cloud: true}));
  ok(off.includes(p.T('candOff')) && !off.includes(p.T('cantUse')), "a unit that is offline isn't said to be unsupported");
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
  // Opened from Settings, a connected account offers both.
  const inf = info({state: 'connected', user: 'user@example.com', region: 'TW', units: 1});
  const p = load({'GET /api/info': inf});
  p.S.info = inf;
  p.S.scr = 'settings';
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

// An account signed in to on the service's own page: the sheet opens that
// page, hears from the bridge when somebody signed in there, and goes on to
// the devices. The region can be chosen before and after.
async function onItsPage() {
  const LINK = '/api/accounts/mihome/link', PAGE = 'https://account.example/login?ticket=1';
  const SEL = {getAttribute: () => 'lkr', id: 'lkr'};
  const waiting = {state: 'waiting', url: PAGE, left_s: 300, qr: null};
  const start = (answers, state, more) => {
    const inf = info(), acct = {state: state || 'none', link: true, cloud: false, regions: ['TW', 'CN', 'EU'], user: state ? '1000001' : ''};
    inf.integrations.push({id: 'mihome', brand: 'Xiaomi Home', account: acct});
    const p = load(Object.assign({'GET /api/info': inf, ['POST ' + LINK]: () => [202, answers[0].url ? answers[0] : {state: 'opening'}], ['DELETE ' + LINK]: {},
      ['GET ' + LINK]: () => (answers.length > 1 ? answers.shift() : answers[0]), 'PUT /api/accounts/mihome': {},
      'GET /api/units/discovered': {running: false, candidates: [], failed: [], probe: null}, 'POST /api/units/discover': {}}, more));
    p.S.info = inf;
    p.acct = acct;
    return p;
  };
  const links = (p) => p.calls.filter((c) => c[0].endsWith('/link')).map((c) => c[0].split(' ')[0]);
  const html = (p) => p.SHEETS.acct(p.S.sheet);

  let p = start([{state: 'opening'}, waiting]);
  p.A.acct('mihome', null);
  let h = html(p);
  ok(!/href="https/.test(h) && h.includes(p.T('lkPrep')), 'the button waits for the page\'s address');
  ok(!/type="password"/.test(h) && h.includes(p.T('lkPriv', {brand: 'Xiaomi Home'})), 'no password is asked for, and it says so');
  ok(['', 'TW', 'CN', 'EU'].every((r) => h.includes('<option value="' + r + '"')) && h.includes(p.T('region.EU')), 'a region can be chosen, or found');
  ok(p.tab['kb.link'] === 'mihome', 'the tab remembers the sheet');
  for (let i = 0; i < 100 && !/href="https/.test(html(p)); i++) await new Promise((r) => setTimeout(r, 1));
  h = html(p);
  ok(h.includes('<a class="b" href="' + PAGE + '" target="_blank" rel="noopener">'), 'then it opens the page in a tab of its own');
  p.S.v.lkr = 'TW';
  p.I.lkr('TW', SEL);
  await later();
  ok(p.calls.some((c) => c[0] === 'POST ' + LINK && c[1].region === 'TW') && /href="https/.test(html(p)), 'a region chosen meanwhile goes along, and the page stays');
  p.S.sheet = null;
  await later();
  await later();
  const gone = links(p).length;
  ok(links(p).filter((m) => m === 'DELETE').length === 1 && !('kb.link' in p.tab), 'closing the sheet gives it up, once');
  await later();
  ok(links(p).length === gone, 'and nothing asks any more');

  // Signed in: the devices, and the region that was found.
  p = start([{state: 'opening'}, waiting, {state: 'done'}]);
  p.A.acct('mihome', null);
  p.acct.state = 'connected';
  p.acct.user = '1000001';
  p.acct.region = 'TW';
  for (let i = 0; i < 5; i++) await later();
  ok(p.S.sheet.step === 'devs' && !('kb.link' in p.tab), 'signed in there: on to the devices');
  p.S.sheet.loaded = true;
  ok(html(p).includes(p.T('acctNone.mihome', {brand: 'Xiaomi Home'})) && /id="lkr"/.test(html(p)), 'none there: says so, and the region can be changed');
  p.calls.length = 0;
  p.I.lkr('EU', SEL);
  await later();
  ok(p.calls.some((c) => c[0] === 'PUT /api/accounts/mihome' && c[1].region === 'EU'), 'another region is asked for at once');

  // What can go wrong there, in words that help.
  for (const error of ['other_account', 'unreachable']) {
    p = start([{state: 'failed', error}], error === 'other_account' ? 'error' : '');
    p.A.acct('mihome', null);
    for (let i = 0; i < 3; i++) await later();
    h = html(p);
    ok(p.S.sheet.err && h.includes(p.esc(p.S.sheet.err)) && buttons(h).includes('lkAgain') && !/href="https/.test(h), error + ': said, with a way to try again');
    ok(!/undefined|\{\w+\}/.test(p.S.sheet.err), error + ': "' + p.S.sheet.err + '"');
  }
  // Another region after that is another try: no button may stay dead.
  p.calls.length = 0;
  p.S.v.lkr = 'TW';
  p.I.lkr('TW', SEL);
  ok(p.calls.some((c) => c[0] === 'POST ' + LINK && c[1].region === 'TW') && !p.S.sheet.err, 'a region chosen after a failure asks again');
  // A page that ran out is replaced while somebody is there, not forever.
  p = start([{state: 'failed', error: 'code_expired'}]);
  p.A.acct('mihome', null);
  for (let i = 0; i < 10; i++) await later();
  ok(links(p).filter((m) => m === 'POST').length === 3 && p.S.sheet.err === p.t('lkExpired'), 'an old page is replaced twice, then it asks');

  // The page's own session ended: the login, and back to the sheet.
  p = start([[401, {error: 'unauthorized'}]]);
  p.S.info.admin = 'set';
  p.S.scr = 'settings';
  p.A.acct('mihome', null);
  for (let i = 0; i < 3; i++) await later();
  ok(p.S.scr === 'login' && p.tab['kb.link'] === 'mihome', 'signed out of the bridge meanwhile: the login comes first');
  p.S.info.logged_in = true;
  p.S.sheet = null;
  p.location.hash = '#settings';
  p.hashRoute();
  ok(p.S.sheet && p.S.sheet.k === 'acct' && p.S.sheet.id === 'mihome', 'and then the sheet again');
}

// A bathroom heater dries the room and draws its air out; an air conditioner
// takes moisture out and moves the air.
function bathHeater() {
  const p = load({}), heater = {kind: 'climate', bath: true, cool_air: true}, ac = {kind: 'climate'};
  ok(['cool', 'heat', 'dry', 'fan'].map((m) => p.modeKey(heater, m)).join() === 'air,heat,room,vent', 'a bathroom heater\'s modes');
  ok(['cool', 'heat', 'dry', 'fan'].map((m) => p.modeKey(ac, m)).join() === 'cool,heat,dry,fan', 'an air conditioner\'s are its own');
  ok(p.doing(heater, {power: true, mode: 'fan', setpoint: null}) === p.t('doing.vent'), 'and what it does');
  const show = (caps, state) => {
    p.S.info = info();
    p.S.scr = 'unit';
    p.S.arg = 'mihome:1';
    p.S.ud = Object.assign({id: 'mihome:1', integration: 'mihome', name: 'Heater', health: 'online', supported: true, caps, state}, heater);
    return p.V.unit();
  };
  const on = {power: true, mode: 'heat', setpoint: null};
  ok(!show({modes: ['heat', 'fan'], target: false}, on).includes('spUp') && !/data-a="step"/.test(p.V.unit()), 'no target where it has none');
  ok(!/data-a="mode"/.test(show({modes: ['heat'], setpoint_min: 16, setpoint_max: 28}, on)), 'no choice of one mode');
  ok(/data-a="mode"/.test(show({modes: ['heat', 'fan']}, on)), 'a choice of two');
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

// What an open page asks of the bridge, and what it stops asking for.
async function costs() {
  const lines = (a, b) => { const l = []; for (let i = b; i >= a; i--) l.push({seq: i, t: '00:00:00', lv: 'I', tag: 'web', msg: 'line ' + i}); return l; };
  const u = {id: 'daikin:1', name: 'One', kind: 'climate', online: true, state: {}, caps: {}};
  let logs = {lines: lines(1, 3), seq: 3};
  const p = load({'GET /api/info': info(), 'GET /api/status': {bridge: {}, units: [u]}, 'GET /api/logs': () => logs,
    'GET /api/logs?after=3': {lines: lines(4, 5), seq: 5}, 'GET /api/logs?after=5': {lines: lines(1, 2), seq: 2},
    'GET /api/logs?after=2': {lines: [], seq: 2}});
  const asked = (k) => p.calls.filter((c) => c[0] === k).length;
  p.S.info = info();
  p.S.units = [u];
  p.S.ud = Object.assign({}, u);

  // Each account's change tells of every account; only news is looked up.
  p.S.info.integrations = [{id: 'dyson', account: {state: 'connected'}}, {id: 'hitachi', account: {state: 'none'}}];
  const infos = asked('GET /api/info');
  p.EV.account({integration: 'dyson', state: 'connected'});
  p.EV.account({integration: 'hitachi', state: 'none'});
  ok(asked('GET /api/info') === infos, "an account's unchanged state asks for nothing");
  p.EV.account({integration: 'hitachi', state: 'connected'});
  ok(asked('GET /api/info') === infos + 1, 'a changed one is looked up');
  await settle();
  p.S.info = info();

  // A search tells of every device it finds; the list is read once more for all.
  p.S.scr = 'add';
  p.S.disc = {candidates: [], running: true};
  const lists = asked('GET /api/units/discovered');
  for (let i = 0; i < 8; i++) p.EV.discovery({running: true});
  await settle();
  ok(asked('GET /api/units/discovered') === lists + 2, 'eight found at once take two reads of the list');

  // The search is over, its list not read yet: still looking, not "nothing here".
  p.S.disc = {candidates: [], running: true, failed: []};
  p.EV.discovery({running: false});
  ok(p.S.disc.running, 'a search that ends keeps looking until its list is read');
  p.S.scr = 'status';
  p.EV.discovery({running: false});
  ok(!p.S.disc.running, 'with no list on screen, the end of a search is taken as told');
  await settle();
  p.S.scr = 'add';

  // Leaving a unit's page ends the reads its polls ask for.
  p.S.scr = 'status';
  p.S.lastPoll = 7;
  p.EV.unit({unit: Object.assign({}, u)});
  ok(p.S.lastPoll === 7, "a unit's news doesn't make another screen poll");
  p.S.scr = 'unit';
  p.EV.unit({unit: Object.assign({}, u)});
  ok(p.S.lastPoll === 0, "a unit's news makes its own page poll");

  // The log: all of it once, then what is new, and all again after a restart.
  p.S.scr = 'logs';
  await p.loadLogs();
  await p.loadLogs();
  ok(p.S.logs.map((l) => l.seq).join() === '5,4,3,2,1' && p.S.logSeq === 5, 'later log reads add only new lines');
  await p.loadLogs();
  ok(p.S.logs.map((l) => l.seq).join() === '2,1' && p.S.logSeq === 2, 'after a restart the log starts over');
  await p.loadLogs();
  ok(p.S.logs.length === 2, 'a log read with nothing new changes nothing');

  // In the background: live updates and polls rest, the session is kept,
  // and all of it goes on when the page shows again.
  p.S.scr = 'status';
  p.wsStart();
  ok(p.sockets.length === 1, 'live updates start');
  p.document.hidden = true;
  p.onVisible();
  ok(!p.sockets[0].closed, 'a page just hidden keeps its live updates for now');
  p.rest();
  ok(p.sockets[0].closed, 'a page left in the background closes its live updates');
  const before = asked('GET /api/status'), kept = asked('GET /api/info');
  p.S.lastPoll = Date.now() - 300000;
  p.tick();
  await settle();
  ok(asked('GET /api/status') === before && asked('GET /api/info') === kept, 'and it polls no more');
  p.S.lastPoll = Date.now() - 700000;
  p.tick();
  await settle();
  ok(asked('GET /api/status') === before && asked('GET /api/info') === kept + 1, 'but keeps its session');
  p.onVisible(); // hidden, told again
  p.rest();
  p.document.hidden = false;
  p.onVisible();
  await settle();
  ok(p.sockets.length === 2 && asked('GET /api/status') === before + 1, 'shown again, it goes on at once');
  p.document.hidden = true;
  p.S.wait = {msg: '', then: '', from: Date.now()};
  p.rest();
  ok(!p.sockets[1].closed, 'waiting for a restart goes on in the background');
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

// A Dyson Hot+Cool is a climate unit whose cool mode only moves air: the
// page names the product, and never calls it cooling or an air conditioner.
function products() {
  const state = (mode) => ({power: true, mode, setpoint: 22, room: 24, fan: '4', swing_h: false, features: {}});
  const hot = (mode) => ({id: 'dyson:X', integration: 'dyson', name: 'Heater', brand: 'Dyson', kind: 'climate', protocol: 'Dyson',
    product: 'Purifier Hot+Cool', model: 'HP04', cool_air: true, supported: true, health: 'online', updated_s: 1, errors_today: 0,
    state: state(mode), show: {}, caps: {modes: ['heat', 'cool'], mode_names: [], fan: ['auto', '1', '2', '3', '4'], features: [],
      setpoint_min: 1, setpoint_max: 37, setpoint_step: 1, swing_h: true}});
  const ac = {id: 'daikin:X', integration: 'daikin', name: 'AC', brand: 'Daikin', kind: 'climate', protocol: 'DSIOT', product: null,
    model: 'RA', cool_air: false, supported: true, health: 'online', updated_s: 1, errors_today: 0, state: state('cool'), show: {},
    caps: hot().caps};
  const draw = (u, list) => {
    const p = load({});
    p.S.info = info();
    p.S.bridge = {platform: 'homekit', heap_free: 184320, heap_min: 144384, heap_total: 307200, uptime_s: 1};
    p.S.units = [u];
    p.S.ud = u;
    return [p, list ? p.V.status() : p.V.unit()];
  };
  const category = {homekit: 'Air conditioner', matter: 'Thermostat'};
  for (const platform of ['homekit', 'matter']) {
    const [p] = draw(hot('cool'));
    p.S.info.platform = platform;
    const h = p.V.unit();
    ok(h.includes(p.T('presAs') + '</span><span class="v">' + category[platform] + '<'), `${platform}: the home app's category is the accessory's, not the product's name`);
    ok(h.includes('Purifier Hot+Cool') && h.includes('HP04'), `${platform}: its page names the product and the model`);
  }
  let [p, h] = draw(hot('cool'));
  ok(h.includes(p.T('doing.air')) && !h.includes('Cooling to'), 'its cool mode is air, without a target');
  ok(/data-a="step"[^>]*disabled/.test(h), 'and the target can\'t be set in it');
  [p, h] = draw(hot('heat'));
  ok(h.includes('Heating to 22') && !/data-a="step"[^>]*disabled/.test(h), 'its heat mode has a target');
  [p, h] = draw(hot('cool'), true);
  ok(h.includes('Purifier Hot+Cool') && !h.includes(p.T('unitsHd')) && !h.includes('Cooling'), 'the device list names it and calls nothing an air conditioner');
  [p, h] = draw(ac);
  ok(h.includes('Cooling to 22') && h.includes(p.T('presAs') + '</span><span class="v">Thermostat<') && h.includes('>RA<'), 'an air conditioner still cools to its target');
  ok(h.includes(p.T('ck.id')) && !h.includes(p.T('ck.mac')), 'a unit without a MAC address has its device ID there');
  [p, h] = draw(Object.assign({}, ac, {mac: '02:00:00:00:00:01'}));
  ok(h.includes('02:00:00:00:00:01') && !h.includes(p.T('ck.id')), 'and one with it has that alone');
  ok(/data-a="mode"/.test(h) && !h.includes('whole system'), 'a unit with a mode of its own offers its modes');
  [p, h] = draw(Object.assign({}, ac, {mode_by: 'Living <Room>', mode_by_id: null}));
  ok(!/data-a="mode"/.test(h) && h.includes('<b>Cool</b>') && h.includes('Change it in Living &#60;Room&#62;.') && !h.includes('data-v="#unit/'),
    'a zone whose mode another one sets shows the mode and where to change it, without buttons');
  [p, h] = draw(Object.assign({}, ac, {mode_by: '', mode_by_id: null}));
  ok(!/data-a="mode"/.test(h) && h.includes('on the ' + ac.brand + ' thermostat or in its app'), 'and where nobody knows which zone that is, says so');
  [p, h] = draw(Object.assign({}, ac, {mode_by: 'Living Room', mode_by_id: 'airzone:020000f20002-1-1'}));
  ok(/<button[^>]*data-a="nav" data-v="#unit\/airzone(:|%3A)020000f20002-1-1"/.test(h) && !/data-a="mode"/.test(h), 'and leads to the zone that sets it when the bridge has it');
  ok(/data-a="power"/.test(h) && !/data-a="step"[^>]*disabled/.test(h), 'its power and target stay its own');
  [p, h] = draw(ac, true);
  ok(h.includes(p.T('unitsHd')) && h.includes('DSIOT'), 'and is listed as one, by its protocol');
  ok(h.includes('180 KB (60%, lowest 141 KB)'), 'free memory has its percentage');
  p.S.bi = {hardware: {psram: 4194304}, memory: {heap_free: 184320, heap_min: 144384, heap_total: 307200, heap_largest: 1024, psram_free: 3900000}};
  h = p.V.info();
  ok(h.includes('180 KB (60%)') && h.includes('141 KB (47%)') && h.includes('3809 KB (92%)'), 'on Bridge Information too');
  ok(p.candRow(dev('dyson', {product: 'Purifier Cool'})).includes('Purifier Cool'), 'the search names the product too');
}

// Status: a row per unit, with what is wrong said by the fact itself, and
// the way to add one more at the title's right.
function statusPage() {
  const unit = (o) => Object.assign({id: 'daikin:X', name: 'AC', brand: 'Daikin', kind: 'climate', protocol: 'DSIOT', supported: true,
    health: 'online', updated_s: 12, errors_today: 0, silent_s: null, state: {power: true, mode: 'cool', setpoint: 26, room: 27.5}}, o);
  const draw = (us, o) => {
    const p = load({});
    p.S.info = Object.assign(info(), o);
    p.S.bridge = {platform: 'homekit', heap_free: 184320, heap_min: 144384, heap_total: 307200, uptime_s: 1};
    p.S.units = us;
    return [p, p.V.status()];
  };
  const add = /<button type="button" class="pill pri" data-a="nav" data-v="#add" aria-label="Add Devices">/;
  let [p, h] = draw([unit()]);
  ok(add.test(h) && (h.match(/data-v="#add"/g) || []).length === 1, 'a device is added from the title, and nowhere else');
  ok(h.indexOf('data-v="#add"') < h.indexOf('data-v="#unit/'), 'above the list, however long it is');
  ok(h.includes('<span class="tile ut on">') && !h.includes('class="dot c-'), 'a running unit has its mark lit, and no dot');
  ok(h.includes('<span class="facts"><span>updated 12 s ago</span></span>'), 'all is well: one fact, in no colour');
  ok(!/data-v="#unit[^]*?role="switch"/.test(h), 'and no switch in the list');
  [p, h] = draw([unit({state: {power: true, mode: 'heat', setpoint: 22, room: 20}}), unit({id: 'daikin:Y', state: {power: false, mode: 'heat', setpoint: 22, room: 20}})]);
  ok(h.includes('tile ut on warm') && h.includes('<span class="tile ut">'), 'warm while it heats, unlit while it is off');
  [p, h] = draw([unit({health: 'errors', errors_today: 2})]);
  ok(h.includes('<span>updated 12 s ago</span><span class="warn">2 errors today</span>'), 'errors take the colour, not the update');
  [p, h] = draw([unit({health: 'offline', silent_s: 240, errors_today: 14})]);
  ok(h.includes('<span class="bad">no reply for 4 min</span><span>14 errors today</span>') && h.includes('<span class="tile ut">'), 'silence takes it, and the mark goes out');
  [p, h] = draw([unit({supported: false, state: null, health: 'unknown'})]);
  ok(h.includes(p.T('unsupNote')) && h.includes('<span class="tile ut">'), 'a unit this version does not know is kept, and says so');
  [p, h] = draw([]);
  ok(!add.test(h) && h.includes(p.T('noUnits')) && h.includes('data-v="#add">Add Devices</button>'), "an empty list has the button itself, instead of the title's");
  p.S.bridge = null;
  ok(p.V.status().includes('class="r sk"') && !p.V.status().includes(p.T('noUnits')), 'a list still loading shows its shape, not an empty one');
  p.A.restartAsk();
  ok(!p.SHEETS.ask(p.S.sheet).includes('bred'), 'a restart takes nothing away, so its button is not red');
  p.S.ssid = 'x';
  ok(!p.V.pw().includes('class="grow"'), "Join is right under the password, clear of the phone's keyboard");
  ok(!/ style="(?!--d:|height:|width:)/.test(js), 'looks are in the style sheet, only measures in the page');
}

// A device keeps its place on Status whatever order the bridge gives, which
// can change with a restart.
async function unitOrder() {
  const unit = (id, name, o) => Object.assign({id, name, brand: 'Daikin', kind: 'climate', protocol: 'DSIOT', supported: true,
    health: 'online', updated_s: 12, errors_today: 0, silent_s: null, state: {power: false}}, o);
  const us = [unit('daikin:5', 'Room 10'), unit('daikin:3', 'bedroom'), unit('mhi:1', 'Room 2'), unit('daikin:9', 'AC'), unit('daikin:4', 'AC'), unit('daikin:7', 'Study')];
  const want = 'daikin:4 daikin:9 daikin:3 mhi:1 daikin:5 daikin:7';
  let given = us;
  const p = load({'GET /api/status': () => ({bridge: {platform: 'homekit', heap_free: 184320, heap_min: 144384, heap_total: 307200, uptime_s: 1}, units: given}),
    'GET /api/mqtt': {enabled: false, state: 'off'}, 'GET /api/units/daikin%3A4': {name: 'AC', mqtt_topic: 'ac', kind: 'climate'}});
  p.S.info = info();
  const rows = () => (p.V.status().match(/data-v="#unit\/[^"]+/g) || []).map((x) => decodeURIComponent(x.slice(14))).join(' ');
  p.ENTER.status();
  await settle();
  ok(rows() === want, 'devices are listed by name, numbers by their value and equal names by unit ID: ' + rows());
  given = us.slice().reverse();
  p.EV.units();
  await settle();
  ok(p.S.units[0].id === 'daikin:7' && rows() === want, 'and the same after a restart that turned them round');
  p.EV.unit({unit: unit('daikin:3', 'bedroom', {health: 'offline', silent_s: 240})});
  ok(rows() === want, 'one that stops answering stays where it is');
  p.EV.unit({unit: unit('daikin:3', 'Tatami')});
  ok(rows() === 'daikin:4 daikin:9 mhi:1 daikin:5 daikin:7 daikin:3', 'a new name moves it to its place');
  p.EV.unit({unit: unit('dyson:1', 'Hall')});
  ok(rows() === 'daikin:4 daikin:9 dyson:1 mhi:1 daikin:5 daikin:7 daikin:3', 'and a new device has its own at once');
  p.S.units[1].name = null;
  ok(rows().split(' ').length === 7, 'one without a name is listed all the same');
  given = us;
  p.S.units = [];
  await p.ENTER.mqtt();
  await settle();
  ok(p.S.mqUnit && p.calls.some((c) => c[0] === 'GET /api/units/daikin%3A4'), "MQTT's example is the first of them");
}

// A MAC address is shown with a button that copies the address alone.
function macCopy() {
  const p = load({}), mac = '02:00:00:00:0a:1b', took = [];
  let lets = true, focused = 0;
  p.S.info = info();
  const h = p.macRow(p.t('bi.mac'), mac, p.t('macV', {mac, id: '0A1B'}));
  ok(h.includes('02:00:00:<wbr>00:0a:1b <span class="wh">(bridge ID 0A1B)</span>') && h.includes('data-a="copyMac" data-v="' + mac + '"') && h.includes('aria-label="Copy MAC Address"'), "the bridge's address has its button, for the address without the ID");
  ok((js.match(/ macRow\(t\('(ck|bi)\.mac'\)/g) || []).length === 2 && !/[^c]row\(t\('ck\.mac'\)/i.test(js), 'so has a device\'s');
  Object.assign(p.document, {
    activeElement: {focus: () => { focused++; }}, body: {appendChild: () => {}, removeChild: () => {}},
    createElement: () => { const e = {style: {}, setAttribute: () => {}, select: () => took.push(e.value), setSelectionRange: () => {}}; return e; },
    execCommand: () => lets
  });
  p.A.copyMac(mac);
  ok(took[0] === mac && p.S.toast === p.t('copied') && !p.S.sheet && focused === 1, 'copied, said, and the button keeps the focus');
  p.S.toast = '';
  lets = false;
  p.A.copyMac(mac);
  ok(!p.S.toast && p.S.sheet.k === 'text' && p.S.sheet.text === mac && p.S.focusId === 'cptext', 'a browser that refuses gets the address in a sheet, not "Copied"');
}

// ---- Changes on a device's page ------------------------------------------------

const UNIT = {id: 'daikin:1', kind: 'climate', name: 'Room', health: 'online', supported: true,
  caps: {setpoint_min: 16, setpoint_max: 30, setpoint_step: 0.5, modes: ['cool']}, state: {power: true, mode: 'cool', setpoint: 26}};
const unit = (setpoint) => Object.assign({}, UNIT, {state: Object.assign({}, UNIT.state, {setpoint})});
// Timers up to 3 s run at once here; this lets them and their answers pass.
const later = async () => { await new Promise((r) => setTimeout(r, 10)); await settle(); };
function onUnit(routes) {
  const p = load(routes);
  p.S.info = info();
  p.S.scr = 'unit';
  p.S.arg = UNIT.id;
  p.S.ud = unit(26);
  p.S.now = Date.now();
  return p;
}
async function taps() {
  const url = 'POST /api/units/daikin%3A1/command';
  const sent = (p) => p.calls.filter((c) => c[0] === url).map((c) => JSON.stringify(c[1]));
  let p = onUnit({[url]: [202, {}]});
  p.A.step(1);
  await later();
  p.A.step(1); // waits for the taps to stop
  p.S.ud = unit(26.5);
  p.settle(p.S.ud); // the answer to the first tap
  await later();
  ok(sent(p).join() === '{"setpoint":26.5},{"setpoint":27}', 'a tap made while the first is answered is sent too: ' + sent(p));
  p.settle(unit(26.5));
  ok(p.S.pend[UNIT.id], 'and waits for its own answer, not the one before');
  p.settle(unit(27));
  ok(!p.S.pend[UNIT.id], 'which ends it');

  let answer;
  p = onUnit({[url]: () => answer});
  answer = [409, {error: 'unit_offline'}];
  p.A.power();
  p.A.step(1);
  await later();
  ok(!p.S.pend[UNIT.id] && p.S.toast, 'a refused change is dropped, and said');
}

// An answer that comes when the person is somewhere else changes nothing there.
async function lateAnswers() {
  let p = onUnit({'GET /api/units/daikin%3A1': UNIT});
  const other = Object.assign({}, UNIT, {id: 'daikin:2'});
  p.POLL.unit[2]();
  p.S.arg = 'daikin:2';
  p.S.ud = other;
  await later();
  ok(p.S.ud === other, 'a late answer doesn\'t replace the device on screen');

  p = load({'PUT /api/units': {}});
  p.S.info = info();
  p.S.scr = 'add';
  p.S.disc = {candidates: [dev('mhi', {})]};
  p.S.sel[p.S.disc.candidates[0].id] = true;
  p.A.addUnits();
  p.S.scr = 'status';
  await later();
  ok(p.S.scr === 'status' && p.S.toast && !p.calls.some((c) => /platform/.test(c[0])), 'leaving Add Devices early stays out of setup');
}

// The bridge's own settings have a page: Bridge Information only says how
// the bridge is, but for the usage statistics' switch.
async function ownPage() {
  const net = {hostname: 'Hall', default_hostname: 'kazebridge32-test', ipv4: {mode: 'static', ip: '192.0.2.30', netmask: '255.255.255.0', gateway: '192.0.2.1', dns: ''},
    current: {ip: '192.0.2.30', netmask: '255.255.255.0', gateway: '192.0.2.1', dns: '192.0.2.1'}};
  let up = false;
  const p = load({'GET /api/network': () => (up ? net : [503, {error: 'busy'}]), 'GET /api/timezone': {auto: true, name: 'Asia/Taipei', offset_min: 480},
    'GET /api/bridge': {network: {ssid: 'Home', rssi: -50}, hardware: {}, memory: {}, running: {}, firmware: {}, services: {}}, 'GET /api/bridge/debug': [500, {}],
    'PUT /api/network': net, 'POST /api/restart': {}});
  p.S.info = Object.assign(info(), {admin: 'set', hostname: 'Hall.local', via: 'home', usage: {share: true, seen: true}});
  p.S.bridge = {platform: 'homekit', heap_free: 1, heap_min: 1, heap_total: 2, uptime_s: 1};
  p.S.scr = 'net';
  p.ENTER.net();
  ok(p.V.net().includes('class="r sk"'), 'a page still loading shows its shape');
  await settle();
  ok(!p.V.net().includes('id="hn"') && p.V.net().includes('data-a="chgNet"'), 'without the settings\' answer the rest is there');
  up = true;
  p.POLL.net[2]();
  await settle();
  const set = ['id="hn"', 'data-a="ipm"', 'id="ip"', 'data-a="chgNet"', p.T('pwHd'), 'data-a="tzSave"'];
  let h = p.V.net();
  ok(set.every((x) => h.includes(x)), 'they are asked for again: ' + set.filter((x) => !h.includes(x)));
  ok(!h.includes('id="us-sw"') && !h.includes('data-a="restartAsk"'), 'and nothing else is on it');
  p.S.v.hn = 'Attic';
  p.POLL.net[2]();
  await settle();
  ok(p.S.v.hn === 'Attic', 'the live signal leaves a name being typed alone');
  h = p.V.info();
  ok(!set.some((x) => h.includes(x)) && h.includes('id="us-sw"') && !h.includes('data-a="restartAsk"'), 'Bridge Information sets none of them');
  ok(h.indexOf(p.T('ig.svc')) < h.indexOf('id="us-sw"'), 'and what there is to read comes first');
  p.location.hash = '#net';
  p.A.chgNet();
  ok(p.S.scr === 'wifi' && p.view().includes('data-a="back"'), 'Change Network opens the networks');
  p.location.hash = '#x';
  p.A.back();
  ok(p.location.hash === '#net', 'and goes back to its page, not ' + p.location.hash);
  p.S.scr = 'net';
  p.location.hostname = '192.0.2.30';
  p.S.v.ip = '192.0.2.31';
  p.A.ipGo();
  await settle();
  ok(p.S.wait && p.S.wait.then === '#net' && p.S.wait.url === 'http://192.0.2.31', 'a new address opens it there');
  for (const [scr, then] of [['settings', '#settings'], ['pairing', '#pairing'], ['pair', '']]) {
    p.S.wait = null;
    p.S.scr = scr;
    p.A.restartGo();
    await settle();
    ok(p.S.wait && p.S.wait.then === then, 'a restart asked for on ' + scr + ' comes back there');
  }
}

// Four tabs, and everything there is to set up under Settings.
function settingsTab() {
  const at = (o, dyson) => {
    const p = load({});
    p.S.info = Object.assign(info(dyson), {admin: 'set', hostname: 'Hall.local', wifi_ssid: 'Home', version: '1.2.3', via: 'home'}, o);
    p.S.bridge = {platform: p.S.info.platform, controllers: 2, heap_free: 1, heap_min: 1, heap_total: 2, uptime_s: 1};
    p.S.scr = 'settings';
    return p;
  };
  const order = (h, l) => l.map((x) => h.indexOf(x)), rises = (a) => a.every((x, i) => x > (i ? a[i - 1] : 0));
  let p = at({}, {state: 'connected', user: 'user@example.com'}), h = p.V.settings();
  const want = ['data-v="#fw"', 'data-v="#net"', 'data-v="#info"', 'data-v="#pairing"', 'data-a="platAsk" data-v="homekit"', 'data-a="platAsk" data-v="off"', 'data-a="acct" data-v="dyson"', 'data-a="acctPick"',
    'data-a="bkAsk"', 'data-a="rsrPick"', 'data-a="restartAsk"', 'data-a="logout"', 'data-a="erAsk"'];
  ok(rises(order(h, want)), 'Settings has all of it, in order: ' + order(h, want));
  ok(h.includes('1.2.3') && h.includes('Hall.local') && h.includes(p.Tn('platMt', 2)), 'with the version, the name and the controllers');
  ok(!/<input|<select|role="switch"/.test(h), 'and is a list, not a form');
  ok(rises(order(p.view().slice(p.view().indexOf('<nav')), ['#status', '#mqtt', '#settings', '#logs'].map((x) => 'data-v="' + x + '"'))), 'the tabs are Status, MQTT, Settings, Logs');
  const st = p.V.status();
  ok(!want.some((x) => st.includes(x)), 'Status shows none of it: ' + want.filter((x) => st.includes(x)));
  for (const s of ['fw', 'net', 'info', 'pairing']) {
    p.S.scr = s;
    const v = p.view();
    ok(v.includes('data-a="back"') && /data-v="#settings" aria-current="page"/.test(v), s + ' is a page under Settings');
  }
  p.S.scr = 'fw';
  p.S.fw = {version: '1.2.3', channel: 'stable', channels: ['stable'], ota: {phase: 'idle'}};
  ok(!/data-a="(bkAsk|rsrPick|erAsk)"/.test(p.V.fw()) && p.V.fw().includes('id="fw-only"'), 'Firmware is about firmware');
  p.S.scr = 'pairing';
  p.S.pairing = {platform: 'matter', code: '1'};
  ok(p.V.pairing().includes('>' + p.T('pairCode') + '</h1>'), 'Pairing Code has the title of its row');
  p.S.scr = 'pair';
  ok(p.V.pair().includes('>' + p.T('pairTitleMt') + '</h1>'), 'setup says what the code is for');

  p = at({});
  p.S.bridge = null;
  h = p.V.settings();
  ok(h.includes(p.T('pn.matter')) && !h.includes(p.T('platMt0')), "it doesn't say \"not paired\" before the bridge has answered");
  p.calls.length = 0;
  p.ENTER.settings();
  ok(['GET /api/info', 'GET /api/status'].every((x) => p.calls.some((c) => c[0] === x)), 'opening it asks for the name, the network and the controllers');

  h = at({admin: 'declined'}).V.settings();
  ok(h.includes(p.T('noPwRow')) && !h.includes('data-a="logout"'), 'without a password it says so and has nothing to sign out of');
  h = at({platform: null, platforms: ['homekit']}).V.settings();
  ok(!h.includes('#pairing') && !h.includes('platAsk'), 'no code before a platform is chosen');
  h = at({platform: 'homekit', platforms: ['homekit'], integrations: [BRANDS[0]]}).V.settings();
  ok(h.includes('#pairing') && h.split('data-a="platAsk"').length === 2 && h.includes('data-a="platAsk" data-v="off"') && !h.includes(p.T('acctHd')),
    'one platform can only be turned off, and brands without accounts have no heading');

  // What needs the person is on Status: one account opens there, several
  // lead to their rows.
  p = at({}, {state: 'error', user: 'user@example.com'});
  ok(/data-a="acct" data-v="dyson"/.test(p.V.status()), 'an account to sign in to again opens from Status');
  p.S.info.integrations[1].account.state = 'error';
  h = p.V.status();
  ok((h.match(/class="alert w"/g) || []).length === 1 && /class="alert w" data-a="accts"/.test(h), 'two are one line that leads to their rows');

  // Under the devices, the way to the accounts: what they are for, or whose.
  h = p.V.status();
  ok(h.includes('data-a="accts"><span class="mg">') && h.includes('>Panasonic, Dyson<') && !h.includes(p.T('acctGo')), 'Status names the accounts in use');
  p = at({});
  h = p.V.status();
  ok(h.includes(p.T('acctGo')) && h.indexOf('data-a="accts"') > h.indexOf('data-a="nav" data-v="#add"'), 'without one it says what an account is for');
  p.location.hash = '#status';
  p.A.accts();
  p.heard.hashchange();
  ok(p.S.scr === 'settings' && p.S.focusId === 'accts' && p.V.settings().includes('id="accts"'), 'and leads to their group on Settings');
  p.heard.hashchange();
  p.S.focusId = null;
  p.A.nav('#settings');
  ok(p.S.focusId === null, 'the tab opens Settings at its top');
  ok(!at({integrations: [BRANDS[0]]}).V.status().includes('data-a="accts"'), 'a bridge without account brands has no such row');
}

// HomeKit and Matter turned off: nothing speaks of a home app or a pairing
// code, and the way back on is on Settings.
async function turnedOff() {
  const KINDS = {homekit: null, matter: ['climate']};
  const at = (platform, platforms, routes) => {
    const p = load(routes || {});
    p.S.info = Object.assign(info({state: 'connected', user: 'user@example.com', units: 2}), {admin: 'set', via: 'home', platform, platforms, platform_kinds: KINDS});
    p.S.bridge = {platform, controllers: 0, mqtt: 'off', heap_free: 1, heap_min: 1, heap_total: 2, uptime_s: 1};
    p.S.units = [{id: 'daikin:9', name: 'Dry', kind: 'dehumidifier', integration: 'daikin'}];
    p.S.scr = 'settings';
    return p;
  };
  const asks = (h) => (h.match(/data-a="platAsk" data-v="[a-z]+"/g) || []).map((x) => x.slice(25, -1)).join();
  const BOTH = ['homekit', 'matter'];
  ok(asks(at('homekit', BOTH).V.settings()) === 'matter,off' && asks(at('matter', BOTH).V.settings()) === 'homekit,off', 'a platform can be switched or turned off');
  ok(asks(at('off', BOTH).V.settings()) === 'homekit,matter' && asks(at('off', ['homekit']).V.settings()) === 'homekit', 'turned off, any the image has can be turned on');
  let p = at('off', BOTH), h = p.V.settings();
  ok(!h.includes('#pairing') && h.includes('>' + p.T('pn.off') + '<') && h.includes(p.T('platOffNote')), 'there is no code, and it says what off means');
  ok(p.V.status().includes('>' + p.T('pn.off') + '<') && !p.V.status().includes(p.T('platNone')), 'Status says Off, not that nothing was chosen');

  // Each question says what it does, and only a platform hides devices.
  const lead = (from, to, mqtt) => {
    p = at(from, BOTH);
    p.S.bridge.mqtt = mqtt || 'off';
    p.A.platAsk(to);
    return p.S.sheet;
  };
  let q = lead('homekit', 'off');
  ok(q.title === p.t('platOffTitle', {from: p.t('pn.homekit')}) && q.label === p.t('platOffGo') && !q.red && !q.lead.includes('Dry') && !q.lead.includes(p.t('platOffMqtt')), 'turning off asks first');
  ok(q.lead.includes(p.t('pa.homekit')) && q.lead.includes(p.bridgeName()), 'and names the app and what to remove there');
  ok(lead('homekit', 'off', 'connected').lead.endsWith(p.t('platOffMqtt')), 'and says that MQTT goes on, when it is on');
  q = lead('off', 'matter');
  ok(q.title === p.t('platOnTitle', {to: 'Matter'}) && q.label === p.t('platOnGo') && q.lead.includes('Dry'), 'turning on names the devices it has no place for');
  q = lead('homekit', 'matter');
  ok(q.title === p.t('switchTitle', {to: 'Matter'}) && q.label === p.t('switchBtn') && q.lead.includes('Dry'), 'switching asks as before');

  for (const [from, to, then] of [['matter', 'off', '#settings'], ['off', 'homekit', '#pairing']]) {
    p = at(from, BOTH, {'PUT /api/platform': [202, {}]});
    p.A.platAsk(to);
    p.A.platGo();
    await settle();
    ok(p.calls.some((c) => c[0] === 'PUT /api/platform' && c[1].platform === to) && p.S.wait && p.S.wait.then === then, to + ' is sent, and the page comes back to ' + then);
  }

  // A bookmark of the code leads to where it can be turned on.
  p = at('off', BOTH, {'GET /api/pairing': [409, {error: 'no_platform'}]});
  p.location.hash = '#pairing';
  p.go('pairing');
  await settle();
  ok(p.calls.some((c) => c[0] === 'replace' && c[1] === '#settings') && !p.S.toast, 'the code\'s own address leads to Settings');

  // A device's page and the questions name no home app.
  p = onUnit({});
  p.S.info = at('off', BOTH).S.info;
  ok(!p.V.unit().includes(p.t('presAs')), 'a device has no place in a home app to show');
  p.A.removeAsk();
  ok(p.S.sheet.lead === p.t('removeLead', {app: p.t('pa.off')}), 'removing one names this page');
  p.S.sheet = {k: 'acct', id: 'dyson', out: true};
  h = p.SHEETS.acct(p.S.sheet);
  ok(h.includes(p.Tn('acctOutOff', 2)) && !h.includes(p.T('appHk')), 'signing out names no home app');

  // Setup: chosen like the others, only stored, and the step of the home
  // app falls away.
  p = load({'PUT /api/platform': {}, 'PUT /api/units': {}, 'POST /api/setup/finish': {}});
  p.S.info = Object.assign(info(), {mode: 'setup', platform: null, platforms: BOTH, admin: 'set', via: 'home'});
  p.S.scr = 'choose';
  h = p.view();
  ok((h.match(/role="radio"/g) || []).length === 3 && h.includes(p.T('stepOf', {n: 3, m: 5, name: p.tl('stepNames')[2]})), 'setup offers it as a third choice');
  p.A.plat('off');
  p.A.platCont();
  await settle();
  ok(p.S.scr === 'discover' && p.S.info.platform === 'off' && p.view().includes(p.T('stepOf', {n: 4, m: 4, name: p.tl('stepNames')[3]})), 'then the devices are the last step');
  p.S.disc = {candidates: [dev('mhi', {})]};
  p.S.sel[p.S.disc.candidates[0].id] = true;
  p.A.addUnits();
  await settle();
  ok(p.S.scr === 'done' && !p.calls.some((c) => /platform\/start|pairing/.test(c[0])), 'after which setup is done, with no code');
  h = p.V.done();
  ok(h.includes(p.T('doneOff')) && h.includes('>' + p.T('pn.off') + '<') && !h.includes(p.T('appHk')), 'and says where the devices are controlled');
}

// Setup doesn't need a device: when none can be chosen, or the person wants
// to add them another day, it ends without one and without pairing.
async function setupWithoutDevices() {
  const unsup = {id: 'panasonic:x', integration: 'mhi', name: 'X', kind: 'climate', status: 'unsupported'};
  const at = (platform, api) => {
    const p = load(Object.assign({'PUT /api/units': {}, 'POST /api/setup/finish': {}, 'POST /api/platform/start': {}}, api));
    p.S.info = Object.assign(info(), {mode: 'setup', platform, platforms: ['homekit', 'matter'], admin: 'set', via: 'home'});
    p.S.scr = 'discover';
    p.S.disc = {candidates: [unsup]};
    return p;
  };
  const went = (p) => p.calls.map((c) => c[0]).filter((c) => /units$|finish|start|pairing/.test(c));
  let p = at('homekit');
  let h = p.view();
  ok(/<button[^>]*disabled[^>]*data-a="addUnits"|data-a="addUnits"[^>]*disabled/.test(h) && /class="b b3"[^>]*data-a="addLater"|data-a="addLater"[^>]*class="b b3"/.test(h) && h.includes(p.T('addLater')), 'with nothing to choose, there is a way on');
  p.A.addLater();
  await settle();
  ok(p.S.scr === 'done' && went(p).join() === 'POST /api/setup/finish,POST /api/platform/start', 'it ends setup, then starts the platform, and adds and pairs nothing');
  ok(p.S.info.mode === 'normal', 'Settings are open from then on');
  h = p.V.done();
  ok(h.includes(p.T('doneNone', {app: p.t('appHk')})) && !h.includes(p.Tn('doneAny', 0, {app: p.t('appHk')})), 'the last page says what is left to do');
  ok(!h.includes('data-a="restartGo"'), 'and nothing of a failure');

  p = at('matter', {'POST /api/platform/start': [500, {error: 'platform_failed'}]});
  p.A.addLater();
  await settle();
  h = p.V.done();
  ok(h.includes(p.T('platFail', {p: p.t('pn.matter')})) && h.includes('data-a="restartGo"'), 'a platform that fails to start is said there, with the restart');

  p = at('off');
  p.A.addLater();
  await settle();
  h = p.V.done();
  ok(went(p).join() === 'POST /api/setup/finish' && h.includes(p.T('doneNoneOff')) && !h.includes(p.T('appHk')), 'off, nothing starts and no home app is named');

  // Once a device is on the bridge, Continue is the way on; Add Devices on
  // the settings pages has its tabs.
  p = at('homekit');
  p.S.disc = {candidates: [Object.assign({}, unsup, {status: 'ready', added: true})]};
  ok(!p.view().includes('data-a="addLater"') && p.view().includes(p.T('cont')), 'not once one was added');
  p = at('homekit');
  p.S.info.mode = 'normal';
  p.S.scr = 'add';
  ok(!p.view().includes('data-a="addLater"'), 'nor on Add Devices');
}

// A new version shows on every page: a mark on the tab that leads to
// Firmware, and its number on the row there. The bridge looks for it; the
// page asks nobody.
async function newVersion() {
  const found = {latest: '1.3.0', available: true, newer: true, back: false, notes: []};
  let check = [200, found];
  const fw = {version: '1.2.3', slot: 'ota_0', channel: 'stable', channels: ['stable', 'beta'], ota: {phase: 'idle'}};
  const p = load({'POST /api/firmware/check': () => check, 'GET /api/firmware': fw});
  const nav = () => p.view().slice(p.view().indexOf('<nav')), marks = () => (nav().match(/class="nd"/g) || []).length;
  const said = p.T('tabNew', {tab: p.t('tab.settings')});
  p.S.info = Object.assign(info(), {admin: 'set', version: '1.2.3', via: 'home', update: null});
  p.S.bridge = {platform: 'matter', controllers: 0};
  p.S.logs = [];
  p.S.logHold = [];
  p.S.scr = 'status';
  ok(!marks() && !nav().includes('aria-label="' + said), 'no mark without a new version');
  p.EV.ota({type: 'ota', phase: 'idle', update: '1.3.0'});
  for (const s of ['status', 'mqtt', 'settings', 'logs', 'net', 'info']) {
    p.S.scr = s;
    ok(marks() === 1 && /data-v="#settings"[^>]*aria-label="[^"]+"[^>]*><b class="ni"><svg.*?<\/svg><i class="nd">/.test(nav()) && nav().includes(said), s + ' shows it, on the Settings tab, and says it');
  }
  p.S.scr = 'settings';
  ok(p.V.settings().includes('<span class="t2 ok">' + p.T('fwNew', {v: '1.3.0'}) + '</span>'), 'the row names the version');
  ok(!p.S.sheet && !p.calls.length, 'nothing opens, and nothing was asked');
  p.EV.ota({type: 'ota', phase: 'download', pct: 3});
  ok(marks() === 1, 'an event without the field changes nothing');
  p.EV.ota({type: 'ota', phase: 'idle', update: null});
  ok(!marks() && !p.V.settings().includes('class="t2 ok"'), 'it goes when the version does');

  // Found while the page was in the background or cut off: it connects
  // again, and the first message says so.
  p.EV.hello({type: 'hello', seq: 9, update: '1.3.0'});
  ok(marks() === 1, 'a page that was away has it once it connects again');
  p.EV.hello({type: 'hello', seq: 9});
  ok(marks() === 1, 'a first message without the field changes nothing');
  p.EV.hello({type: 'hello', seq: 9, update: null});
  ok(!marks(), 'or loses it');

  // The Firmware page's own check says the same, without live updates too.
  p.S.scr = 'fw';
  p.S.fw = Object.assign({}, fw);
  p.A.fwCheck();
  await later();
  ok(marks() === 1, 'a check on the Firmware page brings it');
  check = [502, {error: 'check_failed'}];
  p.A.fwCheck();
  await later();
  ok(marks() === 1, 'one that fails leaves it');
  check = [200, Object.assign({}, found, {newer: false, back: true})];
  p.A.fwCheck();
  await later();
  ok(!marks(), 'the way back to an official version is no new version');

  // What the bridge finds while the page is open replaces what it showed.
  check = [200, found];
  const asked = () => p.calls.filter((c) => c[0] === 'POST /api/firmware/check').length, was = asked();
  p.EV.ota({type: 'ota', phase: 'idle', update: '1.3.0'});
  await later();
  ok(asked() === was + 1 && p.S.fwChk.latest === '1.3.0' && p.S.fwChk.newer, 'the Firmware page reads the notes of the version found');
  p.EV.ota({type: 'ota', phase: 'idle', update: '1.3.0'});
  await later();
  ok(asked() === was + 1, 'once');
}

// Back shares the browser's history: it never leaves the page behind for
// the browser's own Back to open again.
function backs() {
  const p = load({});
  const go = (hash) => { p.location.hash = hash; p.heard.hashchange(); };
  p.S.info = Object.assign(info(), {admin: 'set'});
  p.S.scr = 'settings';
  p.location.hash = '#settings';
  p.A.nav('#fw');
  p.heard.hashchange();
  ok(p.S.scr === 'fw' && p.history.state && p.history.state.from === '#settings', 'a page knows the one it was opened from');
  p.A.back();
  ok(p.calls.some((c) => c[0] === 'back') && !p.calls.some((c) => c[0] === 'replace'), 'Back goes back to it');
  p.calls.length = 0;
  p.history.state = null; // opened from a bookmark
  go('#net');
  p.A.back();
  ok(p.location.hash === '#settings' && p.calls.some((c) => c[0] === 'replace') && !p.calls.some((c) => c[0] === 'back'), 'a page opened by its address makes way for the one above it');
  p.history.state = {from: '#logs'};
  go('#info');
  p.A.back();
  ok(p.location.hash === '#settings', 'and so does one opened from another tab');
  p.calls.length = 0;
  p.history.state = {from: '#unit/airzone%3A2'};
  go('#unit/airzone%3A1');
  p.A.back();
  ok(p.calls.some((c) => c[0] === 'back') && !p.calls.some((c) => c[0] === 'replace'), 'a device opened from another one goes back to that one');
  p.history.state = {from: '#status'};
  p.location.hash = '';
  p.A.nav('#unit/daikin%3A1');
  p.heard.hashchange();
  ok(p.history.state.from === '#status', 'the address without a hash is Status');
  for (const [hash, scr] of [['#fw', 'fw'], ['#net', 'net'], ['#info', 'info'], ['#pairing', 'pairing'], ['#mqtt', 'mqtt'], ['#logs', 'logs'], ['#settings', 'settings'], ['#other', 'status']]) {
    go(hash);
    ok(p.S.scr === scr, hash + ' opens ' + scr);
  }
}

// The bridge's name keeps its capitals, and the address is the same without.
async function names() {
  const at = async (host, name) => {
    const p = load({'PUT /api/network': (b) => ({hostname: b.hostname})});
    p.S.info = Object.assign(info(), {hostname: 'Hall-Bridge.local'});
    p.S.scr = 'net';
    p.location.hostname = host;
    const el = {id: 'hn', value: name, getAttribute: () => null};
    p.I.v(name, el);
    p.A.hnSave();
    await settle();
    ok(el.value === name && p.calls.some((c) => c[0] === 'PUT /api/network' && c[1].hostname === name), name + ' is saved as typed');
    return p;
  };
  let p = await at('hall-bridge.local', 'Living-Room');
  ok(p.S.wait && p.S.wait.url === 'http://Living-Room.local', 'a page at the old name moves to the new one');
  p = await at('hall-bridge.local', 'HALL-Bridge');
  ok(!p.S.wait && p.S.net.hostname === 'HALL-Bridge' && p.S.info.hostname === 'HALL-Bridge.local', 'only the capitals changed: the page stays');
  p = await at('192.0.2.7', 'Living-Room');
  ok(!p.S.wait && p.S.net.hostname === 'Living-Room', 'a page at the IP address stays');
  for (const [name, good] of [['Living-Room', true], ['A', true], ['living_room', false], ['客廳', false]]) {
    p.S.v.hn = name;
    ok(p.V.name().includes(p.T('hostBad')) !== good, name + (good ? ' is a name' : ' is refused'));
  }
}

// The browser tab says which bridge it is.
async function titles() {
  for (const [host, want] of [['kazebridge32-7f3a.local', 'KazeBridge32 - 7F3A'], ['KazeBridge32-7F3A.local', 'KazeBridge32 - 7F3A'], ['Hall.local', 'KazeBridge32 - Hall'],
    ['KazeBridge32.local', 'KazeBridge32'], ['kazebridge32.local', 'KazeBridge32'], ['KazeBridge32-Hall.local', 'KazeBridge32 - KazeBridge32-Hall'], [undefined, 'KazeBridge32 - 7F3A']]) {
    const p = load({'GET /api/info': Object.assign(info(), {bridge_id: '7F3A', hostname: host})});
    await p.boot();
    ok(p.document.title === want, (host || 'no name') + ' is ' + want + ' in the tab, not ' + p.document.title);
  }
  const p = load({'PUT /api/network': (b) => ({hostname: b.hostname})});
  p.S.info = Object.assign(info(), {bridge_id: '7F3A', hostname: 'Hall.local'});
  p.S.scr = 'net';
  for (const [name, want] of [['Living-Room', 'KazeBridge32 - Living-Room'], ['KAZEBRIDGE32', 'KazeBridge32'], ['kazebridge32-7f3a', 'KazeBridge32 - 7F3A']]) {
    p.S.v.hn = name;
    p.A.hnSave();
    await settle();
    ok(p.document.title === want, 'saved as ' + name + ', the tab says ' + want + ', not ' + p.document.title);
  }
}

// During the self-test the bridge already runs the new version: the one it
// would go back to is the previous one.
function goingBack() {
  const p = load({});
  p.S.info = info();
  for (const [phase, want] of [['download', '1.0.0'], ['confirm', '0.9.0']]) {
    p.S.fw = {version: '1.0.0', previous: '0.9.0', slot: 'ota_0', channel: 'stable', channels: ['stable'], ota: {phase, pct: 5, error: null, version: '1.1.0'}};
    ok(p.V.fw().includes(p.T('fwKeepPower', {v: want})), phase + ' names the version it goes back to');
  }
}

// Official Versions Only, and the way back from an own build.
async function officialOnly() {
  const fw = (o) => Object.assign({version: '1.0.0', previous: null, slot: 'ota_0', channel: 'stable', channels: ['stable'], signed_only: true,
    ota: {phase: 'idle', pct: null, error: null, version: null}}, o);
  const sw = (h) => (/<button[^>]*id="fw-only"[^>]*>/.exec(h) || [''])[0];
  let stored = 200;
  const p = load({'PUT /api/firmware': (b) => (stored === 200 ? fw(b) : [stored, {error: 'storage'}])});
  p.S.info = info();
  p.S.fw = fw();
  p.S.fwRej = {error: 'unsigned'};
  let h = p.V.fw();
  ok(/aria-checked="true"/.test(sw(h)) && h.includes(p.T('fwOnlyOn')), 'the switch is on and says what is refused');
  ok(h.indexOf('id="fw-only"') > h.indexOf('data-a="fwPick"') && p.T('rej.unsigned').includes(p.T('fwOnly')), 'an unsigned file points to the switch below');
  p.A.fwOnly();
  h = p.V.fw();
  ok(/aria-checked="false"/.test(sw(h)) && h.includes(p.T('fwOnlyOff')) && !h.includes(p.T('rej.unsigned')), 'off at once, and the refusal goes');
  await settle();
  ok(p.calls.some((c) => c[0] === 'PUT /api/firmware' && c[1].signed_only === false) && p.S.fw.signed_only === false, 'and saved');
  stored = 500;
  p.A.fwOnly();
  await settle();
  ok(p.S.fw.signed_only === false, 'a change that was not saved goes back');
  p.S.fw = fw({ota: {phase: 'download', pct: 5, error: null, version: '1.1.0'}});
  ok(/ disabled/.test(sw(p.V.fw())), 'not while an update runs');

  // An own build of the same or a later number is offered the official one.
  p.S.fw = fw();
  for (const latest of ['1.0.0', '0.9.0']) {
    p.S.fwChk = {latest, available: true, newer: false, back: true, notes: []};
    h = p.V.fw();
    ok(h.includes(p.T('fwBack', {v: latest})) && !h.includes(p.T('fwNote.run')) && !h.includes(p.T('fwNote.old')), latest + ' can be gone back to');
    p.A.fwInstall();
    ok(p.S.sheet.v === latest && p.S.sheet.title === p.t('fwBackTitle', {v: latest}), 'asked about as going back');
  }
  p.S.fwChk = {latest: '1.0.0', available: false, newer: false, back: false, notes: []};
  ok(!buttons(p.V.fw()).includes('fwInstall'), 'an official version is not offered its own number');
}

// A session that ended, and a bridge that came back as another version.
async function comingBack() {
  for (const [mode, via, admin, want] of [['setup', 'home', true, 'login'], ['setup', 'home', false, 'protect'], ['setup', 'hotspot', true, 'discover'], ['normal', 'home', true, 'login']]) {
    const p = load({'GET /api/units/discovered': [401, {error: 'login'}]});
    p.S.info = Object.assign(info(), {mode, via, admin_set: admin, admin_password: admin ? 'set' : 'unset'});
    p.S.scr = 'discover';
    await p.api('GET', '/api/units/discovered');
    ok(p.S.scr === want, `${mode} on ${via}: a session that ended leads to ${want}, not ${p.S.scr}`);
  }
  let version = '1.0.0';
  const p = load({'GET /api/info': () => Object.assign(info(), {version, logged_in: false, admin_set: true})});
  await p.boot();
  await p.boot();
  ok(!p.calls.some((c) => c[0] === 'reload'), 'the same version keeps the page');
  version = '1.1.0';
  await p.boot();
  ok(p.calls.filter((c) => c[0] === 'reload').length === 1, 'another version brings its own page');

  // Without a password nothing asks to sign in after an update.
  version = '1.0.0';
  const q = load({'GET /api/info': () => Object.assign(info(), {version}), 'GET /api/firmware': () => ({version, channel: 'stable', ota: {phase: 'restart'}})});
  await q.boot();
  await q.POLL.fw[2]();
  version = '1.1.0';
  await q.POLL.fw[2]();
  await later();
  ok(q.calls.filter((c) => c[0] === 'reload').length === 1, 'nor does a sign-in have to come first');
}

// Live updates alone fill the tabs, but a first request that failed is
// made again, the session is kept, and a connection gone silent is replaced.
async function liveTabs() {
  let mqtt = [503, {error: 'no_memory'}];
  const p = load({'GET /api/mqtt': () => mqtt, 'GET /api/info': info(), 'GET /api/status': {bridge: {}, units: []}});
  p.S.info = info();
  p.wsStart();
  p.sockets[0].onopen();
  p.go('mqtt');
  await later();
  ok(!p.S.mq, 'the first answer is an error');
  mqtt = {enabled: false, host: '', state: 'off'};
  p.S.lastPoll = Date.now() - 5000;
  p.tick();
  await later();
  ok(p.S.mq, 'the form is read again');
  const infos = () => p.calls.filter((c) => c[0] === 'GET /api/info').length, was = infos();
  p.S.lastPoll = Date.now() - 500000;
  p.tick();
  await later();
  ok(infos() === was, 'nothing else is asked for meanwhile');
  p.S.lastPoll = Date.now() - 600001;
  p.tick();
  await later();
  ok(infos() === was + 1, 'but the session is kept');

  const q = load({'GET /api/status': {bridge: {}, units: []}});
  q.S.info = info();
  q.S.scr = 'logs';
  q.S.logsLoaded = true;
  q.wsStart();
  q.sockets[0].onopen();
  q.S.lastPoll = Date.now();
  q.tick();
  ok(q.sockets.length === 1, 'a live connection stays');
  const real = Date.now;
  Date.now = () => real() + 71000;
  q.tick();
  Date.now = real;
  ok(q.sockets.length === 2 && q.sockets[0].closed, 'one that says nothing for over a minute is replaced');
}

// The browser's tab: the project's mark, inside the page itself.
function tabIcon() {
  const m = page.match(/<link rel="icon" type="image\/svg\+xml" href="data:image\/svg\+xml,([^"]+)">/);
  const svg = m ? decodeURIComponent(m[1]) : '';
  ok(svg.startsWith('<svg ') && svg.endsWith('</svg>') && svg.includes("fill='url(#bg)'"), 'the tab has the mark');
  ok(m && !/[#<>]/.test(m[1]), 'escaped as an address');
}

// Usage statistics: what the page asks, and that only an answer is an answer.
const REPORT = {schema: 2, report: 'daily', id: null, firmware: '1.0.3', official: true, build: 'esp32s3', channel: 'stable', edition: 'full',
  psram: true, platform: 'matter', paired: true, mqtt: false, uptime_h: 52,
  restarts: {power: 0, planned: 0, rollback: 0, low_voltage: 0, crash: 0, watchdog: 0, other: 0}, crash_after_h: null, crash_at: null, units: 4, groups: [
    {brand: 'daikin', kind: 'climate', protocol: 'DSIOT', model: null, units: 1, cloud_units: 0},
    {brand: 'daikin', kind: 'climate', protocol: 'DSIOT', model: 'FTX00XX', units: 1, cloud_units: 0},
    {brand: 'panasonic', kind: 'air_purifier', protocol: 'TaiSEIA', model: 'F-P00X', units: 1, cloud_units: 0},
    {brand: 'panasonic', kind: 'climate', protocol: 'Smart App', model: 'F-P00X', units: 1, cloud_units: 1}]};
async function usage() {
  const at = async (usage, o) => {
    const p = load(Object.assign({
      'GET /api/info': () => Object.assign(info(), {via: 'home', chip: 'ESP32-S3', usage: typeof usage === 'function' ? usage() : usage}, o && o.info),
      'GET /api/status': {bridge: {}, units: []},
      'GET /api/usage': {share: null, seen: false, host: 'kazebridge32.ctsite.cc', last_sent: null, report: REPORT},
      'PUT /api/usage': {}
    }, o && o.routes));
    await p.boot();
    await settle();
    return p;
  };
  const puts = (p) => p.calls.filter((c) => c[0] === 'PUT /api/usage').map((c) => c[1]);
  const answers = (p) => puts(p).filter((b) => 'share' in b);
  const asks = (p) => !!p.S.sheet && p.S.sheet.k === 'usAsk';
  const reads = (p) => p.calls.filter((c) => c[0] === 'GET /api/usage').length;
  // An answer once the moment after the question came up is over.
  const answer = (p, a) => { p.S.sheet.hold = 0; p.A[a](); };

  // The first visit.
  let p = await at({share: null, seen: false});
  let h = p.view();
  ok(asks(p) && h.includes(p.T('usTitle')), 'the first visit asks');
  ok(h.includes(p.T('usLead')), 'and says what the statistics are for');
  ok(JSON.stringify(puts(p)) === '[{"seen":true}]', 'and notes that it did, without an answer');
  ok(!reads(p) && !h.includes('<span class="k">' + p.T('usDev') + '<') && !/<textarea/.test(h) && !h.includes('/privacy/#statistics'), 'in a few lines: no numbers, nothing read for it');
  ok(p.tl('usPoints').length === 2 && p.tl('usPoints').every((x) => h.includes(p.esc(x))), 'what is left out, where it goes and where to turn it off');
  ok(new RegExp('data-a="usWhat"><span class="tx">' + p.T('usMore') + '<').test(h), 'Details leads to what is sent');
  const row2 = h.slice(h.indexOf('row2 sbar'));
  ok(row2.indexOf('data-a="usNo"') > 0 && row2.indexOf('data-a="usYes"') > row2.indexOf('data-a="usNo"') && !/ disabled/.test(row2), 'both answers stand side by side, ready');
  p.A.usYes();
  p.A.usNo();
  ok(asks(p) && !answers(p).length, 'a tap that was meant for what was there before is no answer');

  // Closing it is no answer.
  p.A.close();
  p.go('status');
  await settle();
  p.usAuto();
  await settle();
  h = p.view();
  ok(!p.S.sheet && !answers(p).length, 'closed: nothing is answered, and it does not ask again');
  ok(buttons(h).includes('usAsk') && h.includes(p.T('usCardSub')), 'the card on Status keeps the question');
  p.A.usAsk();
  ok(asks(p) && !reads(p) && !/ disabled/.test(p.view().slice(p.view().indexOf('row2 sbar'))), 'Choose asks again, ready at once');
  answer(p, 'usYes');
  ok(p.view().match(/<button[^>]*data-a="us(Yes|No)"[^>]* disabled/g).length === 2, 'both answers wait while one is saved');
  await settle();
  ok(JSON.stringify(answers(p)) === '[{"share":true}]' && !p.S.sheet && p.S.info.usage.share === true, 'Share is saved and closes it');
  ok(p.S.toast === p.t('usOnToast') && !p.view().includes(p.T('usCardSub')), 'and the card goes');

  p = await at({share: null, seen: false});
  answer(p, 'usNo');
  await settle();
  ok(JSON.stringify(answers(p)) === '[{"share":false}]' && !p.S.sheet && p.S.info.usage.share === false, "so is Don't Share");

  // A report tells more than when they answered: the same question once more.
  p = await at({share: null, seen: false});
  h = p.view();
  p = await at({share: null, seen: false, again: true});
  ok(asks(p) && p.view() === h, 'an earlier answer: asked like everybody else');
  p.A.close();
  ok(p.view().includes(p.T('usCardSub')), 'closed: the card keeps it');
  // The switch must not agree to something it doesn't say.
  p.A.usSw();
  await settle();
  ok(!answers(p).length && p.S.info.usage.share === null && p.S.sheet.k === 'usAsk',
    'asked again: the switch opens the question and answers nothing');
  answer(p, 'usNo');
  await settle();
  ok(JSON.stringify(answers(p)) === '[{"share":false}]' && !p.S.info.usage.again && !p.view().includes(p.T('usCardSub')), 'answered: it is over');
  p = await at({share: null, seen: true});
  p.A.usSw();
  await settle();
  ok(asks(p) && !answers(p).length && p.S.info.usage.share === null, 'never answered: the switch opens the question too');

  // No device that says its model: no empty row.
  p = await at({share: null, seen: false}, {routes: {'GET /api/usage': {share: null, seen: false, host: 'x', last_sent: null,
    report: Object.assign({}, REPORT, {groups: [REPORT.groups[0]]})}}});
  p.A.usWhat();
  await settle();
  ok(p.view().includes(p.T('usBrands') + '<') && !p.view().includes(p.T('usModels') + '<'), 'no model known: no row for it');

  // Not saved: nothing counts as agreed.
  p = await at({share: null, seen: true}, {routes: {'PUT /api/usage': [500, {error: 'storage'}]}});
  ok(!p.S.sheet && !puts(p).length && p.view().includes(p.T('usCardSub')), 'asked before: only the card');
  p.A.usAsk();
  answer(p, 'usYes');
  await settle();
  ok(asks(p) && !/ disabled/.test(p.view().slice(p.view().indexOf('row2 sbar'))) && p.S.info.usage.share === null && p.view().includes(p.T('e.storage')), 'an answer that was not saved says so and stays open');

  // Where there is nothing to ask.
  for (const [what, u, o] of [['answered yes', {share: true, seen: true}], ['answered no', {share: false, seen: true}], ['an image without it', undefined],
    ['over the hotspot', {share: null, seen: false}, {via: 'hotspot'}], ['during setup', {share: null, seen: false}, {mode: 'setup', setup_screen: 'discover'}]]) {
    p = await at(u, {info: o});
    h = p.view();
    ok(!p.S.sheet && !p.calls.some((c) => /\/api\/usage/.test(c[0])) && !h.includes(p.T('usCardSub')), what + ': no question');
    p.S.scr = 'info';
    p.S.bi = {};
    ok(p.V.info().includes('id="us-sw"') === what.startsWith('answered'), what + ': the switch on Bridge information ' + (what.startsWith('answered') ? 'is there' : 'is not'));
  }

  // Never over another sheet, nor on the page of an update.
  p = await at({share: null, seen: true});
  p.S.info.usage.seen = false;
  p.S.sheet = {k: 'ask'};
  p.usAuto();
  await settle();
  ok(p.S.sheet.k === 'ask' && !puts(p).length, 'not over what the person opened');
  p.S.sheet = null;
  p.S.fw = {version: '1.0.0', ota: {phase: 'confirm'}};
  p.usAuto();
  await settle();
  ok(!p.S.sheet && !puts(p).length, 'nor while an update runs');
  p.S.fw = null;
  p.S.scr = 'fw';
  p.usAuto();
  ok(!p.S.sheet && !puts(p).length, 'nor before the Firmware page knows whether one does');

  // Right after a start the bridge doesn't know yet.
  let u = {ready: false};
  p = await at(() => u);
  ok(!p.S.sheet && !puts(p).length && p.timers.length > 0 && !p.view().includes('us-sw'), 'not known yet: nothing shows');
  u = {share: null, seen: false};
  p.timers.pop()();
  await settle();
  ok(asks(p), 'it asks once the bridge knows');

  // The switch.
  let stored = 200;
  p = await at({share: false, seen: true}, {routes: {'PUT /api/usage': () => [stored, {error: 'storage'}]}});
  p.S.bi = {};
  const sw = () => (/<button[^>]*id="us-sw"[^>]*>/.exec(p.V.info()) || [''])[0];
  ok(/aria-checked="false"/.test(sw()) && p.V.info().includes(p.T('usOff')), 'off, and it says that nothing is sent');
  p.A.usSw();
  ok(/aria-checked="true"/.test(sw()) && / disabled/.test(sw()), 'on at once, and it waits');
  await settle();
  ok(JSON.stringify(answers(p)) === '[{"share":true}]' && p.S.info.usage.share === true && !/ disabled/.test(sw()), 'saved');
  stored = 500;
  p.A.usSw();
  await settle();
  ok(p.S.info.usage.share === true && /aria-checked="true"/.test(sw()), 'a change that was not saved goes back');

  // The whole report.
  const shown = (h) => JSON.parse(/<textarea[^>]*>([^<]*)</.exec(h)[1].replace(/&#(\d+);/g, (m, c) => String.fromCharCode(c)));
  p.A.usWhat();
  ok(!/<textarea/.test(p.view()), 'the report is read first');
  await settle();
  h = p.view();
  ok(JSON.stringify(shown(h)) === JSON.stringify(Object.assign({}, REPORT, {id: p.t('usIdNone')})), 'the report is shown as it is, and says when it has no number yet');
  ok(h.includes(p.T('usNotYet')) && buttons(h).includes('close') && !buttons(h).includes('usBack'), 'opened from the switch, it closes');
  // From the question it goes back to it, and never answers.
  p = await at({share: null, seen: false});
  p.A.usWhat();
  h = p.view();
  ok(reads(p) === 1 && /role="status"/.test(h) && h.includes(p.T('usTipVia')) && !/<textarea/.test(h) && buttons(h).includes('usBack'), 'opened from the question: read now, and it can go back meanwhile');
  await settle();
  h = p.view();
  const val = (k) => (new RegExp('<span class="k">' + p.T(k).replace(/[()]/g, '\\$&') + '</span><span class="v">([^<]*)<').exec(p.view().slice(p.view().indexOf('class="scrim"'))) || [])[1];
  ok(val('usDev') === '4' && val('usBrands') === 'Daikin 2, Panasonic 2' && val('usModels') === 'FTX00XX, F-P00X' && val('usProto') === 'DSIOT, TaiSEIA, Smart App' &&
    val('usFw') === '1.0.3, ESP32-S3' && val('bk.plat') === p.T('pn.matter') && val('tab.mqtt') === p.T('offV') && val('bk.up') === p.T('usHours', {n: 52}), 'with the numbers of this bridge');
  ok(val('usRst') === p.T('usRstNow') && val('usCrash') === p.T('usRstNow') && val('usId') === p.T('usIdNone'), 'nothing is counted and no number made before a yes');
  ok(shown(h).units === 4 && !buttons(h).includes('usYes') && !buttons(h).includes('usNo') && !buttons(h).includes('close'), 'the answers are on the question alone');
  ok(/href="https:\/\/kazebridge32\.ctsite\.cc\/privacy\/#statistics" target="_blank" rel="noopener"/.test(h), 'the privacy page opens beside it');
  ok(h.includes(p.T('usTipModel')) && !h.includes(p.T('usTipAt')), 'nothing is said about a crash there was none of');
  p.S.sheet.d.report.crash_at = '4201848e 42018a10';
  ok(p.view().includes(p.T('usTipAt')), 'the place of a crash is explained');
  p.S.sheet.d.report.crash_at = null;
  p.A.usBack();
  ok(asks(p) && p.S.focusId === 'us-more', 'back at the question, where it was left');
  p.A.usYes();
  ok(asks(p) && !answers(p).length, 'and a second tap on Back does not answer it');
  answer(p, 'usYes');
  await settle();
  ok(JSON.stringify(answers(p)) === '[{"share":true}]', 'a tap a moment later does');

  // Sharing, with something to tell.
  const told = Object.assign({}, REPORT, {id: '1.2', restarts: Object.assign({}, REPORT.restarts, {planned: 1, crash: 1, watchdog: 1})});
  p = await at({share: true, seen: true}, {routes: {'GET /api/usage': {share: true, seen: true, host: 'x', last_sent: 1798272953, report: told}}});
  p.A.usWhat();
  await settle();
  ok(val('usRst') === '3' && val('usCrash') === '2' && val('usId') === '1.2' && !p.view().includes(p.T('usNotYet')), 'while it shares: the restarts, the crashes among them and the number');

  // The bridge doesn't answer: said there, and tried again the next time.
  p = await at({share: null, seen: false}, {routes: {'GET /api/usage': [500, {error: 'storage'}]}});
  p.A.usWhat();
  await settle();
  h = p.view();
  ok(h.includes(p.T('e.storage')) && !h.includes(p.T('usSends')) && !/<textarea/.test(h) && buttons(h).includes('usBack'), 'a report that cannot be read says so');
  p.A.usBack();
  p.A.usWhat();
  ok(reads(p) === 2 && !p.S.sheet.err, 'and is read again');

  // Neither the reports nor Analytics are this page's own business.
  ok(!/googletagmanager|google-analytics\.com|gtag\(|\/usage\/v1/.test(page), 'the page itself talks to nobody but the bridge');
}

// The two sponsor links, where there is an internet to follow them with.
function support() {
  const p = load({});
  p.S.fw = {version: '1.0.0', slot: 'ota_0', channel: 'stable', channels: ['stable'], ota: {phase: 'idle'}};
  for (const via of ['home', 'hotspot']) {
    p.S.info = Object.assign(info(), {via});
    const h = p.V.fw(), n = ['https://tasict.bobaboba.me', 'https://paypal.me/tasict'].filter((u) => h.includes('href="' + u + '" target="_blank" rel="noopener"')).length;
    ok(n === (via === 'home' ? 2 : 0) && h.includes(p.T('supHd')) === (via === 'home'), `${via}: ${n} sponsor links`);
    ok(via !== 'home' || h.indexOf('id="fw-only"') < h.indexOf('bobaboba'), 'after everything about firmware');
    // Each with its picture, drawn in the page and not read out.
    const pics = (h.match(/rel="noopener"><svg [^>]*aria-hidden="true">/g) || []).length;
    ok(pics === n && !/<img|url\(/.test(h), `${via}: ${pics} pictures on them, none loaded from elsewhere`);
  }
}

// Staying signed in on a device: offered at home only, said before it is
// done, sent only when it was chosen, and ended everywhere from one place.
async function staying() {
  ok(!load({}).A.stay, 'no action is called stay: a tap on it is a tap on a sheet, which does nothing');
  let kept = true;
  const p = load({'POST /api/login': () => ({stay: kept}), 'POST /api/logout': {}, 'GET /api/info': Object.assign(info(), {admin: 'set', logged_in: true, mode: 'normal', via: 'home'})});
  const fresh = (more) => { p.S.info = Object.assign(info(), {admin: 'set', admin_set: true, logged_in: false, mode: 'normal', via: 'home'}, more); p.S.scr = 'login'; p.S.v.apw = 'a password'; };
  const sent = (k) => p.calls.filter((c) => c[0] === k).map((c) => c[1]);
  fresh();
  let h = p.V.login();
  ok(/role="switch" aria-checked="false"[^>]*data-a="stayOn"/.test(h) && !h.includes(p.T('stayNote')), 'signing in offers to stay signed in, off');
  ok(h.indexOf('id="apw"') < h.indexOf('id="stay"') && h.indexOf('id="stay"') < h.indexOf('type="submit"'), 'between the password and the button');
  for (const more of [{via: 'hotspot'}, {mode: 'setup'}]) { fresh(more); ok(!p.V.login().includes('data-a="stayOn"'), 'not with ' + JSON.stringify(more)); }
  fresh();
  p.A.login();
  await settle();
  ok(JSON.stringify(sent('POST /api/login')[0]) === '{"password":"a password"}', 'signing in without it sends nothing about it');
  fresh();
  p.A.stayOn();
  h = p.V.login();
  ok(/aria-checked="true"[^>]*data-a="stayOn"/.test(h) && h.includes(p.T('stayNote')), 'on, it says what that means before anybody signs in');
  p.A.login();
  await settle();
  ok(sent('POST /api/login')[1].stay === true && !p.S.v.stay, 'then the bridge is told, and the switch is off again for the next time');
  ok(!p.S.toast, 'and nothing needs saying');
  kept = false;
  fresh();
  p.A.stayOn();
  p.A.login();
  await settle();
  ok(p.view().includes(p.T('stayFail')), 'a bridge that couldn\'t store it: the page says so');

  // Name & Network: how many, and the way to end them all.
  fresh({logged_in: true, stay: 0});
  p.S.bi = {network: {}};
  p.S.scr = 'net';
  ok(!p.V.net().includes('data-a="outAsk"'), 'nobody stays signed in: nothing about it');
  p.S.info.stay = 3;
  h = p.V.net();
  ok(h.replace(/<[^>]+>/g, '').includes(p.t('stayRow') + '3') && h.indexOf('data-a="outAsk"') < h.indexOf('data-a="pwRmAsk"'), 'three do: the number, and signing out before removing the password');
  p.A.outAsk();
  ok(p.view().includes(p.T('outLead')) && !sent('POST /api/logout').length, 'it asks first');
  p.A[p.S.sheet.act]();
  await settle();
  ok(sent('POST /api/logout')[0].all === true && p.S.scr === 'login' && !p.S.sheet, 'then everybody is out, this device too');
}

// Adding the page to a home screen: who gets the mark, and whose steps.
const SAFARI = 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_7 like Mac OS X) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.3 Mobile/15E148 Safari/604.1';
const DROID = 'Mozilla/5.0 (Linux; Android 10; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/143.0.0.0 Mobile Safari/537.36';
const MAC = 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 (KHTML, like Gecko) Version/27.3 Safari/605.1.15';
const PC = 'Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/143.0.0.0 Safari/537.36';
async function homeScreen() {
  const cases = [
    // what, user agent, touch points, step keys
    ['an iPhone', SAFARI, 5, ['hsMenu', 'hsAdd', 'hsOk']],
    ['an iPhone before the menu', SAFARI.replace('27.3', '18.6'), 5, ['hsShare', 'hsAdd', 'hsOk']],
    ['an iPhone\'s Chrome', SAFARI.replace('Version/27.3', 'CriOS/143.0.0.0'), 5, ['hsShare', 'hsAdd', 'hsOk']],
    ['an iPad', MAC, 5, ['hsShare', 'hsAdd', 'hsOk']],
    ['an Android phone', DROID, 5, ['hsAnd1', 'hsAnd2']],
    ['an Android tablet asking for desktop pages', PC, 5, ['hsAnd1', 'hsAnd2']],
    ['Samsung\'s browser', DROID.replace('Chrome/', 'SamsungBrowser/28.0 Chrome/'), 5, ['hsAny1', 'hsAny2']],
    ['Firefox', 'Mozilla/5.0 (Android 16; Mobile; rv:146.0) Gecko/146.0 Firefox/146.0', 5, ['hsAny1', 'hsAny2']],
    ['a Mac', MAC, 0, null],
    ['a Linux computer', PC, 0, null],
    ['LINE on an iPhone', SAFARI.replace('Version/27.3', '').replace('Safari/604.1', 'Safari Line/15.1'), 5, null],
    ['Facebook on Android', DROID.replace('; K)', '; K; wv)') + ' [FB_IAB/FB4A;FBAV/500.0;]', 5, null],
    ['an app\'s own window on an iPhone', SAFARI.replace(' Version/27.3', '').replace(' Safari/604.1', ''), 5, null]
  ];
  const phone = (ua, touch, o) => {
    const p = load(Object.assign({}, o));
    Object.assign(p.navigator, {userAgent: ua, maxTouchPoints: touch});
    p.window.matchMedia = (q) => ({matches: q === '(hover: none)' && touch > 0});
    p.S.info = Object.assign(info(), {via: 'home', hostname: 'kazebridge32-test.local'});
    p.S.scr = 'status';
    return p;
  };
  const text = (s) => s.replace(/<[^>]*>/g, '');
  for (const [what, ua, touch, keys] of cases) {
    const p = phone(ua, touch), h = p.view();
    ok(buttons(h).includes('hs') === !!keys, `${what}: ${keys ? 'the mark' : 'no mark'}`);
    if (!keys) continue;
    ok(h.indexOf('id="hsbtn"') < h.indexOf('id="langbtn"'), what + ': beside the language');
    p.A.hs();
    const li = p.view().split('<ol class="steps">')[1].split('</ol>')[0].split('</li>').slice(0, -1).map(text);
    const want = keys.map((k, i) => (i + 1) + p.T(k).replace(/\{\w+\}/g, ''));
    ok(JSON.stringify(li) === JSON.stringify(want), `${what}: ${li.join(' | ')}`);
    ok(p.view().includes(p.T(touch && /Safari\/60/.test(ua) ? 'hsLead' : 'hsLeadTab')), what + ': promises what it can do');
    ok(!/\{\w+\}/.test(text(p.view())), what + ': every mark is drawn');
  }
  // Only where the icon would open, and never once it did.
  const p = phone(SAFARI, 5);
  for (const s of ['mqtt', 'settings', 'login', 'unit']) ok(!p.hsBtn(s), 'not on ' + s);
  ok(p.hsBtn('status'), 'on Status');
  p.S.scr = 'status';
  p.S.info.via = 'hotspot';
  ok(!buttons(p.view()).includes('hs'), 'not on the hotspot, whose address goes away');
  p.S.info.via = 'home';
  p.navigator.standalone = true;
  ok(!buttons(p.view()).includes('hs'), 'not in the page started from the home screen');

  // By its IP address, the page offers the name; it moves there only when
  // the phone finds it, and goes on with the steps.
  for (const there of [true, false]) {
    const q = phone(SAFARI, 5, there ? {'undefined http://kazebridge32-test.local/api/reach': {via: 'home'}} : {});
    q.fetching((url, init) => (there ? Promise.resolve({ok: true, status: 200, json: () => Promise.resolve({via: 'home'})}) : Promise.reject(new Error('no'))));
    q.location.hostname = '192.0.2.9';
    q.A.hs();
    let h = q.view();
    ok(h.includes('192.0.2.9') && h.includes(q.T('hsUse', {host: 'kazebridge32-test.local'})), 'names both addresses');
    q.A.hsUse();
    h = q.view();
    ok(/id="hsuse"[^>]*disabled/.test(h) && h.includes(q.T('hsBusy')), 'says that it looks');
    await settle();
    if (there) ok(q.location.href === 'http://kazebridge32-test.local/#status/add', 'moves to the address that stays');
    else ok(q.location.href === 'http://bridge/' && q.view().includes(q.T('hsNoHost', {host: 'kazebridge32-test.local'})), 'stays, and says why');
  }
  // The name takes a Mac five seconds to find. (Timers of three seconds and
  // less run out at once here.) A sheet closed meanwhile moves nobody.
  for (const close of [false, true]) {
    const q = phone(SAFARI, 5, {});
    q.fetching(() => new Promise((r) => setTimeout(() => r({ok: true, status: 200, json: () => Promise.resolve({via: 'home'})}), 5)));
    q.location.hostname = '192.0.2.9';
    q.A.hs();
    q.A.hsUse();
    if (close) q.S.sheet = null;
    await later();
    await later();
    ok(q.location.href === (close ? 'http://bridge/' : 'http://kazebridge32-test.local/#status/add'), close ? 'closed meanwhile, it stays' : 'waits for a slow name');
  }
  p.navigator.standalone = false;
  p.window.top = {};
  ok(!p.hsBtn('status'), 'not in the demo, which stands in a frame of the website');
  p.window.top = p.window;
  ok(p.hsBtn('status'), 'and back');
  p.location.hostname = 'KazeBridge32-Test.local'.toLowerCase();
  p.A.hs();
  ok(!buttons(p.view()).includes('hsUse'), 'nothing to change at the name itself');

  // Arriving there: the steps are open, and the address is Status's own.
  const r = phone(SAFARI, 5, {});
  r.location.hash = '#status/add';
  r.hashRoute();
  ok(r.S.sheet && r.S.sheet.k === 'hs' && r.S.scr === 'status' && r.history.url === '#status', 'goes on with the steps');

  // What a phone takes the icon and its name from.
  const png = Buffer.from((/<link rel="apple-touch-icon" href="data:image\/png;base64,([^"]+)">/.exec(page) || [])[1] || '', 'base64');
  ok(png.slice(1, 4).toString() === 'PNG' && png.readUInt32BE(16) === 180 && png.readUInt32BE(20) === 180, 'an icon of 180 x 180 in the page');
  for (const n of ['apple-mobile-web-app-title', 'application-name']) ok(page.includes('<meta class="hsn" name="' + n + '" content="KazeBridge32">'), 'and a name: ' + n);
  for (const [host, name] of [['kazebridge32-test.local', 'KazeBridge32'], ['Hall.local', 'Hall'], ['KazeBridge32.local', 'KazeBridge32']]) {
    r.S.info.hostname = host;
    r.S.info.bridge_id = 'TEST';
    r.setTitle();
    ok(r.icons.every((m) => m.content === name), `${host}: the icon is called ${name}`);
  }
}

(async () => {
  tabIcon();
  rows();
  products();
  statusPage();
  await unitOrder();
  macCopy();
  await signInAgain();
  await codes();
  await locked();
  await codeSources();
  await onItsPage();
  bathHeater();
  await adding();
  await forgotten();
  await searches();
  await keys();
  await costs();
  await taps();
  await lateAnswers();
  await ownPage();
  settingsTab();
  await turnedOff();
  await setupWithoutDevices();
  await newVersion();
  backs();
  await names();
  await titles();
  goingBack();
  await officialOnly();
  await comingBack();
  await liveTabs();
  await usage();
  support();
  await staying();
  await homeScreen();
  callbacks();
  console.log(`page_test: ${passed} passed, ${failed} failed`);
  process.exit(failed ? 1 : 0);
})().catch((e) => { console.error(e); process.exit(1); });
