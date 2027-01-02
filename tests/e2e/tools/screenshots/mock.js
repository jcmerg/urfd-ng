// Mock urfd WebSocket + tcd monitor for the documentation screenshots of urfd-ng.
// Only placeholder callsigns (N0CALL..N9CALL), DMR ID 1234567, reflector URF123,
// and only what the public repo may show (no private plugins).
// node mock.js <urfd-ng checkout>: dashboard on :8081, tcd monitor on :8082
// MOCK_OLD=1 plays an older urfd: no ysf_vw and no ysf_mode
// MOCK_MULTI=1 plays a tcd for two reflectors (main, club); MOCK_POOL=2 starts it in balance;
// MOCK_CLUB=hamclub1 names the second one otherwise (a long name)
// MOCK_PRIVATE=1 adds private channels (8 with one reflector; 8 and 12 with two, two in use each)
const http = require('http'), fs = require('fs'), path = require('path');
const { WebSocketServer } = require('ws');

const URFD = path.resolve(process.argv[2] || path.join(__dirname, '../../../..'));   // the urfd-ng checkout (default: the one this lives in)
const DASH = path.join(URFD, 'dashboard');
const now = () => Math.floor(Date.now() / 1000);
const T0 = now();
const started = T0 - (6 * 86400 + 4 * 3600 + 17 * 60);

const ver = (() => {
  const v = fs.readFileSync(path.join(URFD, 'reflector/Version.h'), 'utf8');
  return ['MAJOR', 'MINOR', 'REVISION'].map(k => v.match(new RegExp('URFD_VERSION_' + k + '\\s+(\\d+)'))[1]).join('.');
})();
// tcd shares urfd-ng's version since 4.44.1; an older checkout has its own
const tcdVer = (fs.readFileSync(path.join(URFD, 'tcd/Version.h'), 'utf8').match(/TCD_VERSION "([^"]+)"/) || [null, ver])[1];

// ---------------------------------------------------------------- urfd
const modules = [
  { name: 'A', description: 'Wide area', echo: false, transcoded: true, YSFDGID: 10, NXDNRAN: 1, DMRplus: 4001 },
  { name: 'B', description: 'Regional', echo: false, transcoded: false, YSFDGID: 11, NXDNRAN: 2, DMRplus: 4002 },
  { name: 'D', description: 'DMR bridge', echo: false, transcoded: true, YSFDGID: 12, NXDNRAN: 3, DMRplus: 4004 },
  { name: 'F', description: 'FM link', echo: false, transcoded: true, YSFDGID: 13 },
  { name: 'M', description: 'M17', echo: false, transcoded: true, YSFDGID: 14 },
  { name: 'S', description: 'Chat', echo: false, transcoded: false, YSFDGID: 15 },
  { name: 'Z', description: 'Echo test', echo: true, transcoded: true, YSFDGID: 99 },
];
const mappings = {
  A: [{ protocol: 'MMDVMClient', type: 'TG', id: 12345, timeslot: 2 }, { protocol: 'DCSClient', type: 'Module', id: 'C', remote_name: 'dcs999.example.org:30051', connected: true }],
  D: [{ protocol: 'MMDVMClient', type: 'TG', id: 12346, timeslot: 2 }, { protocol: 'MMDVMClient', type: 'TG', id: 12399, timeslot: 2, expires: T0 + 640 }],
  F: [{ protocol: 'SVX', type: 'TG', id: 4711 }, { protocol: 'USRP', type: 'Bridge' }],
  M: [], S: [], B: [{ protocol: 'YSFClient', type: 'DG-ID', id: 20, remote_name: 'ysf.example.org:42000', connected: true }], Z: [],
};
// YSF VW modules (urfd 4.43.7): A transcoded, B without transcoder, D transcoded but not VW
const OLD = !!process.env.MOCK_OLD;
const ysfVw = 'AB';
modules.forEach(m => { m.mappings = mappings[m.name]; m.linked_nodes = 0; });

const protocols = [
  ['DExtra', 30001], ['DPlus', 20001], ['DCS', 30051], ['G3', 40000], ['MMDVM', 62030], ['DMRPlus', 8880],
  ['M17', 17000], ['YSF', 42000], ['P25', 41000], ['NXDN', 41400], ['URF', 10017], ['USRP', 34001], ['SVX', 5300],
  ['MMDVMClient', 0], ['DCSClient', 0], ['YSFClient', 0],
].map(([name, port]) => ({ name, port }));

