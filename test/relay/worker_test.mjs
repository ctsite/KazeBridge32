// SPDX-License-Identifier: GPL-3.0-or-later
//
// Tests of the usage statistics relay (relay/usage/worker.mjs), with Google
// Analytics played by the test: node --test test/relay/worker_test.mjs
import assert from 'node:assert/strict';
import {readFileSync, readdirSync} from 'node:fs';
import {test} from 'node:test';
import worker from '../../relay/usage/worker.mjs';

const read = (name) => readFileSync(new URL(name, import.meta.url), 'utf8');
const report = () => JSON.parse(read('../fixtures/usage/report.json'));
const update = () => JSON.parse(read('../fixtures/usage/update.json'));
// As 1.0.0 to 1.0.2 send them.
const oldReport = () => JSON.parse(read('../fixtures/usage/report-1.json'));
const oldUpdate = () => JSON.parse(read('../fixtures/usage/update-1.json'));
const ENV = {GA_MEASUREMENT_ID: 'measurement', GA_API_SECRET: 'secret&more'};
const HOST = 'https://bridge.example';

// Sends a request to the relay and returns its answer, with what it sent on.
async function send(body, {path = '/usage/v1', method = 'POST', headers = {}, country = 'TW', env = ENV, google = 204} = {}) {
  const text = typeof body === 'string' ? body : JSON.stringify(body);
  const all = {
    'Content-Type': 'application/json',
    'Content-Length': String(Buffer.byteLength(text ?? '')),
    'User-Agent': 'KazeBridge32',
    'CF-Connecting-IP': '192.0.2.7',
    ...headers,
  };
  for (const name of Object.keys(all)) if (all[name] === null) delete all[name];
  const request = new Request(HOST + path, {method, headers: all, body: method === 'POST' ? text : undefined});
  Object.defineProperty(request, 'cf', {value: {country}});
  const sent = [];
  const real = globalThis.fetch;
  globalThis.fetch = async (url, init) => {
    sent.push({url: new URL(url), init, body: JSON.parse(init.body)});
    if (google === 'down') throw new TypeError('no connection');
    return new Response(null, {status: google});
  };
  try {
    const res = await worker.fetch(request, env);
    const answer = await res.text();
    return {status: res.status, headers: res.headers, body: answer ? JSON.parse(answer) : null, sent};
  } finally {
    globalThis.fetch = real;
  }
}

