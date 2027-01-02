// SPDX-License-Identifier: GPL-3.0-or-later
// The website's demo: the bridge's own settings pages, running against a
// bridge made up in the browser. tools/build_site.py builds the page with
// tools/build_web.py and loads this file ahead of the page's own script.
// Every fetch, WebSocket and XMLHttpRequest to /api/ is answered here, so
// nothing leaves the browser. The answers follow docs/http-api.md, as
// tools/mock_server.py does; only the settings side is covered, from Status
// on. Its words (unit names, mode names, the network) come from the site's
// text, by the language in ?l=; the language codes are data, never here.
(function () {
  'use strict';

  var cfg = window.KB_DEMO || {}, m = /[?&]l=([^&#]+)/.exec(location.search);
  var code = m && cfg.langs[decodeURIComponent(m[1])] ? decodeURIComponent(m[1]) : cfg.fallback;
  var L = cfg.langs[code];
  var ID = '0A1B', HOST = 'kazebridge32-0a1b.local', IP = '192.0.2.30', BROKER = '192.0.2.10';
  // The page keeps its last search per bridge; a new demo starts without it.
  try { localStorage.removeItem('kbDisc.' + ID); } catch (e) { /* storage blocked */ }
  var VERSION = cfg.version || '0.1.0';
  // The settings cards on Name & Network: name and IP address, and the
  // time zone, automatic from this browser.
  var NET = {hostname: 'kazebridge32-0a1b', default_hostname: 'kazebridge32-0a1b',
    ipv4: {mode: 'dhcp', ip: '', netmask: '', gateway: '', dns: ''},
    current: {ip: IP, netmask: '255.255.255.0', gateway: '192.0.2.1', dns: '192.0.2.1'}};
  var TZ = {auto: true, name: '', rule: '', offset_min: 0};

  function now() { return Date.now(); }
  function later(ms, fn) { return setTimeout(fn, ms); }
  function clone(x) { return JSON.parse(JSON.stringify(x)); }
  function pad(n) { return (n < 10 ? '0' : '') + n; }

  // ---- The bridge ---------------------------------------------------------

  var CLIMATE_CAPS = {
    modes: ['auto', 'cool', 'heat', 'dry', 'fan'], mode_names: [], fan: ['auto', 'quiet', '1', '2', '3', '4', '5'],
    swing_v: true, swing_h: true, room: true, outdoor: true, humidity: false, setpoint_min: 18, setpoint_max: 32,
    setpoint_step: 0.5, features: ['econo'], pm25: false
  };
  // What a brand's climate units lack: Mitsubishi Electric Taiwan's cloud
  // reports no room or outdoor temperature, MELCloud Home, airCloud Go and
  // Mitsubishi Electric US/Canada no outdoor one; none has Econo.
  var INTEG_CAPS = {
    comfortcloud: {setpoint_min: 16, setpoint_max: 30, features: ['powerful', 'nanoe']},
    aircloud: {outdoor: false, features: []},
    echonet: {setpoint_min: 16, setpoint_max: 30, setpoint_step: 1, swing_h: false, humidity: true,
      fan: ['auto', 'quiet', '1', '2', '3', '4']},
    airzone: {setpoint_min: 16, setpoint_max: 30, swing_v: false, swing_h: false, outdoor: false, features: [],
      fan: ['auto', '1', '2', '3']},
    kumo: {swing_h: false, outdoor: false, features: [], fan: ['auto', 'quiet', '1', '2', '3', '4']},
    melectw: {room: false, outdoor: false, features: []},
    melec: {outdoor: false, features: []},
    // A bathroom heater, a climate unit whose modes the page names its way.
    mihome: {modes: ['cool', 'heat', 'dry', 'fan'], fan: ['1', '2'], swing_h: false, outdoor: false, setpoint_min: 25, setpoint_max: 45,
      setpoint_step: 1, features: []}
  };
  var KIND_CAPS = {
    dehumidifier: {modes: [], mode_names: L.modes[0], fan: [], swing_v: false, room: false, outdoor: false,
      humidity: true, features: [], target_humidity_min: 40, target_humidity_max: 70, target_humidity_step: 5},
    air_purifier: {modes: [], mode_names: L.modes[1], fan: ['auto', '1', '2', '3'], swing_v: false, room: false,
      outdoor: false, features: [], pm25: true},
    fan: {modes: [], mode_names: L.modes[2], fan: ['1', '2', '3', '4', '5'], swing_v: false, swing_h: true,
      room: false, outdoor: false, features: ['nanoe']}
  };
  var ACTIVITY = {cool: 'cooling', heat: 'heating', auto: 'cooling', dry: 'drying', fan: 'fan'};
  // Dyson units: ten fan levels, the air readings and three features. Their
  // Hot+Cool heaters are climate units with heat and cool (fan only).
  // The countries Dyson's sign-in offers, as the firmware declares them.
  var DYSON_REGIONS = ('AE,AT,AU,BE,CA,CH,CZ,DE,DK,ES,FI,FR,GB,HK,HR,HU,ID,IE,IL,IN,IT,JP,KR,LT,MX,MY,NL,NO,NZ,PH,PL,PT,RO,' +
    'SA,SE,SG,SI,TH,TR,TW,US').split(',');
  var DY_FAN = ['auto', '1', '2', '3', '4', '5', '6', '7', '8', '9', '10'];
  var DYSON_CAPS = {
    air_purifier: {modes: [], mode_names: [], fan: DY_FAN, swing_v: false, swing_h: true, room: true, outdoor: false,
      humidity: true, features: ['night', 'focus', 'monitor'], pm25: true, pm10: true, voc: true, no2: true, hcho: true},
    climate: {modes: ['heat', 'cool'], mode_names: [], fan: DY_FAN, swing_v: false, swing_h: true, room: true,
      outdoor: false, humidity: true, setpoint_min: 1, setpoint_max: 37, setpoint_step: 1,
      features: ['night', 'focus', 'monitor'], pm25: true, pm10: true, voc: true, no2: true, hcho: false}
  };
  var DYSON_IS = {air_purifier: ['Purifier Cool', 'TP09'], climate: ['Purifier Hot+Cool', 'HP07']};
  // What Dyson's app calls the device, and its model; other brands' names
  // are their models, which the demo's devices don't have.
  function whatIs(integ, kind) { return integ === 'dyson' ? DYSON_IS[kind] : [null, '']; }
  function dyson(power, mode, sp, room, fan, extra) {
    var s = climate(power, mode, sp, room, fan);
    s.outdoor = null;
    s.humidity = 52; s.pm25 = 6; s.pm10 = 4; s.voc = 0.3; s.no2 = 0.8; s.swing_h = true;
    s.features = {night: false, focus: true, monitor: true};
    if (!mode) { s.setpoint = null; s.activity = power ? 'fan' : 'off'; }
    for (var k in extra) s[k] = extra[k];
    return s;
  }

  function climate(power, mode, sp, room, fan) {
    return {power: power, mode: mode, setpoint: sp, room: room, outdoor: 31, humidity: null, target_humidity: null,
      fan: fan, swing_v: false, swing_h: false, activity: power ? ACTIVITY[mode] : 'off', pm25: null,
      tank_full: false, mode_name: null, power_w: null, features: {econo: false}};
  }
  function noTemps(s, room) {
    s.outdoor = null;
    if (room) s.room = null;
    return s;
  }
  function humid(s, pct) { s.humidity = pct; return s; }
  // A DSIOT adapter's meters: power now, and the energy today and this month.
  function metered(s) {
    s.power_w = s.power ? 820 : 0;
    s.energy_wh = 1834600; s.energy_today_wh = s.power ? 2300 : 0; s.energy_month_wh = 48600;
    return s;
  }
  function other(power, name, extra) {
    var s = {power: power, mode: null, mode_name: name, setpoint: null, room: null, outdoor: null, humidity: null,
      target_humidity: null, fan: null, swing_v: false, swing_h: false, activity: power ? 'fan' : 'off',
      pm25: null, tank_full: false, power_w: null, features: {}};
    for (var k in extra) s[k] = extra[k];
    return s;
  }

  // Every device the demo knows: the units it starts with, then the ones
  // discovery or a sign-in finds. [id, name index, kind, protocol, cloud, state]
  // A name given as text is the device's own (a WF-RAC module has none, so
  // the bridge names it by the end of its ID); an index the site's text
  // doesn't have yet falls back to the brand.
  var DEVICES = [
    ['daikin:020000a10001', 0, 'climate', 'DSIOT', false, metered(climate(true, 'cool', 26, 27.5, 'auto'))],
    ['daikin:020000a10002', 1, 'climate', 'BRP072C', false, climate(false, 'cool', 27, 28.5, '3')],
    ['daikin:020000a10003', 2, 'climate', 'BRP069', false, climate(true, 'dry', 25, 26.5, 'quiet')],
    ['panasonic:demo-dh-01', 3, 'dehumidifier', 'TaiSEIA', false,
      other(true, L.modes[0][0], {humidity: 62, target_humidity: 55, activity: 'drying'})],
    ['panasonic:demo-ap-01', 4, 'air_purifier', 'Smart App', true, other(true, L.modes[1][0], {pm25: 12, fan: 'auto'})],
    ['panasonic:demo-fan-01', 5, 'fan', 'TaiSEIA', false, other(false, L.modes[2][1], {fan: '3', swing_h: true})],
    ['daikin:020000a10004', 6, 'climate', 'BRP069', false, climate(false, 'cool', 26, 28, 'auto')],
    ['hitachi:demo-ac-01', 7, 'climate', 'AirCloud Home', true, climate(false, 'cool', 26, 27, 'auto')],
    ['exosite:02000000e0010000000000aa', 8, 'dehumidifier', 'Exosite', true,
      other(false, L.modes[0][0], {humidity: 68, target_humidity: 50})],
    ['mhi:020000a10010', 'MHI 0010', 'climate', 'WF-RAC', false, climate(false, 'cool', 25, 27.5, 'auto')],
    ['echonet:35420e2093d7a0e0-3001', 'Panasonic CS-X404D2', 'climate', 'ECHONET Lite', false,
      humid(climate(false, 'cool', 27, 28, 'auto'), 55)],
    // An Aidoo Pro, and two rooms of one system: the first is its main
    // zone, which chooses the mode for both.
    ['airzone:020000f10001-1-1', 'Aidoo Pro 0001', 'climate', 'Local API', false, noTemps(climate(false, 'cool', 25, 27, 'auto'), false)],
    ['airzone:020000f20002-1-1', 20, 'climate', 'Local API', false, noTemps(climate(true, 'cool', 24, 25.5, 'auto'), false)],
    ['airzone:020000f20002-1-2', 21, 'climate', 'Local API', false, noTemps(climate(false, 'cool', 23, 26, 'auto'), false)],
    ['airmon:020000c10001', 9, 'climate', 'AIRMON', true, climate(false, 'cool', 26, 28, 'auto')],
    ['dyson:XXX-XX-DEMO0001', 11, 'air_purifier', 'Dyson', false, dyson(true, null, null, 24.5, 'auto', {hcho: 0.004})],
    ['dyson:XXX-XX-DEMO0002', 10, 'climate', 'Dyson', false, dyson(false, 'heat', 22, 19.5, '4', {})],
    // One answers on the network, the other through Xiaomi's cloud only.
    ['mihome:100000001', 22, 'climate', 'MIoT', false, noTemps(climate(false, 'heat', 35, 24, '1'), false)],
    ['mihome:100000002', 23, 'fan', 'MIoT', true, other(true, L.modes[2][0], {fan: '2', swing_h: true})],
    // Mitsubishi Electric Taiwan's cloud reports no room or outdoor
    // temperature; a MELCloud Home unit no outdoor temperature.
    ['melectw:020000d10001', 12, 'climate', 'IoT Module', true, noTemps(climate(false, 'cool', 26, null, 'auto'), true)],
    ['melec:020000b30001', 13, 'climate', 'MELCloud Home', true, noTemps(climate(true, 'heat', 22, 20.5, 'auto'), false)],
    // Found only by Enter IP Address: the interface has no name, so the
    // bridge names it by the end of its MAC.
    ['melec:020000b30002', 'Mitsubishi 0002', 'climate', 'Wi-Fi Interface', false, noTemps(climate(false, 'cool', 25, 26.5, 'auto'), false)],
    // A heat pump (air to water) on the account: listed, not supported.
    ['melec:020000b30003', 'Ecodan', 'climate', 'MELCloud Home', true, noTemps(climate(false, 'heat', 45, null, 'auto'), true), 'unsupported_type'],
    ['comfortcloud:00000000000000000000000000000001', 14, 'climate', 'Comfort Cloud', true, climate(true, 'heat', 21, 19.5, 'auto')],
    ['aircloud:jch-000000a1', 15, 'climate', 'airCloud', true, noTemps(climate(false, 'cool', 27, 28, 'auto'), false)],
    // Through the cloud, as every one is until Enter IP Address. The account
    // has the first one's local password, so that one moves to the network.
    ['kumo:0000p000q000a001f', 16, 'climate', 'Comfort', true, noTemps(climate(true, 'heat', 20, 19, '2'), false)],
    ['kumo:0000p000q000a002f', 17, 'climate', 'Comfort', true, noTemps(climate(false, 'cool', 25, 26, 'auto'), false)],
    // The Onecta account also has a heat pump (air to water), the
    // SkyportHome one a thermostat: listed, not supported.
    ['onecta:020000a10021', 18, 'climate', 'Onecta', true, climate(false, 'heat', 21, 20, 'auto')],
    ['onecta:020000a10022', 'Altherma', 'climate', 'Onecta', true, noTemps(climate(false, 'heat', 45, null, 'auto'), true), 'unsupported_type'],
    ['skyporthome:020000a10023', 19, 'climate', 'SkyportHome', true, humid(climate(true, 'cool', 24, 25.5, '3'), 52)],
    ['skyporthome:000000000000400080000000000000a2', 'One+', 'climate', 'SkyportHome', true, noTemps(climate(false, 'cool', 24, null, 'auto'), true), 'unsupported_type']
  ];
  var MAIN_ZONE = {'airzone:020000f20002-1-2': 'airzone:020000f20002-1-1'};
  var PROBE_ONLY = {'melec:020000b30002': true};
  var KUMO_LOCAL = 'kumo:0000p000q000a001f';
  var BRAND = {daikin: 'Daikin', panasonic: 'Panasonic', hitachi: 'Hitachi', exosite: 'Exosite',
    mhi: 'Mitsubishi Heavy Industries', echonet: 'ECHONET Lite', airzone: 'Airzone', airmon: 'AIRMON', dyson: 'Dyson',
    mihome: 'Xiaomi Home',
    melectw: 'Mitsubishi Electric Taiwan', melec: 'Mitsubishi Electric', comfortcloud: 'Panasonic Comfort Cloud',
    aircloud: 'Hitachi airCloud Go', kumo: 'Mitsubishi Electric US/Canada', onecta: 'Daikin Onecta',
    skyporthome: 'Daikin SkyportHome'};
  // What a brand's sign-in needs beside a plain email address and password.
  var ACCT = {
    dyson: {code: true, token: true, regions: DYSON_REGIONS}, melectw: {label: 'email_phone', cloud: true},
    hitachi: {cloud: true}, exosite: {cloud: true}, airmon: {cloud: true}, comfortcloud: {cloud: true, token: true},
    aircloud: {label: 'email_phone', cloud: true, token: true}, kumo: {regions: ['US', 'CA']},
    onecta: {cloud: true}, skyporthome: {cloud: true},
    mihome: {label: 'account', link: true, token: true, regions: ['TW', 'CN', 'SG', 'EU', 'US', 'IN', 'RU']}
  };
  // Xiaomi's sign-in page, which the demo never opens: the button that
  // would open it signs in.
  var LINK_URL = 'https://account.example/demo';
  function nameOf(d) {
    return typeof d[1] === 'string' ? d[1] : L.names[d[1]] || BRAND[d[0].split(':')[0]];
  }
  // As the firmware declares them: accounts that keep a TLS connection
  // (they and MQTT over TLS count against the connection limit, 4 slots
  // with one always left), and the kinds each platform shows (null: all).
  var KEEPS_TLS = {hitachi: true, exosite: true}, TLS_SLOTS = 4;
  var PLATFORM_KINDS = {homekit: null, matter: ['climate', 'air_purifier', 'ventilator', 'fan']};
  function integUnits(gid) {
    return B.units.filter(function (u) { return u.integration === gid; }).length;
  }
  function keepFits(who) {
    // An account keeps its connection only while it has devices.
    var kept = Object.keys(B.accounts).filter(function (k) {
      return KEEPS_TLS[k] && k !== who && B.accounts[k].state !== 'none' && integUnits(k);
    }).length;
    if (who !== 'mqtt' && B.mqtt.enabled && B.mqtt.tls) kept++;
    return kept + 1 <= TLS_SLOTS - 1;
  }

  var B;
  function reset() {
    B = {
      started: now(), reason: 'power_on', boot: 7, lang: code, platform: 'homekit', last: 'homekit', loggedIn: true, stay: 0, stayHere: false, admin: 'set', down: 0,
      usage: {share: null, seen: true}, usageId: null,
      seq: 0, logs: [], units: [], cands: [], disc: false, probe: null, kumoIp: null,
      accounts: {panasonic: {state: 'connected', user: 'demo@example.com'}, hitachi: {state: 'none', user: null},
        exosite: {state: 'none', user: null}, airmon: {state: 'none', user: null}, dyson: {state: 'none', user: null},
        melectw: {state: 'none', user: null}, melec: {state: 'none', user: null}, comfortcloud: {state: 'none', user: null},
        aircloud: {state: 'none', user: null}, kumo: {state: 'none', user: null}, onecta: {state: 'none', user: null},
        skyporthome: {state: 'none', user: null}, mihome: {state: 'none', user: null}},
      link: {state: 'none'},
      mqtt: {enabled: true, host: BROKER, port: 1883, tls: false, user: 'kaze', password_set: true, topic: null,
        telemetry_s: 60, ha_discovery: true, state: 'connected', error: null},
      fw: {version: VERSION, previous: null, slot: 'ota_0', channel: 'stable', ota: {phase: 'idle', pct: null, error: null, version: null}}
    };
    for (var i = 0; i < 6; i++) B.units.push(unitFrom(i));
    bootLog();
    // The bridge's own look for a new version, sooner than a real one's, so
    // that a visitor sees the mark come.
    later(12000, look);
  }

  // As the firmware makes it: a name with too little ASCII, or none but the
  // brand's name, gives the integration and the end of the local id.
  function slug(name, id) {
    var integ = id.split(':')[0], low = function (x) { return x.toLowerCase().replace(/[^a-z0-9]+/g, '_').replace(/^_|_$/g, ''); };
    var s = low(name);
    return s.replace(/_/g, '').length >= 3 && s !== integ && s !== low(BRAND[integ] || '') ? s :
      integ + '_' + id.split(':')[1].slice(-6).toLowerCase().replace(/[^a-z0-9]/g, '_');
  }
  // A device's way to the bridge: [protocol, cloud, address].
  function wayOf(i) {
    var d = DEVICES[i];
    if (d[0] === KUMO_LOCAL && B.kumoIp) return ['Kumo', false, B.kumoIp];
    // The country picks the cloud.
    if (d[0].split(':')[0] === 'kumo') return [B.accounts.kumo.region === 'CA' ? 'kumo cloud' : 'Comfort', true, null];
    return [d[3], d[4], d[4] ? null : '192.0.2.' + (41 + boxOf(i))];
  }
  // The zones of one system answer at the main zone's address.
  function boxOf(i) {
    var main = MAIN_ZONE[DEVICES[i][0]];
    for (var k = 0; main && k < DEVICES.length; k++) if (DEVICES[k][0] === main) return k;
    return i;
  }
  function macOf(i) { return '02:00:00:a1:00:' + pad(boxOf(i) + 1); }
  // Whether a unit goes when its account is signed out. One reached at an
  // address someone entered works without the account and stays.
  function onAccount(u) { return !((u.integration === 'melec' || u.integration === 'kumo') && u.ip); }
  function unitFrom(i) {
    var w = wayOf(i), d = DEVICES[i], n = B.units.length, integ = d[0].split(':')[0], name = nameOf(d);
    return {
      id: d[0], integration: integ, name: name, brand: BRAND[integ], kind: d[2], protocol: w[0], cloud: w[1],
      supported: true, reason: null, health: 'online', last_ok: now() - 3000 - n * 2500, errors_today: 0, state: clone(d[5]),
      ip: w[2], mac: w[1] ? null : macOf(i),
      // ECHONET Lite has no property for a firmware version.
      firmware: integ === 'echonet' ? null : integ === 'onecta' ? '2.6.2' : integ === 'skyporthome' ? '3.2.0' : ['3.12.3', '1.14.48', '3.3.6'][i % 3], resp_ms: 140 + n * 40,
      mqtt_topic: mqttTopic() + '/' + slug(name, d[0])
    };
  }
  function candFrom(i) {
    var w = wayOf(i), d = DEVICES[i], integ = d[0].split(':')[0];
    return {id: d[0], integration: integ, brand: BRAND[integ], kind: d[2], name: nameOf(d), protocol: w[0],
      product: whatIs(integ, d[2])[0], ip: w[2], status: d[6] ? 'unsupported' : 'ready', credential: null, credential_ok: false,
      reason: d[6] || null, cloud: w[1], added: !!unit(d[0])};
  }
  function unit(id) {
    for (var i = 0; i < B.units.length; i++) if (B.units[i].id === id) return B.units[i];
    return null;
  }
  function caps(u) {
    var c = clone(CLIMATE_CAPS), k, x = (u.integration === 'dyson' ? DYSON_CAPS : KIND_CAPS)[u.kind] || {};
    for (k in x) c[k] = clone(x[k]);
    if (u.kind === 'climate') for (k in INTEG_CAPS[u.integration] || {}) c[k] = clone(INTEG_CAPS[u.integration][k]);
    c.power_meter = c.energy = u.state != null && u.state.energy_wh != null;
    if (u.cool_only) c.modes = c.modes.filter(function (m) { return m !== 'heat' && m !== 'auto'; });
    return c;
  }
  // The parts Apple Home may show beside a unit, as the firmware decides
  // them (kb_show_available, kb_show_effective): {"air": true}.
  function showParts(u) {
    var c = caps(u), has = [], def, o = {}, k = u.kind;
    // Matter shows only the outdoor temperature, and only once turned on.
    if (B.platform === 'matter') return c.outdoor ? {outdoor: !!(u.show && u.show.outdoor === true)} : {};
    if (c.outdoor) has.push('outdoor');
    if (c.room && k !== 'climate') has.push('temp');
    if (c.humidity && k !== 'dehumidifier') has.push('humidity');
    if (c.pm25 || c.pm10 || c.voc || c.no2 || c.hcho) has.push('air');
    ['night', 'focus', 'monitor'].forEach(function (f) { if (c.features.indexOf(f) >= 0) has.push(f); });
    def = u.integration === 'dyson' ? ['temp', 'humidity', 'air'] :
      {climate: ['outdoor'], fan: ['outdoor', 'temp'], ventilator: ['outdoor', 'temp'], air_purifier: ['air']}[k] || [];
    has.forEach(function (p) { o[p] = u.show && p in u.show ? u.show[p] : def.indexOf(p) >= 0; });
    return o;
  }
  // The mode of a zone that isn't the main one is the main zone's.
  function byMain(u) {
    var main = MAIN_ZONE[u.id] ? unit(MAIN_ZONE[u.id]) : null;
    if (main && u.state.mode !== main.state.mode) {
      u.state.mode = main.state.mode;
      if (u.state.power) u.state.activity = ACTIVITY[u.state.mode];
    }
    return main;
  }
  function isBath(u) { return u.integration === 'mihome' && u.kind === 'climate'; }
  function summary(u) {
    byMain(u);
    var s = {}, ks = ['id', 'name', 'brand', 'kind', 'protocol', 'cloud', 'supported', 'reason', 'health', 'errors_today', 'state'];
    s.product = whatIs(u.integration, u.kind)[0]; s.cool_air = (u.integration === 'dyson' || isBath(u)) && u.kind === 'climate'; s.bath = isBath(u);
    for (var i = 0; i < ks.length; i++) s[ks[i]] = clone(u[ks[i]]);
    s.updated_s = Math.max(0, Math.round((now() - u.last_ok) / 1000));
    s.silent_s = null;
    return s;
  }
  function detail(u) {
    var d = summary(u);
    d.ip = u.ip; d.mac = u.mac; d.firmware = u.firmware; d.model = whatIs(u.integration, u.kind)[1]; d.integration = u.integration;
    d.updated_at = Math.floor(u.last_ok / 1000); d.resp_ms = u.resp_ms; d.last_error = null; d.last_error_s = null;
    d.mqtt_topic = u.mqtt_topic; d.caps = caps(u); d.show = showParts(u);
    // Without the main zone on the bridge, its name is all there is.
    var main = byMain(u), i = MAIN_ZONE[u.id];
    d.mode_by = main ? main.name : i ? nameOf(DEVICES.filter(function (x) { return x[0] === i; })[0]) : null;
    d.mode_by_id = main ? main.id : null;
    if (u.integration === 'daikin' && (u.kind || 'climate') === 'climate') d.cool_only = !!u.cool_only;
    return d;
  }
  function uptime() { return Math.floor((now() - B.started) / 1000); }
  function heap() { return 184320 - Math.floor(Math.random() * 4096); }
  function rssi() { return -56 - Math.floor(Math.random() * 4); }
  function mqttState() { return B.mqtt.enabled ? B.mqtt.state : 'off'; }

  function log(lv, tag, msg) {
    var d = new Date(), line = {seq: ++B.seq, t: pad(d.getHours()) + ':' + pad(d.getMinutes()) + ':' + pad(d.getSeconds()),
      lv: lv, tag: tag, msg: msg};
    B.logs.unshift(line);
    B.logs.length = Math.min(B.logs.length, 400);
    var ev = clone(line);
    ev.type = 'log';
    emit(ev);
  }
  function bootLog() {
    log('I', 'boot', 'KazeBridge32 ' + B.fw.version + ', ESP32, restart reason: ' + B.reason);
    log('I', 'wifi', 'got IP ' + IP + ', RSSI -57 dBm');
    if (B.platform !== 'off') log('I', B.platform === 'homekit' ? 'hap' : 'matter', (B.platform === 'homekit' ? 'HomeKit' : 'Matter') + ' bridge started, ' + ctl() + ' controllers');
    if (B.mqtt.enabled) log('I', 'mqtt', 'connected to ' + B.mqtt.host + ':' + B.mqtt.port);
    if (B.accounts.panasonic.state === 'connected') log('I', 'cloud', 'panasonic account signed in');
    for (var i = 0; i < B.units.length; i++) pollLog(B.units[i]);
  }
  function pollLog(u) {
    log('I', 'poll', (u.mqtt_topic.slice(u.mqtt_topic.lastIndexOf('/') + 1) + '        ').slice(0, 8) + ' ' + (u.protocol || '-') + ' ok ' + u.resp_ms + ' ms');
  }

  function info() {
    var ints = [['daikin', true], ['onecta', false], ['skyporthome', false], ['panasonic', false], ['comfortcloud', false], ['hitachi', false], ['aircloud', false],
      ['exosite', false], ['mhi', true], ['echonet', true], ['airzone', true], ['airmon', false], ['dyson', false], ['mihome', false], ['melectw', false], ['melec', true],
      ['kumo', true]].map(function (g) {
      var a = B.accounts[g[0]], x = ACCT[g[0]] || {}, n = B.units.filter(function (u) { return u.integration === g[0]; }).length;
      return {id: g[0], brand: BRAND[g[0]], probe: g[1], units: n,
        account: a ? {user_label: x.label || 'email', state: a.state, user: B.loggedIn ? a.user : null, code: !!x.code, link: !!x.link,
          keeps_password: !x.token, cloud: !!x.cloud,
          units: B.units.filter(function (u) { return u.integration === g[0] && onAccount(u); }).length, regions: x.regions,
          region: x.regions ? a.region || null : undefined} : null};
    });
    return {name: 'KazeBridge32', bridge_id: ID, hostname: HOST, ip: IP, hotspot: 'KazeBridge32-' + ID, via: 'home',
      // Always this page's own version: after the acted update a bridge has
      // another page, which the page loads. Here that would start over.
      version: VERSION, chip: 'ESP32', mode: 'normal', setup_screen: null, wifi_ssid: L.ssid, lang: B.lang,
      platform: B.platform, platforms: ['homekit', 'matter'], platform_kinds: PLATFORM_KINDS, platform_parts_max: {homekit: null, matter: 8}, admin: B.admin, admin_set: B.admin === 'set', logged_in: B.loggedIn, integrations: ints,
      edition: 'full', edition_reason: null, usage: B.loggedIn ? B.usage : undefined,
      stay: B.loggedIn ? B.stay : undefined, update: B.loggedIn ? B.fw.update || null : undefined};
  }
  // Usage statistics, asked only through the card on Status, so that the
  // demo doesn't open with a question. The report is shown, never sent.
  function usage() {
    var by = {};
    B.units.forEach(function (u) {
      if (u.supported === false) return;
      var m = whatIs(u.integration, u.kind)[1], k = [u.integration, u.kind, u.protocol, m].join('\n');
      var g = by[k] = by[k] || {brand: u.integration, kind: u.kind, protocol: u.protocol, model: m || null, units: 0, cloud_units: 0};
      g.units++;
      if (u.cloud) g.cloud_units++;
    });
    var groups = Object.keys(by).sort().map(function (k) { return by[k]; });
    return {share: B.usage.share, seen: B.usage.seen, host: 'kazebridge32.ctsite.cc', last_sent: null,
      report: {schema: 2, report: 'daily', id: B.usageId, firmware: B.fw.version, official: true, build: 'esp32',
        channel: B.fw.channel,
        edition: 'full', psram: true, platform: B.platform === 'off' ? 'none' : B.platform, paired: ctl() > 0, mqtt: mqttState() !== 'off',
        uptime_h: Math.floor(uptime() / 3600),
        restarts: {power: 0, planned: 0, rollback: 0, low_voltage: 0, crash: 0, watchdog: 0, other: 0}, crash_after_h: null, crash_at: null,
        units: groups.reduce(function (n, g) { return n + g.units; }, 0), groups: groups}};
  }
  function bridgeSummary() {
    return {version: B.fw.version, uptime_s: uptime(), rssi: rssi(), rssi_level: 'good', heap_free: heap(), heap_min: 144384, heap_total: 307200,
      platform: B.platform, controllers: ctl(), mqtt: mqttState(), hotspot: false};
  }
  function bridgeInfo() {
    return {
      firmware: {version: B.fw.version, slot: B.fw.slot, built: cfg.built || '', idf: 'v6.0.2', matter: '', homekit: '',
        image_size: 1572864, slot_size: 3932160},
      running: {uptime_s: uptime(), started_at: Math.floor(B.started / 1000), restart_reason: B.reason,
        boot_count: B.boot, clock_synced: true, brownouts: 0, brownout_at: null},
      hardware: {chip: 'ESP32', revision: '3.1', cores: 2, mhz: 240, flash: 8388608, psram: 4194304, mac: '02:00:00:00:0a:1b',
        bridge_id: ID},
      memory: {heap_free: heap(), heap_min: 144384, heap_total: 307200, heap_largest: 110592, psram_free: 3900000},
      network: {ssid: L.ssid, rssi: rssi(), rssi_level: 'good', channel: 6, bssid: '02:00:00:00:00:01', hostname: HOST,
        ip: IP, netmask: '255.255.255.0', gateway: '192.0.2.1', dns: '192.0.2.1', hotspot: false},
      services: {platform: B.platform, controllers: ctl(),
        mqtt: {state: mqttState(), broker: B.mqtt.host + ':' + B.mqtt.port, tls: B.mqtt.tls, client_id: mqttTopic()},
        integrations: info().integrations}
    };
  }
  // The device topic: the one set on the MQTT tab, or kaze_<bridge ID>.
  function mqttTopic() { return B.mqtt.topic || 'kaze_' + ID; }
  function mqttView() {
    var q = B.mqtt;
    return {enabled: q.enabled, host: q.host, port: q.port, tls: q.tls, user: q.user, password: {set: q.password_set},
      topic: mqttTopic(), topic_default: 'kaze_' + ID, telemetry_s: q.telemetry_s, ha_discovery: q.ha_discovery,
      state: mqttState(), error: q.error};
  }

  // A QR-looking module matrix (finder patterns, timing lines, noise). It
  // doesn't scan: the demo has nothing to pair with.
  function fakeQr(size, seed) {
    var g = [], x, y, i, out = '';
    function rnd() { seed = (seed * 1103515245 + 12345) % 2147483648; return seed / 2147483648; }
    for (y = 0; y < size; y++) { g.push([]); for (x = 0; x < size; x++) g[y].push(rnd() < 0.45); }
    function finder(ox, oy) {
      for (var j = -1; j < 8; j++) for (var k = -1; k < 8; k++) {
        var X = ox + k, Y = oy + j, r = Math.max(Math.abs(k - 3), Math.abs(j - 3));
        if (X >= 0 && X < size && Y >= 0 && Y < size) g[Y][X] = k >= 0 && k < 7 && j >= 0 && j < 7 && (r === 3 || r <= 1);
      }
    }
    finder(0, 0); finder(size - 7, 0); finder(0, size - 7);
    for (i = 8; i < size - 8; i++) g[6][i] = g[i][6] = i % 2 === 0;
    g[size - 8][8] = true;
    for (y = 0; y < size; y++) for (var b = 0; b < size; b += 8) {
      var byte = 0;
      for (i = 0; i < 8; i++) byte = (byte << 1) | (b + i < size && g[y][b + i] ? 1 : 0);
      out += String.fromCharCode(byte);
    }
    return btoa(out);
  }

  function restart(reason, then) {
    B.down = now() + 4000;
    closeSockets();
    later(4000, function () {
      if (then) then();
      B.started = now(); B.reason = reason; B.boot++; B.loggedIn = true;
      bootLog();
    });
  }
  function isDown() { return now() < B.down; }
  // HomeKit: two controllers. Matter: Apple Home's two fabrics (the home,
  // and the iPhone's own list) and Google Home's, as in tools/mock_server.py;
  // Apple's two count as one ecosystem. Until the settings page removes them.
  var FABRICS = [{id: 1, vendor_id: 0x1349, label: 'Home'}, {id: 2, vendor_id: 0x1384, label: ''}, {id: 3, vendor_id: 0x6006, label: 'Google Home'}];
  function fabrics() {
    return B.platform !== 'matter' || B.unpaired ? [] : FABRICS.filter(function (f) { return !(B.gone || {})[f.id]; });
  }
  function ctl() {
    if (B.platform === 'off') return 0;
    if (B.platform !== 'matter') return B.unpaired ? 0 : 2;
    var fs = fabrics(), apple = fs.some(function (f) { return f.vendor_id === 0x1349; });
    return fs.filter(function (f) { return !(apple && f.vendor_id === 0x1384); }).length;
  }

  // ---- The API --------------------------------------------------------------

  function ok(data, status) { return {status: status || 200, data: data || {}}; }
  function firmware() {
    var f = B.fw;
    return {version: f.version, slot: f.slot, previous: f.previous, source: 'kazebridge32.ctsite.cc/firmware',
      channel: f.channel, channels: ['stable', 'beta'], chip: 'ESP32', build: 'esp32',
      signed_only: !f.any, ota: clone(f.ota)};
  }
  // What a channel offers: the site's own release files, read from the
  // site this demo is part of, so the notes are the real ones. The bullets
  // are read as the bridge reads them (kb_ota.c).
  function channelRelease(ch) {
    var none = {latest: B.fw.version, notes: []};
    if (!window.fetch) return Promise.resolve(none);
    return fetch('../firmware/' + (ch === 'beta' ? 'beta' : 'release') + '.json', {cache: 'no-cache'}).then(function (r) {
      return r.ok ? r.json() : null;
    }).then(function (j) {
      if (!j || !j.tag_name) return none;
      var notes = String(j.body || '').split(/\r?\n/).map(function (l) { return l.trim(); }).filter(function (l) {
        return /^[-*] ./.test(l);
      }).slice(0, 12).map(function (l) { return l.slice(2, 160); });
      return {latest: String(j.tag_name).replace(/^v/, ''), notes: notes};
    }, function () { return none; });
  }
  // Release order as the bridge compares: a pre-release comes before its release.
  function newer(a, b) {
    var pa = a.split('-'), pb = b.split('-'), x = pa[0].split('.'), y = pb[0].split('.');
    for (var i = 0; i < 3; i++) if ((+x[i] || 0) !== (+y[i] || 0)) return (+x[i] || 0) > (+y[i] || 0);
    if (!pa[1] !== !pb[1]) return !pa[1];
    var r = (pa[1] || '').split('.'), q = (pb[1] || '').split('.');
    for (i = 0; i < Math.max(r.length, q.length); i++) {
      if (r[i] === q[i]) continue;
      if (r[i] == null || q[i] == null) return q[i] == null;
      return /^\d+$/.test(r[i]) && /^\d+$/.test(q[i]) ? +r[i] > +q[i] : r[i] > q[i];
    }
    return false;
  }
  // An update in the demo: the download, the checks and a restart, as on a
  // bridge, ending on the version the channel offered or the file holds.
  function otaStep(v, o) {
    var f = B.fw;
    for (var k in o) f.ota[k] = o[k];
    f.ota.version = v;
    otaEvent();
  }
  function otaEvent() {
    var o = B.fw.ota;
    emit(clone({type: 'ota', phase: o.phase, pct: o.pct, error: null, version: o.version, update: B.fw.update || null}));
  }
  // What a check found, the bridge's own daily one too.
  function found(r) {
    var v = newer(r.latest, B.fw.version) ? r.latest : null;
    if (v !== (B.fw.update || null)) { B.fw.update = v; otaEvent(); }
  }
  function look() { channelRelease(B.fw.channel).then(found); }
  function demoInstall(v) {
    var pct = 0;
    log('I', 'ota', 'downloading ' + v);
    otaStep(v, {phase: 'download', pct: 0});
    var step = setInterval(function () {
      pct += 20;
      if (pct <= 100) return otaStep(v, {pct: pct});
      clearInterval(step);
      otaStep(v, {phase: 'verify', pct: null});
      later(900, function () { demoStart(v, false); });
    }, 500);
  }
  function demoStart(v, own) {
    var f = B.fw;
    otaStep(v, {phase: 'restart', pct: null});
    log('I', 'ota', 'image ' + v + ' verified, restarting');
    restart('update', function () {
      f.previous = f.version; f.version = v; f.own = own; f.update = null; f.slot = f.slot === 'ota_0' ? 'ota_1' : 'ota_0';
      f.ota.phase = 'confirm';
      later(2500, function () { log('I', 'ota', 'running ' + v + ', marked valid'); otaStep(v, {phase: 'done'}); });
    });
  }
  function err(status, e) { return {status: status, data: {error: e}}; }

  function command(u, d) {
    var keys = ['power', 'mode', 'mode_name', 'setpoint', 'fan', 'swing_v', 'swing_h', 'target_humidity', 'features'];
    if (!d || typeof d !== 'object') return err(400, 'bad_request');
    for (var k in d) if (keys.indexOf(k) < 0) return err(400, 'bad_request');
    var c = caps(u), cl = u.kind === 'climate';
    if (('mode' in d && (!cl || c.modes.indexOf(d.mode) < 0)) || ('mode_name' in d && c.mode_names.indexOf(d.mode_name) < 0) ||
        ('setpoint' in d && !cl) || ('fan' in d && c.fan.indexOf(d.fan) < 0)) return err(409, 'unsupported');
    if ('setpoint' in d) {
      var st = c.setpoint_step || 0.5;
      d.setpoint = Math.min(c.setpoint_max, Math.max(c.setpoint_min, Math.round(d.setpoint / st) * st));
    }
    // The unit's task writes it a moment later, as on the bridge.
    later(800, function () {
      var s = u.state, what = [];
      byMain(u);
      // The main zone's to choose: the rest goes through, without the
      // target meant for that mode.
      if (MAIN_ZONE[u.id] && 'mode' in d && d.mode !== s.mode) { delete d.mode; delete d.setpoint; }
      for (var k in d) {
        if (k === 'features') { for (var f in d[k]) s.features[f] = d[k][f]; } else if (k in s) s[k] = d[k];
        what.push(k + ' ' + JSON.stringify(d[k]));
      }
      if (!s.power) s.activity = 'off';
      else if (cl) s.activity = ACTIVITY[s.mode] || s.activity;
      else s.activity = u.kind === 'dehumidifier' ? 'drying' : 'fan';
      u.last_ok = now();
      log('I', 'poll', (u.mqtt_topic.slice(u.mqtt_topic.lastIndexOf('/') + 1) + '        ').slice(0, 8) + ' ' + what.join(' '));
      emit({type: 'unit', unit: summary(u)});
      B.units.forEach(function (z) { if (MAIN_ZONE[z.id] === u.id) emit({type: 'unit', unit: summary(z)}); });
    });
    return ok({}, 202);
  }

  function discover() {
    if (B.disc) return err(409, 'busy');
    B.disc = true;
    B.probe = null;
    log('I', 'poll', 'discovery started');
    // What is on the network, and what the signed-in accounts list. Dyson
    // units are found before the sign-in too.
    var found = [];
    DEVICES.forEach(function (d, i) {
      var gid = d[0].split(':')[0], a = B.accounts[gid];
      if (!PROBE_ONLY[d[0]] && (!a || gid === 'dyson' || a.state === 'connected') && inRegion(gid)) found.push(i);
    });
    B.cands = [];
    emit({type: 'discovery', running: true});
    function add(i) {
      if (i < found.length) {
        var c = candFrom(found[i]);
        // Found on the network, but its password comes from the account.
        if (c.integration === 'dyson' && B.accounts.dyson.state !== 'connected') {
          c.status = 'needs_credential'; c.credential = {type: 'account'}; c.name = c.kind === 'climate' ? 'Dyson HP07' : 'Dyson TP09';
        }
        B.cands.push(c);
        later(450, function () { add(i + 1); });
      } else {
        B.disc = false;
        log('I', 'poll', 'discovery finished, ' + B.cands.length + ' found');
      }
      emit({type: 'discovery', running: B.disc});
    }
    later(1100, function () { add(0); });
    return ok({}, 202);
  }

  // A kumo adapter at an address: only the account tells which unit it is.
  function probeKumo(address) {
    var at = 0, u = unit(KUMO_LOCAL), c;
    while (DEVICES[at][0] !== KUMO_LOCAL) at++;
    B.kumoIp = address; // a sign-in after this finds the unit there
    if (B.accounts.kumo.state === 'connected') {
      c = candFrom(at);
      if (u) {
        u.protocol = 'Kumo'; u.cloud = false; u.ip = address; u.mac = macOf(at);
        emit({type: 'unit', unit: summary(u)});
      }
    } else {
      c = {id: 'kumo:020000b40001', integration: 'kumo', brand: BRAND.kumo, kind: 'climate', name: 'Mitsubishi 0001', protocol: 'Kumo',
        ip: address, status: 'needs_credential', credential: {type: 'account'}, credential_ok: false, reason: null, cloud: false, added: false};
    }
    B.cands = B.cands.filter(function (x) { return x.id !== c.id; }).concat([c]);
    B.probe.result = 'found';
    B.disc = false;
    emit({type: 'discovery', running: false});
  }

  // Signing in on the service's own page (docs/http-api.md).
  function link(method, gid, d) {
    var k = B.link;
    if (!(ACCT[gid] || {}).link) return err(404, 'not_found');
    if (method === 'DELETE') { B.link = {state: 'none'}; return ok(); }
    if (method === 'POST') {
      if (k.state === 'waiting') k.region = d && d.region || '';
      else {
        k = B.link = {state: 'opening', region: d && d.region || ''};
        later(1200, function () { if (B.link === k) { k.state = 'waiting'; k.until = now() + 300000; } });
      }
    }
    if (k.state !== 'waiting') return ok({state: k.state}, method === 'POST' ? 202 : 200);
    return ok({state: 'waiting', url: LINK_URL, left_s: Math.max(0, Math.round((k.until - now()) / 1000)),
      qr: {size: 45, modules: fakeQr(45, 4242)}}, method === 'POST' ? 202 : 200);
  }
  document.addEventListener('click', function (e) {
    var at = e.target.closest ? e.target.closest('a[href="' + LINK_URL + '"]') : null;
    if (!at) return;
    e.preventDefault();
    if (B.link.state !== 'waiting') return;
    var a = B.accounts.mihome;
    B.link.state = 'done';
    a.state = 'connected'; a.user = '1000000001';
    // Left to the bridge, the region is the one with the devices.
    a.region = B.link.region || 'TW';
    log('I', 'cloud', 'mihome account signed in');
    accountDevices('mihome');
  }, true);
  // As the bridge does after a sign-in: that brand alone looks for the
  // account's devices, which arrive a moment later.
  function accountDevices(gid) {
    var ours = !B.disc;
    B.disc = true;
    B.cands = B.cands.filter(function (c) { return c.integration !== gid || c.status === 'ready'; });
    later(1600, function () {
      DEVICES.forEach(function (x, i) {
        if (x[0].split(':')[0] === gid && !PROBE_ONLY[x[0]] && !B.cands.some(function (c) { return c.id === x[0]; }) && inRegion(gid)) B.cands.push(candFrom(i));
      });
      if (ours) B.disc = false;
      emit({type: 'discovery', running: B.disc});
    });
    emit({type: 'account', integration: gid, state: 'connected'});
    emit({type: 'discovery', running: true});
  }
  // The demo's Xiaomi Home devices are in one region, as a real account's.
  function inRegion(gid) { return gid !== 'mihome' || B.accounts.mihome.region === 'TW'; }

  function account(method, gid, d) {
    var a = B.accounts[gid];
    if (!a) return err(404, 'not_found');
    if (method === 'PUT' && (ACCT[gid] || {}).link) {
      // Another region: its devices instead of those listed.
      if (a.state !== 'connected') return err(404, 'not_found');
      if (!d || (d.region && ACCT[gid].regions.indexOf(d.region) < 0)) return err(400, 'bad_request');
      a.region = d.region || 'TW';
      B.cands = B.cands.filter(function (c) { return c.integration !== gid; });
      accountDevices(gid);
      return ok();
    }
    if (method === 'DELETE') {
      a.state = 'none'; a.user = null;
      if (B.link.state === 'done') B.link = {state: 'none'};
      // The account's devices go with it.
      var gone = B.units.filter(function (u) { return u.integration === gid && onAccount(u); });
      B.units = B.units.filter(function (u) { return gone.indexOf(u) < 0; });
      B.cands = B.cands.filter(function (c) { return c.integration !== gid; });
      log('I', 'cloud', gid + ' account: signed out; ' + gone.length + ' device(s) removed');
      emit({type: 'account', integration: gid, state: 'none'});
      if (gone.length) emit({type: 'units'});
      emit({type: 'discovery', running: B.disc});
      return ok({removed: gone.length});
    }
    var x = ACCT[gid] || {};
    if (x.regions ? x.regions.indexOf(d && d.region) < 0 : d && d.region) return err(400, 'bad_request');
    // One account per brand: the same user, in any case, may sign in again.
    if (a.state !== 'none' && a.user && String((d && d.user) || '').toLowerCase() !== a.user.toLowerCase()) {
      return err(409, 'other_account');
    }
    if (KEEPS_TLS[gid] && !keepFits(gid)) return err(409, 'connection_limit');
    // Dyson emails a code first; the demo takes any six digits.
    if (x.code && !(d && d.code)) {
      return new Promise(function (done) {
        later(1200, function () { log('I', 'cloud', 'dyson: code sent'); done(ok({step: 'code', from: 'email'}, 202)); });
      });
    }
    if (x.code && !/^\d{6}$/.test(String(d.code))) return err(403, 'account_rejected');
    a.state = 'connecting';
    emit({type: 'account', integration: gid, state: 'connecting'});
    return new Promise(function (done) {
      later(1500, function () {
        a.state = 'connected';
        a.user = (d && d.user) || 'demo@example.com';
        if (x.regions) a.region = d.region;
        log('I', 'cloud', gid + ' account signed in');
        accountDevices(gid);
        done(ok());
      });
    });
  }

  function mqttPut(d) {
    var q = B.mqtt, host = 'host' in d ? d.host : q.host, port = 'port' in d ? d.port : q.port;
    var topic = 'topic' in d ? d.topic : q.topic, tele = 'telemetry_s' in d ? d.telemetry_s : q.telemetry_s;
    if (topic === '' || topic === 'kaze_' + ID) topic = null;
    if (typeof host !== 'string' || host.length >= 64 || host.indexOf('/') >= 0) return err(400, 'bad_host');
    if (typeof port !== 'number' || port < 1 || port > 65535 || port % 1) return err(400, 'bad_port');
    if (topic !== null && (typeof topic !== 'string' || !/^[A-Za-z0-9_-]{1,32}$/.test(topic))) return err(400, 'bad_topic');
    if (typeof tele !== 'number' || tele < 10 || tele > 3600) return err(400, 'bad_request');
    if (('enabled' in d ? d.enabled : q.enabled) && !host) return err(400, 'bad_host');
    if (('enabled' in d ? d.enabled : q.enabled) && ('tls' in d ? d.tls : q.tls) && !keepFits('mqtt')) return err(409, 'connection_limit');
    ['enabled', 'host', 'port', 'tls', 'user', 'telemetry_s', 'ha_discovery'].forEach(function (k) { if (k in d) q[k] = d[k]; });
    q.topic = topic;
    if ('password' in d) q.password_set = d.password !== null;
    B.units.forEach(function (u) { u.mqtt_topic = mqttTopic() + u.mqtt_topic.slice(u.mqtt_topic.lastIndexOf('/')); });
    if (!q.enabled) {
      q.state = 'off'; q.error = null;
      emit({type: 'mqtt', state: 'off', error: null});
      return ok({}, 202);
    }
    q.state = 'connecting'; q.error = null;
    emit({type: 'mqtt', state: 'connecting', error: null});
    later(1600, function () {
      q.state = 'connected';
      log('I', 'mqtt', 'connected to ' + q.host + ':' + q.port);
      emit({type: 'mqtt', state: 'connected', error: null});
    });
    return ok({}, 202);
  }

  function backup() {
    var d = new Date(), docs = {net: {ssid: L.ssid}, mqtt: {host: B.mqtt.host, port: B.mqtt.port}};
    B.units.forEach(function (u, i) { docs['u' + pad(i)] = {id: u.id, name: u.name}; });
    var doc = {kazebridge32_backup: 1, bridge_id: ID, firmware: B.fw.version, created_at: Math.floor(now() / 1000), docs: docs};
    return {status: 200, blob: new Blob([JSON.stringify(doc, null, 1)], {type: 'application/json'}),
      headers: {'Content-Disposition': 'attachment; filename="kazebridge32-' + ID.toLowerCase() + '-' +
        d.getFullYear() + '-' + pad(d.getMonth() + 1) + '-' + pad(d.getDate()) + '.json"'}};
  }
  function readBackup(body) {
    var p = body && typeof body.text === 'function' ? body.text() : Promise.resolve(String(body || ''));
    return p.then(function (s) {
      try { var d = JSON.parse(s); return d && d.kazebridge32_backup === 1 && d.docs && typeof d.docs === 'object' ? d : null; } catch (e) { return null; }
    });
  }

  // Requests that work without a session.
  var OPEN = /^(GET \/api\/(info|lang|reach|wifi\/status)|PUT \/api\/(time|lang)|POST \/api\/login)$/;

  function route(method, path, body) {
    var key = method + ' ' + path, mm, u;
    if (!B.loggedIn && !OPEN.test(key)) return err(401, 'unauthorized');
    switch (key) {
      case 'GET /api/info': return ok(info());
      case 'GET /api/reach': return ok({via: 'home', product: 'KazeBridge32', name: NET.hostname, version: B.fw.version});
      case 'GET /api/lang': return ok({lang: B.lang});
      case 'PUT /api/lang': B.lang = body && body.lang || null; return ok();
      case 'PUT /api/time':
        if (TZ.auto && body) { TZ.name = body.tz_name || ''; TZ.rule = body.tz_rule || ''; }
        return ok();
      case 'GET /api/network': return ok(NET);
      case 'PUT /api/network':
        if (!body) return err(400, 'bad_request');
        if (body.hostname !== undefined) NET.hostname = body.hostname || NET.default_hostname;
        if (body.ipv4) NET.ipv4 = body.ipv4.mode === 'static' ? body.ipv4 : {mode: 'dhcp', ip: '', netmask: '', gateway: '', dns: ''};
        return ok(NET);
      case 'GET /api/timezone':
        TZ.offset_min = -new Date().getTimezoneOffset();
        return ok(TZ);
      case 'PUT /api/timezone':
        if (!body) return err(400, 'bad_request');
        TZ.auto = !!body.auto;
        if (!TZ.auto) { TZ.name = body.name || ''; TZ.rule = body.rule || ''; }
        return ok();
      // Change Network lists the demo's own network, and can't leave it.
      case 'POST /api/wifi/scan': return ok({}, 202);
      case 'GET /api/wifi/scan':
        return ok({scanning: false, networks: [{ssid: L.ssid, rssi: rssi(), level: 3, secure: true, channel: 6}]});
      case 'POST /api/wifi/connect': return err(409, 'busy');
      // Nothing is erased: the page shows its last screen, and a reload
      // starts the demo again.
      case 'POST /api/factory-reset':
        if (!body || String(body.bridge_id).toUpperCase() !== ID) return err(400, 'bad_confirm');
        if (!body.password) return err(403, 'wrong_password');
        return ok({}, 202);
      case 'GET /api/wifi/status': return ok({phase: 'joined', error: null, ssid: L.ssid, ip: IP, hostname: HOST});
      case 'POST /api/login':
        if (!body || !body.password) return err(403, 'wrong_password');
        B.loggedIn = true;
        if (B.stayHere) B.stay--;
        B.stayHere = !!body.stay;
        if (B.stayHere) B.stay++;
        return ok({stay: B.stayHere});
      case 'POST /api/logout':
        if (body && body.all) B.stay = 0;
        else if (B.stayHere) B.stay--;
        B.stayHere = B.loggedIn = false;
        return ok();
      case 'POST /api/admin/password': B.admin = 'set'; return ok();
      case 'DELETE /api/admin/password':
        if (!body || !body.password) return err(403, 'wrong_password');
        B.admin = 'declined';
        B.stay = 0;
        B.stayHere = false;
        log('W', 'http', 'admin password removed');
        return ok();
      case 'GET /api/status': return ok({bridge: bridgeSummary(), units: B.units.map(summary)});
      case 'GET /api/bridge': return ok(bridgeInfo());
      case 'GET /api/bridge/debug': return ok({demo: true, bridge: bridgeInfo()});
      case 'GET /api/logs': return ok({lines: B.logs, seq: B.seq});
      case 'GET /api/mqtt': return ok(mqttView());
      case 'PUT /api/mqtt': return body ? mqttPut(body) : err(400, 'bad_request');
      case 'GET /api/firmware':
        return ok(firmware());
      case 'PUT /api/firmware':
        if (!body || typeof body.signed_only !== 'boolean') return err(400, 'bad_request');
        if (B.fw.ota.phase !== 'idle' && B.fw.ota.phase !== 'done') return err(409, 'busy');
        B.fw.any = !body.signed_only;
        return ok(firmware());
      case 'GET /api/usage': return ok(usage());
      case 'PUT /api/usage':
        if (!body || (typeof body.share !== 'boolean' && body.seen !== true)) return err(400, 'bad_request');
        if (typeof body.share === 'boolean' && body.share !== !!B.usage.share) {
          B.usageId = body.share ? Math.ceil(Math.random() * 2147483647) + '.' + Math.ceil(Math.random() * 2147483647) : null;
          log('I', 'cloud', 'Usage statistics turned ' + (body.share ? 'on' : 'off'));
        }
        B.usage = {share: typeof body.share === 'boolean' ? body.share : B.usage.share, seen: true};
        return ok(usage());
      case 'PUT /api/firmware/channel':
        if (!body || ['stable', 'beta'].indexOf(body.channel) < 0) return err(400, 'bad_channel');
        if (B.fw.ota.phase !== 'idle' && B.fw.ota.phase !== 'done') return err(409, 'busy');
        B.fw.channel = body.channel;
        B.fw.update = null;
        otaEvent();
        later(8000, look);
        return ok(firmware());
      case 'POST /api/firmware/check':
        return channelRelease(B.fw.channel).then(function (r) {
          var n = newer(r.latest, B.fw.version), back = !!B.fw.own && !n;
          found(r);
          return new Promise(function (done) { later(600, function () { done(ok({latest: r.latest, available: n || back, newer: n, back: back, notes: r.notes})); }); });
        });
      case 'POST /api/firmware/install':
        if (B.fw.ota.phase !== 'idle' && B.fw.ota.phase !== 'done') return err(409, 'busy');
        return channelRelease(B.fw.channel).then(function (r) {
          if (body && body.version && body.version !== r.latest) return err(409, 'changed');
          if (!newer(r.latest, B.fw.version) && !B.fw.own) return err(502, 'check_failed');
          demoInstall(r.latest);
          return ok({}, 202);
        });
      case 'POST /api/restart':
        log('I', 'boot', 'restart requested from the settings page');
        restart('restart');
        return ok({}, 202);
      case 'POST /api/backup': return backup();
      case 'POST /api/restore/check':
        return readBackup(body).then(function (d) {
          if (!d) return err(400, 'not_a_backup');
          return ok({bridge_id: d.bridge_id, firmware: String(d.firmware || ''), created_at: d.created_at,
            network: (d.docs.net || {}).ssid, units: Object.keys(d.docs).filter(function (k) { return /^u\d+$/.test(k); }).length,
            same_bridge: d.bridge_id === ID, newer: false});
        });
      case 'POST /api/restore':
        return readBackup(body).then(function (d) {
          if (!d) return err(400, 'not_a_backup');
          log('I', 'boot', 'settings restored, restarting');
          restart('restore');
          return ok({}, 202);
        });
      case 'PUT /api/platform':
        if (!body || ['homekit', 'matter', 'off'].indexOf(body.platform) < 0) return err(400, 'bad_request');
        if (body.platform === B.platform) return ok();
        log('I', 'boot', 'switching platform to ' + body.platform + ', restarting');
        restart('platform_switch', function () {
          // Turned off and on again, a platform keeps its pairings.
          if (body.platform !== 'off' && body.platform !== B.last) { B.unpaired = false; B.gone = {}; }
          if (body.platform !== 'off') B.last = body.platform;
          B.platform = body.platform;
        });
        return ok({}, 202);
      case 'GET /api/pairing':
        if (B.platform === 'off') return err(409, 'no_platform');
        var hk = B.platform === 'homekit';
        return ok({platform: B.platform, code: hk ? '111-22-333' : '1111-222-3333', setup_uri: hk ? 'X-HM://0000DEMO' + ID : null,
          qr: {size: 25, modules: fakeQr(25, hk ? 7 : 11)}, factory: false, paired: ctl() > 0, controllers: ctl(),
          pairings: hk ? undefined : fabrics()});
      case 'DELETE /api/pairing':
        if (B.platform === 'off') return err(409, 'no_platform');
        var rs = B.platform === 'homekit', n = rs ? ctl() : fabrics().length;
        B.unpaired = true;
        log('W', rs ? 'hap' : 'matter', 'removed ' + n + ' pairings from the settings page');
        if (rs) restart('restart');
        return ok({removed: n, restart: rs});
      case 'POST /api/units/discover': return discover();
      case 'GET /api/units/discovered':
        B.cands.forEach(function (c) { c.added = !!unit(c.id); });
        return ok({running: B.disc, candidates: B.cands, failed: [], probe: B.probe});
      case 'POST /api/units/probe':
        if (!body || !body.address) return err(400, 'bad_request');
        B.disc = true;
        B.probe = {integration: body.integration, address: String(body.address).slice(0, 63), result: 'running'};
        later(1500, function () {
          // Only Mitsubishi Electric's interfaces and adapters answer an
          // address here.
          var at = -1;
          if (body.integration === 'kumo') { probeKumo(B.probe.address); return; }
          DEVICES.forEach(function (d, i) { if (PROBE_ONLY[d[0]] && d[0].split(':')[0] === body.integration) at = i; });
          if (at >= 0) {
            var c = candFrom(at);
            c.ip = B.probe.address;
            B.cands = B.cands.filter(function (x) { return x.id !== c.id; }).concat([c]);
          }
          B.probe.result = at >= 0 ? 'found' : 'not_found';
          B.disc = false;
          emit({type: 'discovery', running: false});
        });
        return ok({}, 202);
      case 'PUT /api/units':
        var added = 0, limited = 0;
        ((body && body.ids) || []).forEach(function (id) {
          if (unit(id)) return;
          var gid = id.split(':')[0];
          if (KEEPS_TLS[gid] && !integUnits(gid) && !keepFits(gid)) { limited++; return; }
          for (var i = 0; i < DEVICES.length; i++) if (DEVICES[i][0] === id) {
            var nu = unitFrom(i);
            // Added at the address it was found at.
            B.cands.forEach(function (c) { if (c.id === id && c.ip) nu.ip = c.ip; });
            B.units.push(nu);
            added++;
            log('I', 'poll', 'added ' + nu.name + ' (' + (nu.protocol || 'cloud') + ')');
          }
        });
        if (added) emit({type: 'units'});
        if (limited && !added) return err(409, 'connection_limit');
        return ok(limited ? {added: added, error: 'connection_limit'} : {added: added});
      case 'POST /api/setup/finish':
      case 'PUT /api/setup/screen': return ok();
    }
    if ((mm = /^DELETE \/api\/pairing\/(\d+)$/.exec(key))) {
      if (B.platform !== 'matter') return err(409, 'unsupported');
      if (!fabrics().some(function (f) { return String(f.id) === mm[1]; })) return err(404, 'not_found');
      (B.gone = B.gone || {})[mm[1]] = true;
      log('W', 'matter', 'removed 1 of 1 fabrics from the settings page; ' + fabrics().length + ' left');
      return ok({removed: 1, restart: false});
    }
    if ((mm = /^(POST|GET|DELETE) \/api\/accounts\/([a-z0-9_]+)\/link$/.exec(key))) return link(method, mm[2], body);
    if ((mm = /^(POST|PUT|DELETE) \/api\/accounts\/([a-z0-9_]+)$/.exec(key))) return account(method, mm[2], body);
    if ((mm = /^(GET|DELETE|PATCH|POST) \/api\/units\/([^/]+)(\/(command|poll|debug|credential))?$/.exec(key))) {
      var id = decodeURIComponent(mm[2]), what = mm[4] || '';
      if (what === 'credential') return ok();
      u = unit(id);
      if (!u) return err(404, 'not_found');
      if (method === 'GET' && !what) return ok(detail(u));
      if (method === 'GET' && what === 'debug') return ok({demo: true, unit: detail(u)});
      if (method === 'DELETE' && !what) {
        B.units.splice(B.units.indexOf(u), 1);
        log('I', 'poll', 'removed ' + u.name);
        emit({type: 'units'});
        return ok();
      }
      if (method === 'PATCH' && !what) {
        var parts = showParts(u), sh = body && body.show, cool = body && body.cool_only;
        if (!body || ('name' in body && !(typeof body.name === 'string' && body.name.trim())) ||
            (!('name' in body) && !sh && typeof cool !== 'boolean') || ('cool_only' in body && typeof cool !== 'boolean') ||
            (sh && (typeof sh !== 'object' ||
              Object.keys(sh).some(function (p) { return !(p in parts) || typeof sh[p] !== 'boolean'; })))) {
          return err(400, 'bad_request');
        }
        if (typeof cool === 'boolean' && !('cool_only' in detail(u))) return err(409, 'unsupported');
        if (typeof cool === 'boolean') u.cool_only = cool;
        if ('name' in body) u.name = body.name.trim().slice(0, 63);
        if (sh) {
          u.show = u.show || {};
          for (var p in sh) u.show[p] = sh[p];
          log('I', B.platform === 'homekit' ? 'hap' : 'matter', u.name + ': accessory updated');
        }
        emit({type: 'units'});
        return ok();
      }
      if (method === 'POST' && what === 'poll') {
        later(900, function () { u.last_ok = now(); pollLog(u); emit({type: 'unit', unit: summary(u)}); });
        return ok({}, 202);
      }
      if (method === 'POST' && what === 'command') return command(u, body);
    }
    return err(404, 'not_found');
  }

  // ---- fetch, WebSocket and XMLHttpRequest ------------------------------------

  function apiPath(url) {
    var u = new URL(url, location.href);
    return u.pathname.indexOf('/api/') === 0 ? u.pathname : null;
  }
  function parseBody(b) {
    if (b == null) return null;
    if (typeof b === 'string') { try { return JSON.parse(b); } catch (e) { return null; } }
    return b;
  }
  function respond(r) {
    var h = r.headers || {};
    if (r.blob) return new Response(r.blob, {status: r.status, headers: Object.assign({'Content-Type': 'application/json'}, h)});
    return new Response(JSON.stringify(r.data), {status: r.status, headers: Object.assign({'Content-Type': 'application/json'}, h)});
  }

  var realFetch = window.fetch;
  window.fetch = function (input, init) {
    var url = typeof input === 'string' ? input : input && input.url, path = url && apiPath(url);
    if (!path) return realFetch.apply(this, arguments);
    var method = ((init && init.method) || 'GET').toUpperCase(), body = parseBody(init && init.body);
    return new Promise(function (resolve, reject) {
      later(120 + Math.random() * 160, function () {
        if (isDown()) { reject(new TypeError('Failed to fetch')); return; }
        Promise.resolve(route(method, path, body)).then(function (r) { resolve(respond(r)); });
      });
    });
  };

  var socks = [];
  function FakeSocket(url) {
    var s = this;
    s.url = url;
    s.readyState = 0;
    later(80, function () {
      if (s.readyState !== 0) return;
      if (isDown()) { s.readyState = 3; if (s.onclose) s.onclose({code: 1006}); return; }
      s.readyState = 1;
      socks.push(s);
      if (s.onopen) s.onopen({});
      deliver(s, {type: 'hello', seq: B.seq, update: B.fw.update || null});
    });
  }
  FakeSocket.prototype.send = function () {};
  FakeSocket.prototype.close = function () {
    var i = socks.indexOf(this);
    if (i >= 0) socks.splice(i, 1);
    this.readyState = 3;
  };
  function deliver(s, ev) {
    var data = JSON.stringify(ev);
    later(0, function () { if (s.readyState === 1 && s.onmessage) s.onmessage({data: data}); });
  }
  function emit(ev) { socks.forEach(function (s) { deliver(s, ev); }); }
  function closeSockets() {
    socks.splice(0).forEach(function (s) {
      s.readyState = 3;
      later(0, function () { if (s.onclose) s.onclose({code: 1006}); });
    });
  }
  var RealSocket = window.WebSocket;
  window.WebSocket = function (url, protocols) {
    return apiPath(String(url).replace(/^ws/, 'http')) ? new FakeSocket(url) : new RealSocket(url, protocols);
  };
  window.WebSocket.CONNECTING = 0; window.WebSocket.OPEN = 1; window.WebSocket.CLOSING = 2; window.WebSocket.CLOSED = 3;

  // Firmware uploads: the file goes nowhere. Anything but an app image (0xE9
  // first) is refused as not firmware. The signature isn't looked at, so an
  // image counts as somebody's own build: taken, by the version it names,
  // while Official Versions Only is off.
  var RealXHR = window.XMLHttpRequest;
  function FakeXHR() {
    this.upload = {};
    this.status = 0;
    this.responseText = '';
    this.readyState = 0;
  }
  FakeXHR.prototype.open = function (method, url) {
    if (!apiPath(url)) {
      var x = this.real = new RealXHR();
      return x.open.apply(x, arguments);
    }
    this.readyState = 1;
  };
  FakeXHR.prototype.setRequestHeader = function (k, v) { if (this.real) this.real.setRequestHeader(k, v); };
  FakeXHR.prototype.send = function (file) {
    var x = this, total = (file && file.size) || 1, step = 0;
    if (x.real) {
      x.real.upload.onprogress = x.upload.onprogress;
      x.real.upload.onload = x.upload.onload;
      x.real.onload = function () { x.status = x.real.status; x.responseText = x.real.responseText; if (x.onload) x.onload(); };
      x.real.onerror = function () { if (x.onerror) x.onerror(); };
      return x.real.send(file);
    }
    function tick() {
      step++;
      if (x.upload.onprogress) x.upload.onprogress({lengthComputable: true, loaded: Math.min(total, total * step / 8), total: total});
      if (step < 8) { later(150, tick); return; }
      if (x.upload.onload) x.upload.onload({});
      var head = file && file.slice ? file.slice(0, 80).arrayBuffer() : Promise.resolve(new ArrayBuffer(0));
      head.then(function (b) {
        b = new Uint8Array(b);
        // esp_app_desc_t follows two headers of 32 bytes; its version, the
        // first 16 bytes on.
        var v = String.fromCharCode.apply(null, b.subarray(48, 80)).split('\0')[0], good = b[0] === 0xE9 && B.fw.any && /^\d+\.\d+\.\d+[\w.-]*$/.test(v);
        later(700, function () {
          x.readyState = 4;
          x.status = good ? 200 : 400;
          x.responseText = JSON.stringify(good ? {} : {error: b[0] !== 0xE9 || B.fw.any ? 'not_firmware' : 'bad_signature'});
          if (good) demoStart(v, true);
          if (x.onload) x.onload({});
        });
      });
    }
    later(150, tick);
  };
  window.XMLHttpRequest = FakeXHR;

  // ---- Life ------------------------------------------------------------------

  // Every 4 s one unit answers a poll; a running climate unit's room
  // temperature drifts towards its setpoint. Every 10 s the bridge reports.
  var n = 0;
  setInterval(function () {
    if (isDown()) return;
    n++;
    if (n % 4 === 0 && B.units.length) {
      var u = B.units[Math.floor(Math.random() * B.units.length)], s = u.state;
      u.last_ok = now();
      u.resp_ms = 120 + Math.floor(Math.random() * 380);
      if (u.kind === 'climate' && s.room != null) {
        // A Dyson Hot+Cool's Cool only moves air.
        var moves = s.mode !== 'fan' && s.mode !== 'dry' && !(u.integration === 'dyson' && s.mode === 'cool');
        var to = s.power && moves ? s.setpoint : 28.5, d = to - s.room;
        s.room = Math.abs(d) < 0.5 ? s.room : s.room + (d > 0 ? 0.5 : -0.5);
      }
      if (s.energy_wh != null) {
        s.power_w = s.power ? 600 + 10 * Math.floor(Math.random() * 40) : 0;
        if (s.power && Math.random() < 0.3) { s.energy_wh += 100; s.energy_today_wh += 100; s.energy_month_wh += 100; }
      }
      if (u.kind === 'dehumidifier' && s.humidity != null) {
        s.humidity = s.power ? Math.max(s.target_humidity || 40, s.humidity - 1) : Math.min(72, s.humidity + 1);
      }
      emit({type: 'unit', unit: summary(u)});
      pollLog(u);
    }
    if (n % 10 === 0) emit({type: 'bridge', heap_free: heap(), heap_min: 144384, rssi: rssi(), uptime_s: uptime()});
  }, 1000);

  reset();
})();