// a hotspot with static TGs (urfd 4.41.0): D on TS1, A and B on TS2, B the dynamic
// one it keyed up on, unlinking in 3:42 without a call (urfd 4.42.0)
const n3slots = { modules: 'DAB', ts1: 'D', ts2: 'AB', ts2_dynamic: 'B', ts2_expires: T0 + 222, ts2_left: 222 };
const cs = (c, m) => (c + '        ').slice(0, 8) + (m || '');
const links = [
  ['N0CALL', 'B', 'DCS', 'A', 3600 * 5], ['N1CALL', 'C', 'DExtra', 'A', 3600 * 26], ['N2CALL', 'D', 'DPlus', 'B', 1800],
  ['N3CALL', '', 'MMDVM', 'D', 3600 * 3, n3slots], ['N4CALL', '', 'YSF', 'A', 7200], ['N5CALL', '', 'M17', 'M', 900],
  ['N6CALL', 'B', 'DCS', 'S', 3600 * 50], ['N7CALL', '', 'NXDN', 'D', 600], ['N8CALL', 'G', 'DExtra', 'A', 3600 * 72],
  ['N9CALL', '', 'SVX', 'F', 3600 * 9], ['N0CALL', 'L', 'P25', 'D', 4000],
].map(([c, s, p, m, age, extra]) => Object.assign({
  callsign: cs(c, s), protocol: p, reflector_module: m, modules: m, connect_time: T0 - age,
  last_heard_time: T0 - Math.floor(age / 7), ip: '*.*.' + (20 + age % 200) + '.' + (age % 250),
}, extra || {}));
// MOCK_LOGIN=1: two that are silent without a login
if (process.env.MOCK_LOGIN) for (const i of [5, 6]) Object.assign(links[i], { login_needed: links[i].modules, modules: '', reflector_module: ' ' });
modules.forEach(m => { m.linked_nodes = links.filter(l => l.modules.includes(m.name)).length; });

const peers = [
  { callsign: 'XLX999  ', protocol: 'XLX', modules: 'AD', connect_time: T0 - 86400 * 3, last_heard_time: T0 - 40, ip: '*.*.12.34',
    clients: [{ callsign: 'XLX999 A', protocol: 'XLX', reflector_module: 'A' }] },
  { callsign: 'URF998  ', protocol: 'URF', modules: 'ABS', connect_time: T0 - 3600 * 7, last_heard_time: T0 - 300, ip: '*.*.56.78', clients: [] },
];

const names = ['Tom', 'Anna', 'Peter', 'Maria', 'Jan', 'Eva', 'Paul', 'Lena', 'Max', 'Sara'];
function audio(level, extra) {
  return Object.assign({ duration_ms: 8200, speech_percent: 84.2, level_in_db: level, peak_in_db: level + 11.3, clipped_percent: 0,
    level_out_db: -16.2, agc_db: { avg: -16 - level, min: -16 - level - 3, max: -16 - level + 2 },
    fec: { frames: 410, corrected: 6, uncorrectable: 0, bits: 7 } }, extra || {});
}
const heard = [
  ['N3CALL', '', 'D', 'MMDVM', 'N3CALL', 25, audio(-21.4)],
  ['N1CALL', 'ID51', 'A', 'DExtra', 'N1CALL  C', 140, audio(-18.0), 'JO40fd', 50.14583, 8.375],
  ['N5CALL', '', 'M', 'M17', 'N5CALL', 420, null, 'JO31lk', 51.4375, 6.875],
  ['N7CALL', '', 'D', 'NXDN', 'N7CALL', 610, audio(-38.5)],
  ['N4CALL', '', 'A', 'YSF', 'N4CALL', 980, audio(-7.1, { clipped_percent: 6.4, peak_in_db: -0.2 })],
  ['N9CALL', '', 'F', 'SVX', 'N9CALL', 1430, audio(-24.3, { fec: undefined })],
  ['N0CALL', '', 'A', 'DCS', 'N0CALL  B', 2210, audio(-19.8)],
  ['N6CALL', '', 'S', 'DCS', 'N6CALL  B', 3100, null],
  ['N4CALL', '', 'D', 'YSF', 'N4CALL', 3700, null],
  ['N2CALL', 'ID52', 'B', 'DPlus', 'N2CALL  D', 4300, null],
  ['N8CALL', '', 'Z', 'DExtra', 'N8CALL  G', 5200, audio(-22.0, { duration_ms: 1100, speech_percent: 60 })],
  ['N0CALL', '', 'D', 'P25', 'N0CALL  L', 7800, audio(-26.0, { network_lost: 31 })],
];
const lastHeard = heard.map(([c, sfx, mod, proto, via, age, au, loc, lat, lon], i) => {
  const u = { callsign: cs(c), name: names[i % names.length], via_node: cs(via.slice(0, 8).trim(), via.slice(8).trim()), via_peer: 'URF123  ',
    on_module: mod, protocol: proto, last_heard_time: T0 - age };
  if (sfx) u.suffix = sfx;
  if (loc) Object.assign(u, { locator: loc, latitude: lat, longitude: lon });
  if (au) { if (au.fec === undefined) delete au.fec; u.audio = au; }
  // the length urfd sends when a stream ended (urfd 4.40.6), on every module: N6CALL's a kerchunk
  // N4CALL on D a 1.2 s call too short for tcd's report: "Short" (Dashboard 3.1.12)
  u.duration_ms = au ? au.duration_ms : c === 'N6CALL' ? 900 : c === 'N4CALL' ? 1200 : 6400;
  return u;
});
// YSF stations carry ysf_mode (urfd 4.43.7): VW on module A, DN on module D
if (!OLD) lastHeard.forEach(u => { if (u.protocol === 'YSF') u.ysf_mode = u.on_module === 'A' ? 'VW' : 'DN'; });
// one station on the air
const onAir = { callsign: cs('N1CALL'), suffix: 'ID51', name: 'Anna', via_node: cs('N1CALL', 'C'), via_peer: 'URF123  ', on_module: 'A',
  protocol: 'DExtra', last_heard_time: T0 - 12, locator: 'JO40fd', latitude: 50.14583, longitude: 8.375 };