test('a daily report becomes two bridge events and one per group', async () => {
  const r = await send(report());
  assert.equal(r.status, 204);
  assert.equal(r.headers.get('Cache-Control'), 'no-store');
  assert.equal(r.sent.length, 1);
  const {url, init, body} = r.sent[0];
  assert.equal(url.origin + url.pathname, 'https://www.google-analytics.com/mp/collect');
  assert.deepEqual([...url.searchParams], [['measurement_id', 'measurement'], ['api_secret', 'secret&more']]);
  assert.equal(init.method, 'POST');
  assert.deepEqual(init.headers, {'Content-Type': 'application/json'});

  const session = body.events[0].params.session_id;
  assert.match(session, /^[0-9]{10}$/);
  const always = {session_id: session, engagement_time_msec: 1};
  const group = (brand, maker, kind, unit_protocol, unit_model, group_units, group_cloud) => ({name: 'unit_group', params: {
    ...always, brand, maker, kind, unit_protocol, unit_model, group_units, group_cloud,
    fw_version: '1.0.3', release: 'stable', fw_origin: 'official', build: 'esp32s3', edition: 'full', platform: 'matter',
  }});
  assert.deepEqual(body, {
    client_id: '1804289383.846930886',
    consent: {ad_user_data: 'DENIED', ad_personalization: 'DENIED'},
    user_location: {country_id: 'TW'},
    events: [
      {name: 'bridge_report', params: {
        ...always,
        schema: '2', report_type: 'daily',
        fw_version: '1.0.3', release: 'stable', fw_origin: 'official', channel: 'stable',
        build: 'esp32s3', chip: 'esp32s3', edition: 'full', psram: 'yes',
        platform: 'matter', paired: 'yes', mqtt: 'off',
        unit_count: '9', maker_count: '3', makers: 'daikin+hitachi+panasonic',
        brand_count: '3', brands: 'daikin+hitachi+panasonic',
        kinds: 'air_purifier+climate+dehumidifier',
        units: 9, cloud_units: 2,
      }},
      {name: 'bridge_health', params: {
        ...always,
        schema: '2', fw_version: '1.0.3', release: 'stable', fw_origin: 'official', channel: 'stable',
        build: 'esp32s3', chip: 'esp32s3', edition: 'full', psram: 'yes', platform: 'matter',
        brands: 'daikin+hitachi+panasonic',
        uptime_range: 'under_1d', crashed: 'yes', crash_after: '1h_24h',
        crash_at: '4201848e 42018a10 4201b0c4',
        uptime_h: 17, restarts: 3, crashes: 2, hangs: 0, rollbacks: 0, low_voltage: 0, power_ons: 0,
      }},
      group('daikin', 'daikin', 'climate', 'BRP072C', 'unknown', 1, 0),
      group('daikin', 'daikin', 'climate', 'DSIOT', 'unknown', 3, 0),
      group('daikin', 'daikin', 'climate', 'DSIOT', 'FTX00XX', 2, 0),
      group('hitachi', 'hitachi', 'climate', 'AirCloud Home', 'RAS-00XX', 1, 1),
      group('panasonic', 'panasonic', 'air_purifier', 'TaiSEIA', 'F-P00X', 1, 0),
      group('panasonic', 'panasonic', 'dehumidifier', 'Smart App', 'F-Y00XX', 1, 1),
    ],
  });
});

test('a report of an older version goes on as before, without models', async () => {
  const [now, before] = [(await send(report())).sent[0].body.events, (await send(oldReport())).sent[0].body.events];
  const same = {...now[0].params, schema: '1', fw_version: '1.0.0', session_id: before[0].params.session_id};
  assert.deepEqual(before[0], {name: 'bridge_report', params: same});
  assert.equal(before[1].name, 'bridge_health');
  assert.deepEqual(before.slice(2).map(({name, params: p}) => [name, p.brand, p.maker, p.kind, p.group_units, p.group_cloud]), [
    ['unit_group', 'daikin', 'daikin', 'climate', 6, 0],
    ['unit_group', 'hitachi', 'hitachi', 'climate', 1, 1],
    ['unit_group', 'panasonic', 'panasonic', 'air_purifier', 1, 0],
    ['unit_group', 'panasonic', 'panasonic', 'dehumidifier', 1, 1],
  ]);
  assert.ok(before.every((e) => !('unit_model' in e.params) && !('unit_protocol' in e.params)));
  assert.equal((await send(oldUpdate())).sent[0].body.events[0].params.prev_version, '0.10.0');
  // Each format has its own fields: neither passes with the other's.
  assert.equal((await send({...report(), schema: 1})).body.field, 'groups');
  assert.equal((await send({...oldReport(), schema: 2})).body.field, 'groups');
});

test('a model is a model, or nothing', async () => {
  const told = (model, protocol = 'DSIOT') =>
    send({...report(), units: 1, groups: [{brand: 'daikin', kind: 'climate', protocol, model, units: 1, cloud_units: 0}]});
  // The firmware's test reads the same list.
  const cases = JSON.parse(read('../fixtures/usage/models.json'));
  assert.ok(cases.length > 20);
  for (const {given, serial, id, told: model} of cases) {
    const r = await told(model);
    assert.equal(r.status, 204, String(model));
    assert.equal(r.sent[0].body.events[2].params.unit_model, model ?? 'unknown');
    // What only the bridge can know, the unit's own numbers, aside.
    if (given !== model && !serial && !id) assert.equal((await told(given)).body?.field, 'groups', given);
  }
  for (const v of [undefined, 7, '', {}, 'FTX00XX\n']) assert.equal((await told(v)).body?.field, 'groups', String(v));
  for (const v of [7, '', 'x', ' DSIOT', '客廳', 'DSIOT\n', 'ABCDEFGHIJKLMNOP']) {
    assert.equal((await told(null, v)).body?.field, 'groups', String(v));
  }
  assert.equal((await told(null, null)).sent[0].body.events[2].params.unit_protocol, 'unknown');
});

