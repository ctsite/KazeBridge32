// SPDX-License-Identifier: GPL-3.0-or-later
//
// The usage statistics relay: a Cloudflare Worker between the bridges whose
// owners share statistics and Google Analytics (docs/usage-statistics.md).
//
// A bridge posts its own small report. The relay checks every field, adds
// the country the request came from, and passes the numbers on as Analytics
// events. The bridge's address, headers and anything else stay here, and
// nothing is logged or stored. The two values that let anyone write to the
// Analytics property are secrets of the Worker (GA_MEASUREMENT_ID and
// GA_API_SECRET), so they are in neither the firmware nor this repository.
//
// A new report format is deployed here before a firmware that sends it.

const COLLECT = 'https://www.google-analytics.com/mp/collect';
const MAX_BODY = 4096;
// Analytics takes 25 events at once, and two are about the bridge.
const MAX_GROUPS = 23;
const MAX_UNITS = 64;
const MAX_HOURS = 99999;
const MAX_RESTARTS = 999;
const MAX_VALUE = 100; // characters in one value, for Analytics
// Six ids of 15 characters still fit.
const MAX_BRANDS_LISTED = 6;

// The next three lists needn't grow with the firmware: a name an official
// version gives comes from the project's own code and is passed on, known here
// or not (named). They are for builds of one's own, whose names could say
// whose they are, and for the manufacturers.

// Integration id to manufacturer. "Mixed" is about manufacturers: a home
// that reaches Panasonic both locally and through Comfort Cloud isn't. An id
// that isn't here counts as a manufacturer of its own, so only another way to
// one that is here needs a line.
const BRANDS = new Map([
  ['daikin', 'daikin'],
  ['onecta', 'daikin'],
  ['skyporthome', 'daikin'],
  ['panasonic', 'panasonic'],
  ['comfortcloud', 'panasonic'],
  ['hitachi', 'hitachi'],
  ['aircloud', 'hitachi'],
  ['exosite', 'exosite'],
  ['mhi', 'mhi'],
  ['airmon', 'mhi'],
  ['echonet', 'echonet'],
  ['airzone', 'airzone'],
  ['mihome', 'mihome'],
  ['dyson', 'dyson'],
  ['melectw', 'melec'],
  ['melec', 'melec'],
  ['kumo', 'melec'],
]);
const KINDS = new Set(['climate', 'dehumidifier', 'air_purifier', 'ventilator', 'fan']);
// How a bridge talks to a unit, by the names its page shows.
const PROTOCOLS = new Set([
  'DSIOT', 'BRP069', 'AIRBASE', 'BRP072C', 'SKYFI', 'Onecta', 'SkyportHome', 'TaiSEIA', 'Smart App', 'Comfort Cloud',
  'AirCloud Home', 'airCloud', 'Exosite', 'WF-RAC', 'AIRMON', 'ECHONET Lite', 'Local API', 'Dyson', 'IoT Module',
  'Wi-Fi Interface', 'MELCloud Home', 'Kumo', 'Comfort', 'kumo cloud', 'MIoT',
]);
const BUILDS = new Set(['esp32', 'esp32-4mb', 'esp32s3', 'esp32c6']);
const CAUSES = ['power', 'planned', 'rollback', 'low_voltage', 'crash', 'watchdog', 'other'];

const text = (pattern) => (v) => typeof v === 'string' && pattern.test(v);
const oneOf = (...values) => (v) => values.includes(v);
const flag = (v) => typeof v === 'boolean';
const count = (min, max) => (v) => Number.isInteger(v) && v >= min && v <= max;

// Bridges stay on old versions for years, so every format ever sent is taken.
// 2 (from 1.0.3) adds the protocol and the model to each group.
const SCHEMAS = [1, 2];
const VERSION = /^[0-9]{1,3}\.[0-9]{1,3}\.[0-9]{1,3}(-beta\.[0-9]{1,3})?$/;