lastHeard.unshift(Object.assign({}, onAir));
// MOCK_FLOOD=1: 45 calls on module A within the last minutes, newer than all others: the
// log without filter keeps room for the other modules (last_heard_module_rows), for checking only
if (process.env.MOCK_FLOOD) for (let i = 45; i >= 1; i--)
  lastHeard.splice(1, 0, { callsign: cs('N' + (i % 10) + 'CALL'), name: names[i % names.length], via_node: cs('N0CALL', 'A'), via_peer: 'URF123  ',
    on_module: 'A', protocol: 'MMDVM', last_heard_time: T0 - 14 - i, duration_ms: 6400, audio: audio(-20) });

function ev(type, payload) { return JSON.stringify({ event_type: type, timestamp: now(), payload }); }
function initial() {
  return ev('initial_connect', { version: ver, server_started: started, current_time: now(), uptime_seconds: now() - started,
    reflector: { callsign: 'URF123', country: 'US', sponsor: 'Example club', dashboard_url: 'https://urf123.example.org', email: 'sysop@example.org' },
    dashboard: { motd: 'Welcome to URF123. Module Z is the echo test.', last_heard_rows: 40, last_heard_module_rows: 10, links_rows: 100, peers_rows: 100, filter: true,
      links_ip: true, peers_ip: true, admin: true, login_page: !!process.env.MOCK_LOGIN },
    modules: modules.map(m => Object.assign({}, m, OLD ? {} : { ysf_vw: ysfVw.includes(m.name) }, { on_air: m.name === 'A' ? onAir.callsign : '', on_air_name: m.name === 'A' ? 'Anna' : '' })),
    protocols });
}
function snapshot() {
  return ev('state_snapshot', { server_started: started, current_time: now(), uptime_seconds: now() - started, transcoded: 'ADFMZ',
    ...(OLD ? {} : { ysf_vw: ysfVw }), links, last_heard: lastHeard, peers,
    open_channels: [{ module: 'A', user: onAir.callsign, callsign: onAir.via_node, name: 'Anna', protocol: 'DExtra' }] });
}