test('nothing of the request itself is passed on', async () => {
  const r = await send(report());
  const all = r.sent[0].url.href + JSON.stringify(r.sent[0].init);
  for (const part of ['192.0.2.7', 'KazeBridge32', 'bridge.example']) assert.ok(!all.includes(part), part);
});

test('an update is a single event with both versions', async () => {
  const r = await send(update());
  assert.equal(r.status, 204);
  const {events} = r.sent[0].body;
  assert.deepEqual(events, [{name: 'bridge_update', params: {
    session_id: events[0].params.session_id, engagement_time_msec: 1, schema: '2',
    fw_version: '1.0.3', prev_version: '1.0.2', release: 'stable', fw_origin: 'official', channel: 'stable',
    build: 'esp32s3', chip: 'esp32s3', edition: 'full', platform: 'matter',
  }}]);
});

test('the test path marks every event, the other none', async () => {
  const debug = await send(report(), {path: '/usage/test'});
  assert.equal(debug.status, 204);
  assert.ok(debug.sent[0].body.events.every((e) => e.params.debug_mode === 1));
  const real = await send(report());
  assert.ok(real.sent[0].body.events.every((e) => !('debug_mode' in e.params)));
});

test('the country only when it is known', async () => {
  for (const country of ['XX', 'T1', null, '', 'tw', 'TWN']) {
    const r = await send(report(), {country});
    assert.equal(r.status, 204);
    assert.ok(!('user_location' in r.sent[0].body), String(country));
  }
});

test("a build of one's own says so in every event", async () => {
  for (const r of [report(), update()]) {
    const {events} = (await send({...r, official: false, crash_at: null})).sent[0].body;
    assert.ok(events.length && events.every((e) => e.params.fw_origin === 'own'));
  }
});

test('how a bridge runs', async () => {
  const health = async (change) => {
    const r = await send({...report(), ...change});
    assert.equal(r.status, 204, JSON.stringify(change));
    return r.sent[0].body.events.find((e) => e.name === 'bridge_health').params;
  };
  const restarts = (change) => ({power: 0, planned: 0, rollback: 0, low_voltage: 0, crash: 0, watchdog: 0, other: 0, ...change});
  for (const [h, want] of [[0, 'under_1d'], [23, 'under_1d'], [24, '1d_7d'], [167, '1d_7d'], [168, '7d_30d'], [719, '7d_30d'], [720, 'over_30d']]) {
    assert.equal((await health({uptime_h: h})).uptime_range, want, String(h));
  }
  for (const [h, want] of [[0, 'under_1h'], [1, '1h_24h'], [23, '1h_24h'], [24, '1d_7d'], [168, 'over_7d'], [null, 'unknown']]) {
    assert.equal((await health({crash_after_h: h})).crash_after, want, String(h));
  }
  const quiet = await health({restarts: restarts(), crash_after_h: null, crash_at: null});
  assert.deepEqual([quiet.crashed, quiet.crash_after, quiet.crash_at, quiet.restarts, quiet.crashes], ['no', 'none', 'none', 0, 0]);
  assert.equal((await health({crash_at: null})).crash_at, 'unknown');
  assert.equal((await health({official: false, crash_at: null})).crash_at, 'unknown');
  const all = await health({restarts: {power: 1, planned: 2, rollback: 3, low_voltage: 4, crash: 5, watchdog: 6, other: 7}});
  assert.deepEqual([all.restarts, all.crashes, all.hangs, all.rollbacks, all.low_voltage, all.power_ons], [28, 11, 6, 3, 4, 1]);
  const hung = await health({restarts: restarts({watchdog: 1}), crash_after_h: 2});
  assert.deepEqual([hung.crashed, hung.crash_after], ['yes', '1h_24h']);
  // Nothing before an update counts for the version after it.
  const updated = await send(update());
  assert.deepEqual(updated.sent[0].body.events.map((e) => e.name), ['bridge_update']);
});