// Every field a report may have. Anything else in it is refused, so what
// the privacy page lists is all that can ever pass through here.
const REPORT = {
  schema: oneOf(...SCHEMAS),
  report: oneOf('first', 'daily', 'update'),
  id: text(/^[1-9][0-9]{0,9}\.[1-9][0-9]{0,9}$/),
  firmware: text(VERSION),
  official: flag,
  build: text(/^[a-z0-9][a-z0-9-]{1,15}$/),
  channel: oneOf('stable', 'beta'),
  edition: oneOf('full', 'reduced'),
  psram: flag,
  platform: oneOf('homekit', 'matter', 'none'),
  paired: flag,
  mqtt: flag,
  uptime_h: count(0, MAX_HOURS),
  restarts: (v) => isObject(v) && !badField(v, RESTARTS),
  crash_after_h: (v) => v === null || count(0, MAX_HOURS)(v),
  // Addresses in the firmware's code: the crash, then its callers.
  crash_at: (v) => v === null || text(/^[0-9a-f]{8}( [0-9a-f]{8}){0,7}$/)(v),
  units: count(0, MAX_UNITS),
  groups: (v) => Array.isArray(v) && v.length <= MAX_GROUPS,
};
const RESTARTS = Object.fromEntries(CAUSES.map((cause) => [cause, count(0, MAX_RESTARTS)]));
const GROUP = {
  brand: text(/^[a-z][a-z0-9_]{0,14}$/),
  kind: text(/^[a-z][a-z0-9_]{0,14}$/),
  units: count(1, MAX_UNITS),
  cloud_units: count(0, MAX_UNITS),
};
// What a device calls its model: plain letters with a digit among them, and
// no number long enough to be the one of a single device. The bridge sends
// null for anything else (usage_model in the firmware).
const MODEL = /^(?=.*[0-9])(?!.*[0-9]{8})(?!.*[0-9A-Fa-f]{12})[A-Za-z0-9][A-Za-z0-9 .\/()+_-]{0,29}[A-Za-z0-9.\/()+_-]$/;
const orNull = (check) => (v) => v === null || check(v);
const GROUPS = {
  1: GROUP,
  2: {...GROUP, protocol: orNull(text(/^[A-Za-z0-9][A-Za-z0-9 .\/()+_-]{1,14}$/)), model: orNull(text(MODEL))},
};

const isObject = (v) => typeof v === 'object' && v !== null && !Array.isArray(v);

// The name of the first field that is missing, wrong or not known, or null.
function badField(value, fields) {
  for (const name of Object.keys(fields)) {
    if (!Object.hasOwn(value, name) || !fields[name](value[name])) return name;
  }
  return Object.keys(value).find((name) => !Object.hasOwn(fields, name)) ?? null;
}

// A hang that the watchdog ended is a crash to whoever has the bridge.
const crashes = (r) => r.restarts.crash + r.restarts.watchdog;

function badReport(r) {
  const fields = r.report === 'update' ? {...REPORT, updated_from: text(VERSION)} : REPORT;
  const bad = badField(r, fields);
  if (bad) return bad;
  if (r.crash_after_h !== null && !crashes(r)) return 'crash_after_h';
  // Nobody here can look up the addresses of a build of somebody's own.
  if (r.crash_at !== null && !(crashes(r) && r.official)) return 'crash_at';
  let units = 0;
  let before = '';
  for (const g of r.groups) {
    if (!isObject(g) || badField(g, GROUPS[r.schema]) || g.cloud_units > g.units) return 'groups';
    // Sorted by brand, kind, protocol and model, each combination once. A
    // line break sorts before every character these may have.
    const key = [g.brand, g.kind, g.protocol ?? '', g.model ?? ''].join('\n');
    if (key <= before) return 'groups';
    before = key;
    units += g.units;
  }
  return units === r.units ? null : 'units';
}

const known = (names, v) => (names.has(v) ? v : 'other');
const yes = (v) => (v ? 'yes' : 'no');
const distinct = (values) => [...new Set(values)].sort();
// Hours as text to group by.
const uptimeRange = (h) => (h < 24 ? 'under_1d' : h < 7 * 24 ? '1d_7d' : h < 30 * 24 ? '7d_30d' : 'over_30d');
const crashRange = (h) => (h < 1 ? 'under_1h' : h < 24 ? '1h_24h' : h < 7 * 24 ? '1d_7d' : 'over_7d');