const admin = {
  status: { status: 'ok', reflector: 'URF123', version: ver, modules: 'ABDFMSZ', mmdvm_active: true, svxs_active: true, dcsclient_active: true,
    ysfclient_active: true, mmdvm_server_active: true, plugins: [], blocks: [{ from: 'YSF', to: 'NXDN' }, { from: 'NXDN', to: 'YSF' }],
    active_protocols: protocols.map(p => p.name) },
  tg_list: { status: 'ok', mappings: [
    { protocol: 'mmdvmclient', tg: 12345, module: 'A', ts: 2, static: true, primary: true },
    { protocol: 'mmdvmclient', tg: 12346, module: 'D', ts: 2, static: true, primary: true },
    { protocol: 'mmdvmclient', tg: 12399, module: 'D', ts: 2, static: false, primary: false, remaining: 640 },
    { protocol: 'svx', tg: 4711, module: 'F', static: true, primary: true } ] },
  dcs_map_list: { status: 'ok', mappings: [{ local_module: 'A', host: 'dcs999.example.org', port: 30051, remote_module: 'C', connected: true }] },
  dextra_map_list: { status: 'ok', mappings: [] }, dplus_map_list: { status: 'ok', mappings: [] },
  ysf_map_list: { status: 'ok', mappings: [] },
  svxs_user_list: { status: 'ok', users: [{ callsign: 'N9CALL', source: 'ini' }] },
  svxs_peer_list: { status: 'ok', peers: [{ callsign: 'N9CALL', subscribed_tgs: [4711], node_info: { software: 'SvxLink' }, udp_discovered: true, connected_since: T0 - 3600 * 9 }] },
  mmdvm_user_list: { status: 'ok', users: [{ dmrid: 1234567, callsign: 'N3CALL', source: 'ini' }] },
  mmdvm_peer_list: { status: 'ok', peers: [{ callsign: 'N3CALL', module: 'D', connected_since: T0 - 3600 * 3,
    ts1: n3slots.ts1, ts2: n3slots.ts2, ts2_dynamic: n3slots.ts2_dynamic, ts2_expires: n3slots.ts2_expires, ts2_left: n3slots.ts2_left,
    peer_info: { dmrid: 1234567, rxFreq: 438412500, txFreq: 430812500, location: 'Example town', packageId: '20260101_WPSD', softwareId: 'MMDVM_HS' } }] },
  tc_stats: { status: 'ok', modules: [
    { module: 'A', connected: true, streaming: true, user: 'N1CALL', codec_in: 1, total_packets: 184233, mismatch_count: 0, rt_count: 900, rt_min_ms: 3, rt_avg_ms: 5, rt_max_ms: 11 },
    { module: 'D', connected: true, streaming: false, codec_in: 0, total_packets: 251004, mismatch_count: 0, rt_count: 1200, rt_min_ms: 3, rt_avg_ms: 6, rt_max_ms: 14 },
    { module: 'F', connected: true, streaming: false, codec_in: 0, total_packets: 40210, mismatch_count: 0, rt_count: 0 },
    { module: 'M', connected: true, streaming: false, codec_in: 0, total_packets: 9120, mismatch_count: 0, rt_count: 0 },
    { module: 'Z', connected: true, streaming: false, codec_in: 0, total_packets: 3301, mismatch_count: 0, rt_count: 0 } ] },
  services_status: { status: 'ok', services: [
    { name: 'bulletin', connected: true, allow: ['announce'] }, { name: 'status', connected: false, allow: ['text'] }] },
  access_status: { status: 'ok', enabled: true, backend: 'sqlite', connected: true, rules: 42, last_read: T0, default: 'listen', service: 'gate', service_connected: true, left_out: [] },
  aprs_list: { status: 'ok', numbers: '262999', readable: true, default: { on: true, on_by: 'ini', interval: 300, interval_by: 'ini' }, stations: [
    { dmrid: 1234567, call: 'N0CALL', on: true, on_by: 'default', interval: 600, interval_by: 'station', ssid: 7, ssid_by: 'station', text: 'On the road', text_by: 'admin', admin: true },
    { dmrid: 1234568, call: 'N1CALL', on: false, on_by: 'station', interval: 300, interval_by: 'default', ssid: null, ssid_by: 'default', text: '', text_by: 'default', admin: false }] },
  aprs_set: { status: 'ok', message: 'APRS settings of 1234567 set' },
  service_stop: { status: 'ok', message: 'what service bulletin sends has ended' },
  credentials_status: { status: 'ok', backend: 'ini' },
  log: { status: 'ok', lines: [
    'Nov 11 10:02:11 urfd: New client N3CALL at *.*.97.12 added with protocol MMDVM on module D',
    'Nov 11 10:02:40 urfd: Opening stream on module D for client N3CALL with sid 21233',
    'Nov 11 10:02:52 urfd: Closing stream of module D',
    'Nov 11 10:05:03 urfd: Peer XLX999 keepalive',
    'Nov 11 10:07:31 urfd: New client N5CALL at *.*.20.140 added with protocol M17 on module M',
    'Nov 11 10:11:15 urfd: Opening stream on module A for client N1CALL C with sid 4470',
  ] },
};

function urfdWs(ws) {
  ws.send(initial()); ws.send(snapshot());
  ws.on('message', raw => {
    let m; try { m = JSON.parse(raw); } catch (e) { return; }
    let p = admin[m.cmd] || { status: 'ok' };
    if (m.cmd.startsWith('link_')) {   // the login page: MOCK_LOGIN=1
      const node = (id, protocol, mod, ip, here, proven, until) => ({ id, callsign: 'N0CALL  B', protocol, modules: mod, reflector_module: mod, ip, here, proven, login: proven && protocol === 'MMDVM', until, possible: true, connect_time: now() - 5400 });
      const until = m.cmd === 'link_allow' ? now() + 30 * 86400 : 0;
      p = m.password === 'wrong' ? { status: 'error', message: 'wrong DMR ID or password' }
        : { status: 'ok', ticket: 'mock', callsign: 'N0CALL', days: 30, links: [
          node(1, 'MMDVM', 'C', '*.*.*.7', true, true, 0), node(2, 'DCS', 'S', '*.*.*.7', true, true, 0),
          node(3, 'YSF', 'S', '*.*.*.120', false, !!until, until)] };
    }
    if (m.cmd === 'auth') p = { status: 'ok', token: 'mock-token' };
    if (m.cmd === 'snapshot') { ws.send(snapshot()); p = { status: 'ok' }; }
    ws.send(JSON.stringify({ event_type: 'reply', id: m.id, timestamp: now(), payload: p }));
  });
}

// ---------------------------------------------------------------- tcd
const html = fs.readFileSync(path.join(URFD, 'tcd/monitor.html'), 'utf8')
  .replace('/*URFD_VERSION*/', ver)
  .replace('/*SAIRA_WOFF2*/', fs.readFileSync(path.join(DASH, 'fonts/saira-latin.woff2')).toString('base64'));