test('versions, builds and an empty bridge', async () => {
  const beta = {...report(), firmware: '1.1.0-beta.2', build: 'esp32-4mb', channel: 'beta', units: 0, groups: []};
  const {params} = (await send(beta)).sent[0].body.events[0];
  assert.equal(params.release, 'beta');
  assert.equal(params.build, 'esp32-4mb');
  assert.equal(params.chip, 'esp32');
  assert.equal(params.unit_count, '0');
  assert.equal(params.maker_count, '0');
  assert.equal(params.makers, 'none');
  assert.equal(params.brands, 'none');
  assert.equal(params.kinds, 'none');
  assert.equal(params.cloud_units, 0);
});

const groupsOf = (...brands) => brands.sort().map((brand) => ({brand, kind: 'climate', protocol: null, model: null, units: 1, cloud_units: 0}));

test('two integrations of one manufacturer are not mixed', async () => {
  const r = await send({...report(), units: 2, groups: groupsOf('panasonic', 'comfortcloud')});
  const {params} = r.sent[0].body.events[0];
  assert.equal(params.maker_count, '1');
  assert.equal(params.makers, 'panasonic');
  assert.equal(params.brand_count, '2');
});

test('names of a build of one\'s own that the relay does not know become other', async () => {
  // "constructor" is a property of every object, and must not count as known.
  const groups = [{brand: 'constructor', kind: 'constructor', protocol: 'constructor', model: null, units: 1, cloud_units: 0}];
  const r = await send({...report(), official: false, crash_at: null, build: 'esp32p4', units: 1, groups});
  assert.equal(r.status, 204);
  const [bridge, , unit] = r.sent[0].body.events;
  assert.equal(bridge.params.build, 'other');
  assert.equal(bridge.params.chip, 'other');
  assert.equal(bridge.params.brands, 'other');
  assert.equal(unit.params.brand, 'other');
  assert.equal(unit.params.maker, 'other');
  assert.equal(unit.params.kind, 'other');
  assert.equal(unit.params.unit_protocol, 'other');
});

// A new brand, kind or protocol of an official version needs no new relay and
// nothing in Analytics.
test('new names of an official version are passed on', async () => {
  const group = (brand, kind, protocol) => ({brand, kind, protocol, model: null, units: 1, cloud_units: 0});
  const groups = [group('constructor', 'heat_pump', 'New Cloud'), group('onecta', 'climate', 'Onecta')];
  const r = await send({...report(), units: 2, groups});
  assert.equal(r.status, 204);
  const [bridge, , unit, old] = r.sent[0].body.events;
  assert.equal(bridge.params.brands, 'constructor+onecta');
  assert.equal(bridge.params.makers, 'constructor+daikin');
  assert.equal(bridge.params.maker_count, '2');
  assert.equal(bridge.params.kinds, 'climate+heat_pump');
  assert.deepEqual([unit.params.brand, unit.params.maker, unit.params.kind, unit.params.unit_protocol],
    ['constructor', 'constructor', 'heat_pump', 'New Cloud']);
  assert.equal(old.params.maker, 'daikin');
  // As before the shape is checked: none of this is an id or a name.
  for (const bad of [group('New Brand', 'climate', null), group('new', 'Heat pump', null), group('new', 'climate', 'http://x?y')]) {
    assert.equal((await send({...report(), units: 1, groups: [bad]})).status, 400);
  }
  // So many that they don't fit one value.
  const many = Array.from({length: 23}, (_, i) => group(`manufacturer_${10 + i}`, 'climate', null));
  const {params} = (await send({...report(), units: 23, groups: many})).sent[0].body.events[0];
  assert.deepEqual([params.brands, params.makers, params.maker_count], ['many', 'many', '23']);
});