// The report as Analytics events: one for what the bridge is, one for how
// it runs and one for each group of devices; or, after an update, a single
// one that says which version it was updated from.
function toEvents(r, session, debug) {
  const build = known(BUILDS, r.build);
  const release = r.firmware.includes('-beta.') ? 'beta' : 'stable';
  // What the bridge says about its own signature: nothing here can check it.
  const origin = r.official ? 'official' : 'own';
  // engagement_time_msec makes the bridge count as an active user.
  const common = {session_id: session, engagement_time_msec: 1};
  if (debug) common.debug_mode = 1;
  const bridge = {
    schema: String(r.schema),
    fw_version: r.firmware,
    release,
    fw_origin: origin,
    channel: r.channel,
    build,
    chip: build.split('-')[0],
    edition: r.edition,
    platform: r.platform,
  };
  if (r.report === 'update') {
    return [{name: 'bridge_update', params: {...common, ...bridge, prev_version: r.updated_from}}];
  }

  const named = (names, v) => (r.official ? v : known(names, v));
  const groups = r.groups.map((g) => ({
    brand: named(BRANDS, g.brand),
    maker: BRANDS.get(g.brand) ?? named(BRANDS, g.brand),
    kind: named(KINDS, g.kind),
    group_units: g.units,
    group_cloud: g.cloud_units,
    // Older bridges don't tell these two: nothing then, not "unknown".
    ...(r.schema > 1 && {
      unit_protocol: g.protocol === null ? 'unknown' : named(PROTOCOLS, g.protocol),
      unit_model: g.model ?? 'unknown',
    }),
  }));
  const brands = distinct(groups.map((g) => g.brand));
  const makers = distinct(groups.map((g) => g.maker));
  const kinds = distinct(groups.map((g) => g.kind));
  const list = (values) => {
    const all = values.join('+') || 'none';
    return all.length > MAX_VALUE ? 'many' : all;
  };
  const listed = brands.length > MAX_BRANDS_LISTED ? 'many' : list(brands);
  const crashed = crashes(r);
  return [
    {name: 'bridge_report', params: {
      ...common,
      ...bridge,
      report_type: r.report,
      psram: yes(r.psram),
      paired: yes(r.paired),
      mqtt: r.mqtt ? 'on' : 'off',
      // The counts once as text, to group by, and once as numbers, to add up.
      unit_count: String(r.units),
      maker_count: String(makers.length),
      makers: list(makers),
      brand_count: String(brands.length),
      brands: listed,
      kinds: list(kinds),
      units: r.units,
      cloud_units: r.groups.reduce((sum, g) => sum + g.cloud_units, 0),
    }},
    {name: 'bridge_health', params: {
      ...common,
      ...bridge,
      psram: yes(r.psram),
      brands: listed,
      uptime_range: uptimeRange(r.uptime_h),
      crashed: yes(crashed),
      crash_after: !crashed ? 'none' : r.crash_after_h === null ? 'unknown' : crashRange(r.crash_after_h),
      crash_at: !crashed ? 'none' : r.crash_at ?? 'unknown',
      uptime_h: r.uptime_h,
      restarts: CAUSES.reduce((sum, cause) => sum + r.restarts[cause], 0),
      crashes: crashed,
      hangs: r.restarts.watchdog,
      rollbacks: r.restarts.rollback,
      low_voltage: r.restarts.low_voltage,
      power_ons: r.restarts.power,
    }},
    ...groups.map((g) => ({name: 'unit_group', params: {
      ...common, ...g, fw_version: r.firmware, release, fw_origin: origin, build, edition: r.edition, platform: r.platform,
    }})),
  ];
}

function answer(status, body, headers = {}) {
  const all = {'Cache-Control': 'no-store', ...headers};
  if (body === undefined) return new Response(null, {status, headers: all});
  return new Response(JSON.stringify(body), {status, headers: {...all, 'Content-Type': 'application/json'}});
}

export default {
  async fetch(request, env) {
    const path = new URL(request.url).pathname;
    // The test path does the same, but its events reach only Analytics'
    // DebugView and no report.
    const debug = path === '/usage/test';
    if (!debug && path !== '/usage/v1') return answer(404, {error: 'not_found'});
    if (request.method === 'GET' && !debug) return answer(200, {schemas: SCHEMAS});
    if (request.method !== 'POST') return answer(405, {error: 'method'}, {Allow: debug ? 'POST' : 'GET, POST'});

    // A web page can't send this type to another site without asking first,
    // and the relay never agrees, so no page can report on a visitor's behalf.
    if (!/^application\/json\s*(;|$)/i.test(request.headers.get('Content-Type') ?? '')) {
      return answer(415, {error: 'type'});
    }
    const length = request.headers.get('Content-Length');
    if (length === null) return answer(411, {error: 'length'});
    if (!(Number(length) <= MAX_BODY)) return answer(413, {error: 'size'});

    let report;
    try {
      const body = await request.arrayBuffer();
      if (body.byteLength > MAX_BODY) return answer(413, {error: 'size'});
      report = JSON.parse(new TextDecoder().decode(body));
    } catch {
      return answer(400, {error: 'bad_report', field: ''});
    }
    if (!isObject(report)) return answer(400, {error: 'bad_report', field: ''});
    if (!SCHEMAS.includes(report.schema)) return answer(400, {error: 'schema'});
    const field = badReport(report);
    if (field) return answer(400, {error: 'bad_report', field});
    if (!env.GA_MEASUREMENT_ID || !env.GA_API_SECRET) return answer(503, {error: 'not_set_up'});

    const payload = {
      client_id: report.id,
      consent: {ad_user_data: 'DENIED', ad_personalization: 'DENIED'},
      events: toEvents(report, String(Math.floor(Date.now() / 1000)), debug),
    };
    // XX is unknown and T1 is Tor: no country then.
    const country = request.cf?.country;
    if (/^[A-Z]{2}$/.test(country ?? '') && country !== 'XX') payload.user_location = {country_id: country};

    // A new request, so none of the bridge's headers go along.
    const url = `${COLLECT}?${new URLSearchParams({measurement_id: env.GA_MEASUREMENT_ID, api_secret: env.GA_API_SECRET})}`;
    try {
      const sent = await fetch(url, {
        method: 'POST',
        headers: {'Content-Type': 'application/json'},
        body: JSON.stringify(payload),
        redirect: 'manual',
        signal: AbortSignal.timeout(8000),   // the bridge waits 10 seconds
      });
      return sent.ok ? answer(204) : answer(502, {error: 'upstream'});
    } catch {
      return answer(502, {error: 'upstream'});
    }
  },
};