let tick = 0;
function tcdStats(view) {
  tick++;
  const w = Math.sin(tick / 3) * 2;
  const mod = (o) => Object.assign({ private: false, codec_in: 'none', last_codec: 'none', stream_id: 0, rms_in: -90, peak_in: -90, rms_out: -90, peak_out: -90,
    agc_gain: 0, agc_gate: false, direct: '', pkts_in: 0, pkts_out: 0, idle: 99999, linked: true, standby: false }, o);
  return JSON.stringify({ version: tcdVer,
    modules: Object.assign({
      A: mod({ codec_in: 'D-Star', last_codec: 'D-Star', stream_id: 4470, rms_in: -22.5 + w, peak_in: -9.8 + w, rms_out: -16.4 + w / 3, peak_out: -5.1, agc_gain: 6.1, pkts_in: 184233, pkts_out: 921165, idle: 0, direct: 'DMR/YSF/NXDN' }),
      D: mod({ last_codec: 'DMR/YSF', pkts_in: 251004, pkts_out: 1255020, idle: 25 }),
      F: mod({ codec_in: 'USRP', last_codec: 'USRP', stream_id: 88, rms_in: -27.9 - w, peak_in: -14.2, rms_out: -16.9, peak_out: -6.3, agc_gain: 11.0, pkts_in: 40210, pkts_out: 201050, idle: 0 }),
      M: mod({ last_codec: 'Codec2 3200', pkts_in: 9120, pkts_out: 45600, idle: 420 }),
      Z: mod({ last_codec: 'D-Star', pkts_in: 3301, pkts_out: 16505, idle: 5200 }),
    }, PRIV ? privChannels('', 8, { 1: ['DMR/YSF', -16.8, 'DMR/YSF'], 3: ['Codec2 3200', -17.4, 'DMR/YSF'] }, w) : {}),
    devices: [
      { serial: 'A1B2C3D4', type: 'DV3003', role: '', buf_depth: 1, errors: 0, decodes: 402113, encodes: 398877, error_frames: 2210, uncorrectable: 4, bad_out: 0, online: true, phase: 0, want_out: false, can_out: true,
        channels: [{ module: 'A' }, { module: '' }, { module: '' }] },
      { serial: 'E5F6A7B8', type: 'DV3000', role: '', buf_depth: 0, errors: 0, decodes: 120554, encodes: 119870, error_frames: 512, uncorrectable: 0, bad_out: 0, online: true, phase: 0, want_out: false, can_out: true,
        channels: [{ module: '' }] } ],
    swvocoders: [
      { codec: 'D-Star, DMR', name: 'mbelib-neo', builtin: false, encodes: 51220, decodes: 52004, transcodes: 38410, error_frames: 301, repeats: 2, mutes: 0, cached_streams: 2, active_module: 'D', active_modules: ['A', 'D'] },
      { codec: 'P25', name: 'op25', builtin: true, encodes: 81122, decodes: 20331, transcodes: 0, error_frames: 0, repeats: 0, mutes: 0, cached_streams: 0, active_module: '', active_modules: [] },
      { codec: 'M17', name: 'codec2', builtin: true, encodes: 90551, decodes: 9120, transcodes: 0, error_frames: 0, repeats: 0, mutes: 0, cached_streams: 0, active_module: 'F', active_modules: ['F'] } ],
    codecs: { dstar: { options: ['dvsi', 'mbelib-neo'], use: 'dvsi' }, dmr: { options: ['dvsi', 'mbelib-neo'], use: 'dvsi' },
      p25: { options: ['op25'], use: 'op25' }, m17: { options: ['codec2'], use: 'codec2' } },
    transcode_available: true, pool_available: true, balance_available: true, lanes: [],
    hw_channels: { dstar: { total: 2, busy: 1 }, dmr: { total: 2, busy: 0 } },
    workers: [{ modules: 'AM', busy: 4.1 + Math.abs(w) / 2, wait_ms: 0.6 }, { modules: 'DZ', busy: 1.2, wait_ms: 0.3 }, { modules: 'F', busy: 3.6, wait_ms: 0.4 }],
    reflector: { connected: true, pkts_rx: 487868, pkts_tx: 2439340 },
    config: { monitor_view: view, agc_enabled: true, agc_target: -16, agc_attack: 50, agc_release: 500, agc_maxgain_down: 24,
      agc_digital_noisegate: -55, agc_digital_maxgain_up: 30, agc_digital_gatefloor: 0, agc_analog_noisegate: -40, agc_analog_maxgain_up: 12,
      agc_analog_gatefloor: 0, agc_analog_noisesuppress: -10, agc_analog_noisefilter: 'speex', gain_dstar_in: 0, gain_dstar_out: 0, gain_dmr_in: 0, gain_dmr_out: 0,
      outgain_dstar: 0, outgain_dmr: 0, outgain_dmr_bitstream: 0, outgain_usrp: -3, outgain_imbe: 0, outgain_m17: 0, same_dmr: true, same_dstar: true, same_p25: true, same_m17: true, same_usrp: true,
      transcode_direct: true, device_pool: 0, device_sticky: 10, device_modules: 'ADFMZ', device_compand: 1, private_devices: privDevices } });
}
let tcdView = 1;