test('Analytics takes the largest report', async () => {
  const ids = integrations();
  const seven = await send({...report(), units: 7, groups: groupsOf(...ids.slice(0, 7))});
  assert.equal(seven.sent[0].body.events[0].params.brands, 'many');

  const kinds = ['air_purifier', 'climate', 'dehumidifier', 'fan', 'ventilator'];
  const groups = ids.sort().flatMap((brand) => kinds.map((kind) => ({brand, kind, protocol: 'Wi-Fi Interface', model: 'X'.repeat(30) + '0', units: 1, cloud_units: 1}))).slice(0, 23);
  const r = await send({...report(), units: 23, groups});
  assert.equal(r.status, 204);
  const {events} = r.sent[0].body;
  assert.equal(events.length, 25);
  const longest = await send({...report(), units: ids.length, groups: groupsOf(...ids), crash_at: Array(8).fill('4201848e').join(' ')});
  // The test path adds a parameter to every event.
  const debug = await send(report(), {path: '/usage/test'});
  assert.equal(debug.sent[0].body.events[1].params.debug_mode, 1);
  for (const e of [...events, ...longest.sent[0].body.events, ...debug.sent[0].body.events]) {
    assert.ok(Object.keys(e.params).length <= 25, e.name);
    for (const [k, v] of Object.entries(e.params)) {
      assert.ok(k.length <= 40 && String(v).length <= 100, `${k}: ${v}`);
    }
  }
});

test('a report that is not exactly right is refused, and not passed on', async () => {
  const group = (change) => ({...report(), groups: [{...report().groups[0], ...change}, ...report().groups.slice(1)]});
  const without = (name) => { const r = report(); delete r[name]; return r; };
  const cases = [
    ['a field too many', {...report(), name: 'Living Room'}, 'name'],
    ['updated_from in a daily report', {...report(), updated_from: '0.10.0'}, 'updated_from'],
    ['an update without it', {...report(), report: 'update'}, 'updated_from'],
    ['no paired', without('paired'), 'paired'],
    ['no official', without('official'), 'official'],
    ['no groups', without('groups'), 'groups'],
    ['no restarts', without('restarts'), 'restarts'],
    ['a cause too few', {...report(), restarts: {crash: 1}}, 'restarts'],
    ['a cause too many', {...report(), restarts: {...report().restarts, task: 1}}, 'restarts'],
    ['a cause as text', {...report(), restarts: {...report().restarts, crash: 'abort()'}}, 'restarts'],
    ['too many restarts', {...report(), restarts: {...report().restarts, crash: 1000}}, 'restarts'],
    ['restarts as a list', {...report(), restarts: [1]}, 'restarts'],
    ['an uptime below zero', {...report(), uptime_h: -1}, 'uptime_h'],
    ['no word on the crash', without('crash_after_h'), 'crash_after_h'],
    ['a time without a crash', {...report(), restarts: {...report().restarts, crash: 0}}, 'crash_after_h'],
    ['no word on its place', without('crash_at'), 'crash_at'],
    ['a place without a crash', {...report(), restarts: {...report().restarts, crash: 0}, crash_after_h: null}, 'crash_at'],
    ['a place in a build of one\'s own', {...report(), official: false}, 'crash_at'],
    ['a place in words', {...report(), crash_at: 'dyson:ABC'}, 'crash_at'],
    ['a place as a number', {...report(), crash_at: 1107395726}, 'crash_at'],
    ['nine places', {...report(), crash_at: Array(9).fill('4201848e').join(' ')}, 'crash_at'],
    ['an empty place', {...report(), crash_at: ''}, 'crash_at'],
    ['an unknown report', {...report(), report: 'hourly'}, 'report'],
    ['a number as text', {...report(), units: '9'}, 'units'],
    ['a flag as a number', {...report(), psram: 1}, 'psram'],
    ['half a unit', {...report(), units: 8.5}, 'units'],
    ['a sum that differs', {...report(), units: 8}, 'units'],
    ['too many units', {...report(), units: 65}, 'units'],
    ['groups that are not a list', {...report(), groups: {}}, 'groups'],
    ['a group that is not an object', {...report(), groups: [null]}, 'groups'],
    ['a group with a field too many', group({serial: 'A1'}), 'groups'],
    ['an empty group', group({units: 0}), 'groups'],
    ['more through a cloud than there are', group({cloud_units: 7}), 'groups'],
    ['a brand that is no id', group({brand: 'Daikin Industries'}), 'groups'],
    ['the same group twice', {...report(), units: 2, groups: [report().groups[0], report().groups[0]]}, 'groups'],
    ['models out of order', {...report(), units: 5, groups: [report().groups[2], report().groups[1]]}, 'groups'],
    ['a group without a model', group({model: undefined}), 'groups'],
    ['groups out of order', {...report(), groups: report().groups.reverse()}, 'groups'],
    ['an id that starts with 0', {...report(), id: '0123.456'}, 'id'],
    ['an id in one part', {...report(), id: '1804289383'}, 'id'],
    ['an id with a line after it', {...report(), id: '1.2\n'}, 'id'],
    ['a version with words', {...report(), firmware: '1.0.0-dirty'}, 'firmware'],
    ['a build with capitals', {...report(), build: 'ESP32'}, 'build'],
    ['another channel', {...report(), channel: 'nightly'}, 'channel'],
  ];
  for (const [what, body, field] of cases) {
    const r = await send(body);
    assert.equal(r.status, 400, what);
    assert.deepEqual(r.body, {error: 'bad_report', field}, what);
    assert.equal(r.sent.length, 0, what);
  }
  const many = Array.from({length: 25}, (_, i) => ({...groupsOf(`b${String(i).padStart(2, '0')}`)[0]}));
  assert.equal((await send({...report(), units: 25, groups: many})).body.field, 'groups');
});