// private channels (tcd 0.x with [Private]): labelled P1.., marked "private", never a stream id
const PRIV = !!process.env.MOCK_PRIVATE;
let privDevices = false;
// prefix 'club/', n channels, the ones in use as { number: [codec, rms_out, codec_out] }
function privChannels(prefix, n, busy, w) {
  const out = {};
  for (let i = 1; i <= n; i++) {
    const b = busy[i];
    out[prefix + 'P' + i] = Object.assign({ private: true, codec_in: 'none', last_codec: 'none', stream_id: 0, rms_in: -90, peak_in: -90, rms_out: -90, peak_out: -90,
      agc_gain: 0, agc_gate: false, direct: '', pkts_in: 0, pkts_out: 0, idle: 99999, linked: true, standby: false, lane: '', codec_out: 'none' },
      b ? { codec_in: b[0], last_codec: b[0], codec_out: b[2], rms_in: -24 + w, peak_in: -12, rms_out: b[1] + w / 3, peak_out: -6, agc_gain: 7.5, pkts_in: 912, pkts_out: 4560, idle: 0 } : {});
  }
  return out;
}

// a tcd for two reflectors (MOCK_MULTI=1): main with 4 modules, club with 5; every module
// is a label (name/Letter), DeviceModules an array of them; two DV3003, the codec plugin,
// fixed channels (the first three modules have a pair each) or balance (MOCK_POOL=2,
// or switched in the page), the lanes with modules of both
const MULTI = !!process.env.MOCK_MULTI;
let multiPool = Number(process.env.MOCK_POOL || 0);
// the second reflector's name in what the page sees and sends
const CLUB = process.env.MOCK_CLUB || 'club';
const toPage = s => s.replace(/\bclub\b/g, CLUB), fromPage = s => s.split(CLUB).join('club');
const multiMods = ['main/A', 'main/D', 'main/F', 'main/M', 'club/A', 'club/B', 'club/C', 'club/D', 'club/S'];
let multiOrder = ['club/A', 'main/A', 'club/D', 'main/D', 'main/F', 'main/M', 'club/B', 'club/C', 'club/S'];
function tcdStatsMulti(view) {
  tick++;
  const w = Math.sin(tick / 3) * 2, bal = multiPool === 2;
  const mod = (o) => Object.assign({ private: false, codec_in: 'none', last_codec: 'none', stream_id: 0, rms_in: -90, peak_in: -90, rms_out: -90, peak_out: -90,
    agc_gain: 0, agc_gate: false, direct: '', pkts_in: 0, pkts_out: 0, idle: 99999, linked: true, standby: false, lane: '' }, o);
  const modules = Object.assign({
    'main/A': mod({ codec_in: 'D-Star', last_codec: 'D-Star', stream_id: 4470, rms_in: -22.5 + w, peak_in: -9.8 + w, rms_out: -16.4 + w / 3, peak_out: -5.1, agc_gain: 6.1, pkts_in: 184233, pkts_out: 921165, idle: 0, direct: 'DMR/YSF/NXDN', lane: bal ? 'dvsi D1+M1' : '' }),
    'main/D': mod({ last_codec: 'DMR/YSF', pkts_in: 251004, pkts_out: 1255020, idle: 25 }),
    'main/F': mod({ codec_in: 'USRP', last_codec: 'USRP', stream_id: 88, rms_in: -27.9 - w, peak_in: -14.2, rms_out: -16.9, peak_out: -6.3, agc_gain: 11.0, pkts_in: 40210, pkts_out: 201050, idle: 0, lane: bal ? 'mbelib-neo' : '' }),
    'main/M': mod({ last_codec: 'Codec2 3200', pkts_in: 9120, pkts_out: 45600, idle: 420 }),
    'club/A': mod({ codec_in: 'DMR/YSF', last_codec: 'DMR/YSF', stream_id: 913, rms_in: -24.1 + w, peak_in: -11.0, rms_out: -16.2, peak_out: -5.8, agc_gain: 7.9, pkts_in: 70112, pkts_out: 350560, idle: 0, direct: 'D-Star', lane: bal ? 'dvsi D2+M2' : '' }),
    'club/B': mod({ last_codec: 'D-Star', pkts_in: 5120, pkts_out: 25600, idle: 1900 }),
    'club/C': mod({ codec_in: 'P25', last_codec: 'P25', stream_id: 311, rms_in: -30.2 - w, peak_in: -16.4, rms_out: -16.6, peak_out: -6.9, agc_gain: 13.2, pkts_in: 22010, pkts_out: 110050, idle: 0, lane: bal ? 'mbelib-neo' : '' }),
    'club/D': mod({ last_codec: 'DMR/YSF', pkts_in: 61800, pkts_out: 309000, idle: 6, lane: bal ? 'dvsi D3+M3' : '' }),
    'club/S': mod({ linked: false, idle: 99999 }),
  }, PRIV ? Object.assign(privChannels('club/', 12, { 2: ['D-Star', -16.1, 'Codec2 3200'], 10: ['DMR/YSF', -17.0, 'DMR/YSF'] }, w), privChannels('main/', 8, {}, w)) : {});
  // fixed: the first three of the order have a pair (D-Star on the first DV3003, DMR on the second)
  const fx = multiOrder.slice(0, 3);
  const onAir = { 'main/A': 0, 'club/A': 1 };
  const ch = (dev) => [0, 1, 2].map(c => {
    const owner = bal ? '' : fx[c];
    const busy = bal ? (dev === 0 ? ['main/A', '', ''] : ['', 'club/A', ''])[c] : (owner in onAir && onAir[owner] === dev ? owner : '');
    return { module: busy, mode: dev, owner };
  });
  const lanes = !bal ? [] : [
    { name: 'dvsi D1+M1', label: 'DV3003/1/1+2/1', detail: 'A1B2C3D4 ch1 + C9D0E1F2 ch1', cells: [[0, 0, 0], [1, 0, 1]], pair: true, out: false, soft: 0, hour: 31, streams: 410, module: 'main/A' },
    { name: 'dvsi D2+M2', label: 'DV3003/1/2+2/2', detail: 'A1B2C3D4 ch2 + C9D0E1F2 ch2', cells: [[0, 1, 0], [1, 1, 1]], pair: true, out: false, soft: 0, hour: 24, streams: 388, module: 'club/A' },
    { name: 'dvsi D3+M3', label: 'DV3003/1/3+2/3', detail: 'A1B2C3D4 ch3 + C9D0E1F2 ch3', cells: [[0, 2, 0], [1, 2, 1]], pair: true, out: false, soft: 0, hour: 17, streams: 290, module: 'club/D' },
    { name: 'mbelib-neo', label: 'mbelib-neo', detail: '', cells: [], pair: false, out: false, soft: 0, hour: 12, streams: 160, module: '' },
  ];
  const dev = (serial, i, dec) => ({ serial, type: 'DV3003', role: i ? 'dmr' : 'dstar', buf_depth: 1, errors: 0, decodes: dec, encodes: dec - 3011, error_frames: 1210 + i * 300, uncorrectable: 2, bad_out: 0,
    online: true, phase: 0, want_out: false, can_out: true, channels: ch(i) });
  return toPage(JSON.stringify({ version: tcdVer, modules,
    devices: [dev('A1B2C3D4', 0, 402113), dev('C9D0E1F2', 1, 377410)],
    swvocoders: [
      { codec: 'D-Star, DMR', name: 'mbelib-neo', builtin: false, encodes: 51220, decodes: 52004, transcodes: 38410, error_frames: 301, repeats: 2, mutes: 0, cached_streams: 8, active_module: bal ? 'club/C' : 'main/F',
        active_modules: ['main/A', 'main/D', 'main/F', 'main/M', 'club/A', 'club/B', 'club/C', 'club/D'] },
      { codec: 'P25', name: 'op25', builtin: true, encodes: 81122, decodes: 20331, transcodes: 0, error_frames: 0, repeats: 0, mutes: 0, cached_streams: 0, active_module: 'club/C', active_modules: ['club/C'] },
      { codec: 'M17', name: 'codec2', builtin: true, encodes: 90551, decodes: 9120, transcodes: 0, error_frames: 0, repeats: 0, mutes: 0, cached_streams: 0, active_module: 'main/M', active_modules: ['main/M'] } ],
    codecs: { dstar: { options: ['dvsi', 'mbelib-neo'], use: 'dvsi' }, dmr: { options: ['dvsi', 'mbelib-neo'], use: 'dvsi' },
      p25: { options: ['op25'], use: 'op25' }, m17: { options: ['codec2'], use: 'codec2' } },
    transcode_available: true, pool_available: true, balance_available: true, lanes,
    hw_channels: { dstar: { total: 3, busy: 1 }, dmr: { total: 3, busy: 1 } },
    workers: [{ modules: 'main/A club/A', busy: 5.3 + Math.abs(w) / 2, wait_ms: 0.7 }, { modules: 'main/D club/B club/S', busy: 0.4, wait_ms: 0.2 },
      { modules: 'main/F club/C', busy: 6.8, wait_ms: 0.5 }, { modules: 'main/M club/D', busy: 1.1, wait_ms: 0.3 }],
    reflectors: [{ name: 'main', address: 'urf123.example.org', linked: 4, modules: 4 }, { name: 'club', address: '192.0.2.10', linked: 4, modules: 5 }],
    reflector: { connected: true, pkts_rx: 557980, pkts_tx: 2789900 },
    config: { monitor_view: view, agc_enabled: true, agc_target: -16, agc_attack: 50, agc_release: 500, agc_maxgain_down: 24,
      agc_digital_noisegate: -55, agc_digital_maxgain_up: 30, agc_digital_gatefloor: 0, agc_analog_noisegate: -40, agc_analog_maxgain_up: 12,
      agc_analog_gatefloor: 0, agc_analog_noisesuppress: -10, agc_analog_noisefilter: 'speex', gain_dstar_in: 0, gain_dstar_out: 0, gain_dmr_in: 0, gain_dmr_out: 0,
      outgain_dstar: 0, outgain_dmr: 0, outgain_dmr_bitstream: 0, outgain_usrp: -3, outgain_imbe: 0, outgain_m17: 0, same_dmr: true, same_dstar: true, same_p25: true, same_m17: true, same_usrp: true,
      transcode_direct: true, device_pool: multiPool, device_sticky: 10, device_modules: multiOrder, device_compand: 1, private_devices: privDevices } }));
}

// ---------------------------------------------------------------- servers
const types = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.woff2': 'font/woff2', '.svg': 'image/svg+xml', '.ico': 'image/x-icon' };
const dash = http.createServer((req, res) => {
  let p = decodeURIComponent(req.url.split('?')[0]);
  if (p === '/') p = '/index.html';
  if (p.startsWith('/xlxapi/')) {
    res.end('<reflectors>' + ['XLX999|DE|Example XLX|1', 'URF998|NL|Example URF|1', 'XLX997|US|Test reflector|0'].map(r => {
      const [n, c, cm, on] = r.split('|');
      return `<reflector><name>${n}</name><country>${c}</country><comment>${cm}</comment><lastcontact>${on === '1' ? now() : now() - 86400}</lastcontact><dashboardurl>https://${n.toLowerCase()}.example.org</dashboardurl></reflector>`;
    }).join('') + '</reflectors>');
    return;
  }
  const f = path.join(DASH, path.normalize(p));
  if (!f.startsWith(DASH) || !fs.existsSync(f)) { res.statusCode = 404; return res.end(); }
  res.setHeader('Content-Type', types[path.extname(f)] || 'application/octet-stream');
  fs.createReadStream(f).pipe(res);
});
new WebSocketServer({ server: dash, path: '/ws' }).on('connection', urfdWs);
dash.listen(8081);