test('formats it does not know', async () => {
  for (const schema of [0, 3, '1', '2', undefined]) {
    const r = await send({...report(), schema});
    assert.equal(r.status, 400);
    assert.deepEqual(r.body, {error: 'schema'});
    assert.equal(r.sent.length, 0);
  }
  for (const body of ['', '{', '[]', 'null', '"x"']) {
    const r = await send(body);
    assert.equal(r.status, 400, body);
    assert.equal(r.body.error, 'bad_report', body);
  }
});

test('requests that are not a report', async () => {
  const status = async (body, options) => (await send(body, options)).status;
  assert.equal(await status(report(), {headers: {'Content-Type': 'text/plain'}}), 415);
  assert.equal(await status(report(), {headers: {'Content-Type': 'application/jsonp'}}), 415);
  assert.equal(await status(report(), {headers: {'Content-Type': 'application/json; charset=utf-8'}}), 204);
  assert.equal(await status(report(), {headers: {'Content-Length': null}}), 411);
  const long = JSON.stringify(report()) + ' '.repeat(4096);
  assert.equal(await status(long), 413);
  assert.equal(await status(long, {headers: {'Content-Length': '100'}}), 413);
  assert.equal(await status(report(), {headers: {'Content-Length': 'x'}}), 413);
  for (const path of ['/usage/', '/usage/v1/', '/usage/v2', '/usage']) assert.equal(await status(report(), {path}), 404, path);
  assert.equal(await status(null, {method: 'GET', path: '/usage/test'}), 405);
  const del = await send(null, {method: 'DELETE'});
  assert.equal(del.status, 405);
  assert.equal(del.headers.get('Allow'), 'GET, POST');
  const hello = await send(null, {method: 'GET'});
  assert.equal(hello.status, 200);
  assert.deepEqual(hello.body, {schemas: [1, 2]});
  assert.equal(hello.headers.get('Access-Control-Allow-Origin'), null);
});

test('Google not answering, and secrets that are not set', async () => {
  for (const google of [500, 302, 'down']) {
    const r = await send(report(), {google});
    assert.equal(r.status, 502);
    assert.deepEqual(r.body, {error: 'upstream'});
  }
  for (const env of [{}, {GA_MEASUREMENT_ID: 'x'}, {GA_API_SECRET: 'x'}]) {
    const r = await send(report(), {env});
    assert.equal(r.status, 503);
    assert.equal(r.sent.length, 0);
  }
});

// The integrations of a firmware build: KB_INT_<ID> in config/user_config.h.
function integrations() {
  return [...read('../../config/user_config.h').matchAll(/^#define KB_INT_(\w+)/gm)].map((m) => m[1].toLowerCase());
}

test('every integration has a manufacturer, every kind, protocol and build a name', async () => {
  // As a build of one's own gives them: only then do the lists count.
  const own = {...report(), official: false, crash_at: null};
  const ids = integrations();
  assert.ok(ids.length >= 13);
  for (const id of ids) {
    const {events} = (await send({...own, units: 1, groups: groupsOf(id)})).sent[0].body;
    assert.equal(events[2].params.brand, id);
    assert.notEqual(events[2].params.maker, 'other', id);
  }
  const names = read('../../components/kb_core/src/kb_kinds.c').match(/KIND_NAMES\[\][^{]*\{([^}]*)\}/)[1];
  const kinds = [...names.matchAll(/"(\w+)"/g)].map((m) => m[1]).filter((k) => k !== 'unknown');
  assert.ok(kinds.length >= 5);
  for (const kind of kinds) {
    const groups = [{...groupsOf('daikin')[0], kind}];
    assert.equal((await send({...own, units: 1, groups})).sent[0].body.events[2].params.kind, kind);
  }
  // The names the pages show for how a unit is reached: constants of the
  // integrations, two in Panasonic's code and Daikin's list.
  const dir = new URL('../../components/', import.meta.url);
  const sources = readdirSync(dir, {recursive: true}).filter((f) => /^kb_int_\w+\/src\/\w+\.[ch]$/.test(f)).map((f) => readFileSync(new URL(f, dir), 'utf8')).join('\n');
  const protocols = [
    ...[...sources.matchAll(/^#define \w+_PROTOCOL\w* "([^"]+)"/gm)].map((m) => m[1]),
    ...[...sources.matchAll(/\? "([^"]+)" : "([^"]+)", sizeof\(c->protocol\)/g)].flatMap((m) => [m[1], m[2]]),
    ...[...sources.match(/PROTO_LABELS\[\] = \{([^}]*)\}/)[1].matchAll(/"(\w+)"/g)].map((m) => m[1]),
  ];
  assert.ok(protocols.length >= 23, 'protocols in the integrations');
  for (const protocol of protocols) {
    const groups = [{...groupsOf('daikin')[0], protocol}];
    assert.equal((await send({...own, units: 1, groups})).sent[0].body.events[2].params.unit_protocol, protocol);
  }
  const builds = [...read('../../tools/build.sh').matchAll(/^\s*(esp32[a-z0-9-]*)\)/gm)].map((m) => m[1]);
  assert.ok(builds.length >= 4, 'builds in tools/build.sh');
  for (const build of builds) {
    assert.equal((await send({...report(), build})).sent[0].body.events[0].params.build, build);
  }
});

test('no key is written down', () => {
  for (const name of ['worker.mjs', 'wrangler.toml']) {
    const source = read(`../../relay/usage/${name}`);
    assert.doesNotMatch(source, /G-[A-Z0-9]{6,}/);
    assert.doesNotMatch(source, /api_secret=\w/);
    assert.doesNotMatch(source, /account_id|zone_id/);
  }
});