const tcd = http.createServer((req, res) => {
  const p = req.url.split('?')[0];
  if (p === '/api/auth') return res.end('{"required":false,"ok":true}');
  if (p === '/api/view') { let b = ''; req.on('data', d => b += d); req.on('end', () => { tcdView = /compact/.test(b) ? 2 : 1; res.end('{"status":"ok"}'); }); return; }
  // the two-reflector mock keeps the channel mode and the order, so the page can be tried by hand
  if (MULTI && (p === '/api/pool' || p === '/api/devmods')) {
    let b = ''; req.on('data', d => b += d);
    req.on('end', () => {
      let j = {}; try { j = JSON.parse(fromPage(b)); } catch (e) {}
      if (p === '/api/pool' && j.channels) multiPool = ['fixed', 'pool', 'balance'].indexOf(j.channels);
      if (p === '/api/devmods') {
        const m = j.modules;
        if (!Array.isArray(m) || m.some((x, i) => !multiMods.includes(x) || m.indexOf(x) !== i)) {
          res.statusCode = 400; return res.end(JSON.stringify({ status: 'error', message: 'modules: an array of ' + multiMods.join(' ') + ' expected, each once' }));
        }
        multiOrder = m.concat(multiMods.filter(x => !m.includes(x)));
        return res.end(toPage(JSON.stringify({ status: 'ok', modules: multiOrder })));
      }
      res.end('{"status":"ok"}');
    });
    return;
  }
  if (p === '/api/private') { let b = ''; req.on('data', d => b += d); req.on('end', () => { privDevices = /true/.test(b); res.end('{"status":"ok"}'); }); return; }
  if (p.startsWith('/api/')) return res.end('{"status":"ok"}');
  tcdView = 1;   // every page load starts in the card view, the compact shot switches itself
  res.setHeader('Content-Type', 'text/html'); res.end(html);
});
new WebSocketServer({ server: tcd, path: '/ws' }).on('connection', ws => {
  const stats = MULTI ? tcdStatsMulti : tcdStats;
  ws.send(stats(tcdView));
  ws.on('message', () => setTimeout(() => { if (ws.readyState === 1) ws.send(stats(tcdView)); }, 300));
});
tcd.listen(8082);
console.log('mock up: dashboard :8081, tcd :8082, urfd', ver, 'tcd', tcdVer, MULTI ? '(two reflectors)' : '');
