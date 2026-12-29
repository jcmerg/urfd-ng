/*
 *  URF dashboard: the admin page. It logs in over the dashboard's WebSocket
 *  with the [Admin] Password from urfd.ini and sends the admin socket's
 *  commands the same way; the login is a token kept for this browser tab.
 */
(function () {
'use strict';

var URF = window.URF, h = URF.h;
var q = function (id) { return document.getElementById(id); };
var TOKEN_KEY = 'urf-admin-token';
var mounted = false, refreshTimer = null;

// urfd's answer when the login is missing or ran out
function authLost(resp) { return resp.code === 'auth'; }

function getToken() { try { return sessionStorage.getItem(TOKEN_KEY) || ''; } catch (e) { return ''; } }
function setToken(t) { try { if (t) sessionStorage.setItem(TOKEN_KEY, t); else sessionStorage.removeItem(TOKEN_KEY); } catch (e) {} }

// everything shown here may come from outside (hotspot config, node info,
// host names), so it goes into the page escaped
var esc = h;
// a value as a quoted JavaScript argument inside an onclick="..." attribute
function jsArg(v) { return esc(JSON.stringify(String(v === undefined || v === null ? '' : v))); }

// a command for urfd; a login that ran out shows the login again
function adminPost(cmd, args, callback) {
    URF.request(cmd, args).then(function (resp) {
        if (authLost(resp)) { setToken(''); showLogin(); }
        if (callback) callback(resp);
    });
}

// a command of a plugin: {"cmd": "plugin", "name": ..., "command": ..., args}
function pluginPost(name, command, args, callback) {
    var a = Object.assign({}, args || {});
    delete a.cmd; delete a.token; delete a.id; delete a.name; delete a.command;
    a.name = name; a.command = command;
    adminPost('plugin', a, callback);
}

// the plugins of urfd by their protocol name in lower case, from the status
var pluginNames = Object.create(null);
function pluginProtoName(p) { return pluginNames[p]; }

function display(id, on) { var e = q(id); if (e) e.style.display = on ? '' : 'none'; }
function val(id) { var e = q(id); return e ? e.value : ''; }
function setVal(id, v) { var e = q(id); if (e) e.value = v; }
function tbody(id) { var e = q(id); if (e) e.innerHTML = ''; return e; }
function append(e, html) { if (e) e.insertAdjacentHTML('beforeend', html); }

// a select's options, keeping what was chosen
function fillSelect(id, items) {
    var s = q(id); if (!s) return;
    var cur = s.value;
    s.innerHTML = items.map(function (it) { return '<option value="' + esc(it[0]) + '">' + esc(it[1]) + '</option>'; }).join('');
    if (cur && items.some(function (it) { return String(it[0]) === cur; })) s.value = cur;
}

function showLogin() {
    stopRefresh();
    display('admin-content', false);
    display('admin-login', true);
    focusLogin();
}

// the user field first, the password field when a user is already filled in
function focusLogin() { var e = q(val('admin-user') ? 'admin-password' : 'admin-user'); if (e) e.focus(); }

function stopRefresh() { if (refreshTimer) { clearInterval(refreshTimer); refreshTimer = null; } }

function showAdmin() {
    logLines = []; logSeq = 0; logStart = 0; logFilter = '';
    display('admin-login', false);
    display('admin-content', true);
    refreshStatus();
    refreshTGList();
    refreshDcsMapList();
    refreshYsfMapList();
    refreshSvxsUserList();
    refreshMmdvmUserList();
    refreshAccessLists();
    refreshServices();
    refreshAccessRules();
    refreshAprs();
    refreshTCStats();
    refreshCredentials();
    refreshLog();
    // Auto-refresh every 10s
    stopRefresh();
    refreshTimer = setInterval(function () {
        if (document.hidden) return;
        refreshTGList();
        refreshDcsMapList();
        refreshYsfMapList();
        refreshSvxsUserList();
        refreshMmdvmUserList();
        refreshMmdvmPeerList();
        refreshSvxsPeerList();
        refreshPluginSections();
        refreshServices();
        refreshAccessRules();
        refreshAprs();
        refreshTCStats();
        refreshCredentials();
        refreshLog();
    }, 10000);
}

// the login of this tab again, after a reload or a new connection
function resume() {
    var t = getToken();
    if (!t) { showLogin(); return; }
    URF.request('auth', { token: t }).then(function (resp) {
        if (!mounted) return;
        if (resp.status === 'ok') showAdmin();
        else {
            if (authLost(resp)) setToken('');
            showLogin();
            if (resp.message && !authLost(resp)) {
                q('login-error').textContent = resp.message;
                display('login-error', true);
            }
        }
    });
}

function doLogin() {
    var pw = val('admin-password');
    URF.request('auth', { user: val('admin-user').trim(), password: pw }).then(function (resp) {
        if (resp.status === 'ok' && resp.token) {
            setToken(resp.token);
            setVal('admin-password', '');
            display('login-error', false);
            showAdmin();
        } else {
            q('login-error').textContent = resp.message || 'Not accepted. Use [Admin] User and Password from urfd.ini.';
            display('login-error', true);
            setVal('admin-password', '');
            q('admin-password').focus();
        }
    });
}

function doLogout() {
    stopRefresh();
    URF.request('logout').then(function () {
        setToken('');
        showLogin();
    });
}

function refreshTGList() {
    adminPost('tg_list', {}, function (resp) {
        var body = tbody('tg-table-body');
        if (resp.status === 'ok' && resp.mappings) {
            resp.mappings.forEach(function (m) {
                var typeLabel;
                if (m['static'] && m['primary']) typeLabel = 'static';
                else if (m['static'] && !m['primary']) typeLabel = '<span class="muted">static, secondary</span>';
                else if (m['primary']) typeLabel = '<span class="state-dyn">dynamic</span>';
                else typeLabel = '<span class="state-dyn">dynamic, secondary</span>';

                var timeoutStr = m['static'] ? '<span class="muted">none</span>' : formatSeconds(m.remaining);
                var actions = '';
                // an MMDVMClient mapping belongs to one connection: "mmdvmclient2" names it
                var proto = m.protocol;
                if (m.protocol === 'mmdvmclient' && m.client > 1) proto = 'mmdvmclient' + parseInt(m.client, 10);
                if (!m['static']) {
                    actions += '<button class="btn small danger" onclick="URFAdmin.removeTG(' + jsArg(proto) + ',' + parseInt(m.tg, 10) + ')">Remove</button> ';
                }
                if (m.protocol === 'mmdvmclient' && !m['static']) {
                    actions += '<button class="btn small" onclick="URFAdmin.doKerchunk(' + parseInt(m.tg, 10) + ',' + parseInt(m.client || 1, 10) + ')" title="Send kerchunk to the master">Kerchunk</button>';
                }
                var dirStr = m['primary'] ? 'TX/RX' : 'RX';
                append(body,
                    '<tr>' +
                    '<td>' + (m.client_name ? esc(m.client_name) + ' <span class="muted">' + esc(m.network || '') + '</span>'
                        : esc({ mmdvmclient: 'MMDVMClient', svxreflector: 'SvxReflector', svx: 'SVX' }[m.protocol] || pluginProtoName(m.protocol) || m.protocol)) + '</td>' +
                    '<td>' + esc(m.tg) + '</td>' +
                    '<td>' + esc(m.module) + '</td>' +
                    '<td>' + esc(m.ts || '-') + '</td>' +
                    '<td>' + typeLabel + '</td>' +
                    '<td>' + dirStr + '</td>' +
                    '<td class="nw">' + timeoutStr + '</td>' +
                    '<td class="nw">' + actions + '</td>' +
                    '</tr>'
                );
            });
        }
        if (resp.mappings && resp.mappings.length === 0) {
            append(body, '<tr class="empty"><td colspan="8">No TG mappings configured</td></tr>');
        }
    });
}

function addTG() {
    var data = {
        protocol: val('add-protocol'),
        tg: parseInt(val('add-tg'), 10),
        module: val('add-module'),
        ttl: parseInt(val('add-ttl'), 10) || 900
    };
    var ts = parseInt(val('add-ts'), 10);
    if (ts) data.ts = ts;
    adminPost('tg_add', data, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') refreshTGList();
    });
}

function removeTG(protocol, tg) {
    adminPost('tg_remove', { protocol: protocol, tg: tg }, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') refreshTGList();
    });
}

function doKerchunk(tg, client) {
    adminPost('kerchunk', { tg: tg, client: client || 1 }, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') refreshTGList();
    });
}

function doReconnect(protocol, client) {
    var data = { protocol: protocol };
    if (client) data.client = client;
    adminPost('reconnect', data, function (resp) { showAlert(resp); });
}

function refreshDcsMapList() {
    // aggregate all D-Star client mappings (DCS, DExtra, DPlus)
    var allMappings = [], pending = 3;
    function renderAll() {
        if (--pending > 0) return;
        var body = tbody('dcs-map-table-body');
        allMappings.forEach(function (m) {
            var connLabel = m.connected ? '<span class="state-ok">connected</span>' : '<span class="state-bad">disconnected</span>';
            append(body,
                '<tr>' +
                '<td>' + esc(m.proto) + '</td>' +
                '<td>' + esc(m.host) + ':' + esc(m.port) + '</td>' +
                '<td>' + esc(m.remote_module) + '</td>' +
                '<td>' + esc(m.local_module) + '</td>' +
                '<td>' + connLabel + '</td>' +
                '<td><button class="btn small danger" onclick="URFAdmin.removeDstarMap(' + jsArg(m.proto_key) + ',' + jsArg(m.local_module) + ')">Remove</button></td>' +
                '</tr>'
            );
        });
        if (allMappings.length === 0) append(body, '<tr class="empty"><td colspan="6">No D-Star client mappings configured</td></tr>');
    }
    [
        { cmd: 'dcs_map_list', proto: 'DCS', key: 'dcs' },
        { cmd: 'dextra_map_list', proto: 'DExtra', key: 'dextra' },
        { cmd: 'dplus_map_list', proto: 'DPlus', key: 'dplus' }
    ].forEach(function (p) {
        adminPost(p.cmd, {}, function (resp) {
            if (resp.status === 'ok' && resp.mappings) {
                resp.mappings.forEach(function (m) { m.proto = p.proto; m.proto_key = p.key; allMappings.push(m); });
            }
            renderAll();
        });
    });
}

var portDefaults = { dcs: 30051, dextra: 30001, dplus: 20001 };

function addDcsMap() {
    var proto = val('dcs-proto');
    var data = {
        host: val('dcs-host'),
        port: parseInt(val('dcs-port'), 10) || portDefaults[proto] || 30051,
        remote_module: val('dcs-remote-mod'),
        local_module: val('dcs-local-mod')
    };
    adminPost(proto + '_map_add', data, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') refreshDcsMapList();
    });
}

function removeDstarMap(protoKey, localMod) {
    if (['dcs', 'dextra', 'dplus'].indexOf(protoKey) < 0) return;
    adminPost(protoKey + '_map_remove', { local_module: localMod }, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') refreshDcsMapList();
    });
}

function refreshYsfMapList() {
    adminPost('ysf_map_list', {}, function (resp) {
        var body = tbody('ysf-map-table-body');
        if (resp.status === 'ok' && resp.mappings) {
            resp.mappings.forEach(function (m) {
                var connLabel = m.connected ? '<span class="state-ok">connected</span>' : '<span class="state-bad">disconnected</span>';
                append(body,
                    '<tr>' +
                    '<td>' + esc(m.host) + ':' + esc(m.port) + '</td>' +
                    '<td>' + esc(m.local_module) + '</td>' +
                    '<td>' + esc(m.dgid > 0 ? m.dgid : '-') + '</td>' +
                    '<td>' + connLabel + '</td>' +
                    '<td><button class="btn small danger" onclick="URFAdmin.removeYsfMap(' + jsArg(m.local_module) + ')">Remove</button></td>' +
                    '</tr>'
                );
            });
        }
        if (!resp.mappings || resp.mappings.length === 0) append(body, '<tr class="empty"><td colspan="5">No YSF mappings configured</td></tr>');
    });
}

function addYsfMap() {
    var data = {
        host: val('ysf-host'),
        port: parseInt(val('ysf-port'), 10) || 42000,
        local_module: val('ysf-local-mod'),
        dgid: parseInt(val('ysf-dgid'), 10) || 0
    };
    adminPost('ysf_map_add', data, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') refreshYsfMapList();
    });
}

function removeYsfMap(localMod) {
    adminPost('ysf_map_remove', { local_module: localMod }, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') refreshYsfMapList();
    });
}

function refreshSvxsUserList() {
    adminPost('svxs_user_list', {}, function (resp) {
        managedHint('svxs-user-managed', resp.managed_by);
        var body = tbody('svxs-user-table-body');
        if (resp.status === 'ok' && resp.users) {
            resp.users.forEach(function (u) {
                append(body,
                    '<tr>' +
                    '<td>' + esc(u) + dbTag(resp.sources && resp.sources[u]) + '</td>' +
                    '<td><button class="btn small danger" onclick="URFAdmin.removeSvxsUser(' + jsArg(u) + ')">Remove</button></td>' +
                    '</tr>'
                );
            });
        }
        if (!resp.users || resp.users.length === 0) append(body, '<tr class="empty"><td colspan="2">No SVX users configured</td></tr>');
    });
}

function addSvxsUser() {
    adminPost('svxs_user_add', { callsign: val('svxs-callsign'), password: val('svxs-password') }, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') {
            setVal('svxs-callsign', '');
            setVal('svxs-password', '');
        }
        refreshSvxsUserList();	// also a change urfd.ini did not take, which still holds until a restart
    });
}

function removeSvxsUser(callsign) {
    adminPost('svxs_user_remove', { callsign: callsign }, function (resp) {
        showAlert(resp);
        refreshSvxsUserList();
    });
}

// white- and blacklist: the files of [Files] in urfd.ini, changed in place
var shownWhite = null;  // the whitelist as shown, for the questions before a change
function refreshAccessLists() {
    ['white', 'black'].forEach(function (list) {
        adminPost(list + 'list_list', {}, function (resp) {
            var body = tbody(list + 'list-table-body');
            // the questions before a change only for a whitelist that was read (an unreadable one admits nobody)
            if (list === 'white') shownWhite = resp.status === 'ok' && !resp.unreadable ? (resp.entries || []).map(function (e) { return e.callsign; }) : null;
            if (resp.status !== 'ok') {
                var fl = q(list + 'list-file');
                if (fl) fl.textContent = '';
                append(body, '<tr class="empty"><td colspan="3">' + esc(resp.message || 'Not available') + '</td></tr>');
                return;
            }
            (resp.entries || []).forEach(function (e) {
                append(body,
                    '<tr>' +
                    '<td class="cs">' + esc(e.callsign) + '</td>' +
                    '<td>' + (e.note ? esc(e.note) : '<span class="muted">-</span>') + '</td>' +
                    '<td><button class="btn small danger" onclick="URFAdmin.removeAccess(' + jsArg(list) + ', ' + jsArg(e.callsign) + ')">Remove</button></td>' +
                    '</tr>'
                );
            });
            // as the gatekeeper has it, not as the entries suggest (an unreadable whitelist admits nobody)
            var empty = !resp.entries || resp.entries.length === 0;
            if (resp.unreadable) append(body, '<tr class="empty"><td colspan="3">The file cannot be read: ' + (list === 'white' ? 'nobody is admitted' : 'nobody is blocked') + ' until it can</td></tr>');
            else if (empty) append(body, '<tr class="empty"><td colspan="3">' + (list === 'white' ? 'Empty: every callsign may link' : 'Empty: nobody is blocked') + '</td></tr>');
            else if (list === 'white' && resp.admits_all) append(body, '<tr class="empty"><td colspan="3">An entry starting with * lets every callsign link</td></tr>');
            var f = q(list + 'list-file');
            if (f) f.textContent = resp.file || 'not configured';
        });
    });
}

// a whitelist lets everybody in while it is empty or has an entry that starts with *
function admitsAll(cs) { return cs.length === 0 || cs.some(function (c) { return c.charAt(0) === '*'; }); }

function addAccess(list) {
    var cs = val(list + 'list-callsign').trim().toUpperCase();
    // the entry that closes the whitelist: from then on only listed callsigns may link and transmit
    if (list === 'white' && shownWhite && admitsAll(shownWhite) && !admitsAll(shownWhite.concat([cs])) &&
        !window.confirm('The whitelist lets everybody in now. With ' + cs + ' every callsign not listed is refused, also as the sender over a URF or XLX interlink. Add it?')) return;
    adminPost(list + 'list_add', { callsign: cs, note: val(list + 'list-note') }, function (resp) {
        showAlert(resp);
        if (resp.status === 'ok') {
            setVal(list + 'list-callsign', '');
            setVal(list + 'list-note', '');
        }
        refreshAccessLists();
    });
}

function removeAccess(list, callsign) {
    if (list === 'white' && shownWhite) {
        var after = shownWhite.filter(function (c) { return c !== callsign; });
        if (!admitsAll(shownWhite) && admitsAll(after) &&
            !window.confirm('Remove ' + callsign + '? Then every callsign may link and transmit again.')) return;
        if (admitsAll(shownWhite) && !admitsAll(after) &&
            !window.confirm('Remove ' + callsign + '? Then only ' + after.join(', ') + ' may link and transmit.')) return;
    }
    adminPost(list + 'list_remove', { callsign: callsign }, function (resp) {
        showAlert(resp);
        refreshAccessLists();
    });
}

function refreshMmdvmUserList() {
    adminPost('mmdvm_user_list', {}, function (resp) {
        managedHint('mmdvm-user-managed', resp.managed_by);
        var body = tbody('mmdvm-user-table-body');
        if (resp.status === 'ok' && resp.users) {
            resp.users.forEach(function (u) {
                append(body,
                    '<tr>' +
                    '<td>' + esc(u.dmrid) + dbTag(u.source) + '</td>' +
                    '<td>' + esc(u.callsign) + '</td>' +
                    '<td><button class="btn small danger" onclick="URFAdmin.removeMmdvmUser(' + parseInt(u.dmrid, 10) + ')">Remove</button></td>' +
                    '</tr>'
                );
            });
        }
        if (!resp.users || resp.users.length === 0) append(body, '<tr class="empty"><td colspan="3">No MMDVM users configured</td></tr>');
    });
}

function addMmdvmUser() {
    var id = val('mmdvm-user-id').trim();
    var pw = val('mmdvm-user-pw').trim();
    if (!id) return;
    var data = { password: pw };
    if (/^\d+$/.test(id)) data.dmrid = parseInt(id, 10);
    else data.callsign = id;
    adminPost('mmdvm_user_add', data, function (resp) {
        showAlert(resp, 'mmdvm-user-alerts');
        if (resp.status === 'ok') {
            setVal('mmdvm-user-id', '');
            setVal('mmdvm-user-pw', '');
        }
        refreshMmdvmUserList();	// also a change urfd.ini did not take, which still holds until a restart
    });
}

function removeMmdvmUser(dmrid) {
    adminPost('mmdvm_user_remove', { dmrid: dmrid }, function (resp) {
        showAlert(resp, 'mmdvm-user-alerts');
        refreshMmdvmUserList();
    });
}

function refreshMmdvmPeerList() {
    // the modules of each timeslot (several with static talkgroups, urfd 4.41.0)
    // the dynamic module with the minutes until it expires (urfd 4.42.0)
    var peerSlots = function (p) {
        var slot = function (mods, ts, key) {
            var dyn = p[key + '_dynamic'], left = p[key + '_left'];
            return mods.split('').map(function (m) {
                if (m !== dyn || typeof left !== 'number') return m;
                return m + ' (' + Math.ceil(left / 60) + ' min)';
            }).join(' ') + ' ' + ts;
        };
        var out = [];
        if (p.ts1) out.push(slot(p.ts1, 'TS1', 'ts1'));
        if (p.ts2) out.push(slot(p.ts2, 'TS2', 'ts2'));
        if (out.length) return out.join(', ');
        return p.module && p.module !== ' ' ? p.module : '';
    };
    adminPost('mmdvm_peer_list', {}, function (resp) {
        var body = tbody('mmdvm-peers-table-body');
        if (resp.status === 'ok' && resp.peers && resp.peers.length > 0) {
            resp.peers.forEach(function (p) {
                var info = p.peer_info || {};
                var rx = info.rxFreq ? (info.rxFreq / 1e6).toFixed(4) : '';
                var tx = info.txFreq ? (info.txFreq / 1e6).toFixed(4) : '';
                var freq = (rx && tx) ? rx + ' / ' + tx : (rx || tx || '');
                var since = p.connected_since ? new Date(p.connected_since * 1000).toLocaleString() : '';
                append(body,
                    '<tr>' +
                    '<td>' + esc((p.callsign || '').trim()) + '</td>' +
                    '<td>' + esc(info.dmrid || '') + '</td>' +
                    '<td>' + esc(freq) + '</td>' +
                    '<td>' + esc(info.location || '') + '</td>' +
                    '<td>' + esc([info.packageId, info.softwareId].filter(Boolean).join(' / ')) + '</td>' +
                    '<td>' + esc(peerSlots(p)) + '</td>' +
                    '<td>' + esc(since) + '</td>' +
                    '</tr>'
                );
            });
        } else {
            append(body, '<tr class="empty"><td colspan="7">No MMDVM nodes connected</td></tr>');
        }
    });
}

function refreshSvxsPeerList() {
    adminPost('svxs_peer_list', {}, function (resp) {
        var body = tbody('svxs-peers-table-body');
        if (resp.status === 'ok' && resp.peers) {
            resp.peers.forEach(function (p) {
                var tgs = (p.subscribed_tgs && p.subscribed_tgs.length) ? p.subscribed_tgs.join(', ') : '-';
                if (p.monitored_tgs && p.monitored_tgs.length) tgs += ' (monitor ' + p.monitored_tgs.join(', ') + ')';
                var since = p.connected_since ? new Date(p.connected_since * 1000).toLocaleString() : '';
                append(body,
                    '<tr>' +
                    '<td>' + esc((p.callsign || '').trim()) + '</td>' +
                    '<td>' + esc(tgs) + '</td>' +
                    '<td>' + esc((p.node_info && p.node_info.software) ? p.node_info.software : '') + '</td>' +
                    '<td>' + esc(p.udp_discovered ? 'Yes' : 'No') + '</td>' +
                    '<td>' + esc(since) + '</td>' +
                    '</tr>'
                );
            });
        }
        if (!resp.peers || resp.peers.length === 0) append(body, '<tr class="empty"><td colspan="5">No SVX nodes connected</td></tr>');
    });
}

function doToggleBlock(action, a, b) {
    if (!a) a = val('block-proto-a');
    if (!b) b = val('block-proto-b');
    if (!a || !b || a === b) { showAlert({ status: 'error', message: 'Pick two different protocols to block or unblock.' }); return; }
    if (action !== 'block' && action !== 'unblock') return;
    adminPost(action, { a: a, b: b }, function (resp) {
        showAlert(resp);
        refreshStatus();
    });
}

function doBlockReset() {
    adminPost('block_reset', {}, function (resp) {
        showAlert(resp);
        refreshStatus();
    });
}

function doClearUsers() {
    adminPost('clear_users', {}, function (resp) { showAlert(resp); });
}

// the log: urfd keeps its last 2000 lines; after the first call only the new ones are fetched
var LOG_KEEP = 2000;
var logLines = [], logSeq = 0, logStart = 0;

function refreshLog() {
    var args = { lines: LOG_KEEP };
    if (logSeq) args.since = logSeq;
    adminPost('log', args, function (resp) {
        if (resp.status !== 'ok' || !resp.lines) return;
        var fresh = resp.seq - logSeq;    // lines written since the last answer
        if (!logSeq || resp.start !== logStart || fresh > resp.lines.length) {
            // the first answer, urfd started again, or more new lines than it keeps: what it has
            logLines = resp.lines.map(logEntry);
        } else if (fresh > 0) {
            // only the ones not appended yet (two answers to the same since)
            logLines = logLines.concat(resp.lines.slice(-fresh).map(logEntry));
        } else return;
        if (logLines.length > LOG_KEEP) logLines = logLines.slice(-LOG_KEEP);
        logSeq = resp.seq;
        logStart = resp.start;
        renderLog();
    });
}

// the kinds of lines, the first that fits: from the words of urfd's messages (a line whose
// message changes falls back to none)
var LOG_KINDS = [
    { k: 'deny',   label: 'Refused',   re: /(Gatekeeper blocking|[Dd]enied|[Rr]ejected|[Rr]efusing|authentication failed|wrong password|not allowed|invalid callsign|illegal argument)/ },
    { k: 'err',    label: 'Errors',    re: /\b(ERROR|[Ee]rror|[Ff]ailed|[Cc]annot|[Cc]an't|unsuccessful|[Rr]efused)\b/ },
    { k: 'warn',   label: 'Warnings',  re: /\b(WARNING|[Ww]arning|timeout)\b/ },
    { k: 'join',   label: 'Logins',    re: /(New client|added with protocol|: login |logged in|Client: connected to|SvxReflector: TCP connected|interlink from|\blinked to\b|to link on module)/ },
    { k: 'leave',  label: 'Logouts',   re: /(removed with protocol|[Dd]isconnect|\bunlinked\b|logged out|\blogout\b)/ },
    { k: 'stream', label: 'Transmissions', re: /(Opening stream|Closing stream|stream opened|talker (start|stop)\b|: talker [A-Z0-9])/ },
    { k: 'admin',  label: 'Admin',     re: /\bAdmin:/ }
];
var logFilter = '';    // a kind to show alone, '' for all

// a callsign as stations have them: a prefix with a digit, letters after it
var LOG_CALLSIGN = /\b([A-Z0-9]{1,3}[0-9][A-Z]{1,4})\b/g;

function logEntry(l) {
    var m = /^(\d\d:\d\d:\d\d )(.*)$/.exec(l);
    var e = { time: m ? m[1] : '', text: m ? m[2] : l, kind: '' };
    for (var i = 0; i < LOG_KINDS.length; i++)
        if (LOG_KINDS[i].re.test(e.text)) { e.kind = LOG_KINDS[i].k; break; }
    return e;
}

function setLogFilter(kind) {
    logFilter = logFilter === kind ? '' : kind;
    renderLog();
}

// the legend: a kind's color, how many of the lines searched it has, a click shows it alone;
// built once, then only its numbers and state change (a focused chip stays)
function renderLogLegend(counts) {
    var box = q('log-legend');
    if (!box) return;
    if (!box.children.length)
        box.innerHTML = LOG_KINDS.map(function (d) {
            return '<button type="button" class="lg lg-' + d.k + '" data-kind="' + d.k + '" onclick="URFAdmin.setLogFilter(' + jsArg(d.k) + ')">' +
                esc(d.label) + ' <span></span></button>';
        }).join('');
    Array.prototype.forEach.call(box.children, function (b) {
        var k = b.dataset.kind;
        b.classList.toggle('on', logFilter === k);
        b.setAttribute('aria-pressed', logFilter === k);
        b.lastChild.textContent = counts[k] || 0;
    });
}

// the lines of the kind chosen with the search text, colored by kind, the text found marked;
// the view stays at the end while it is there
function renderLog() {
    var pre = q('log-output');
    if (!pre) return;
    var atEnd = pre.scrollHeight - pre.scrollTop - pre.clientHeight < 24;
    var term = val('log-search').trim().toLowerCase();
    var html = [], counts = {};
    logLines.forEach(function (e) {
        if (term && e.text.toLowerCase().indexOf(term) < 0) return;
        if (e.kind) counts[e.kind] = (counts[e.kind] || 0) + 1;
        if (logFilter && e.kind !== logFilter) return;
        // the text found marked: split on it before escaping, so no entity is cut
        var body = '';
        if (term) {
            var low = e.text.toLowerCase(), at = 0, hit;
            while ((hit = low.indexOf(term, at)) >= 0) {
                body += esc(e.text.slice(at, hit)) + '<mark>' + esc(e.text.slice(hit, hit + term.length)) + '</mark>';
                at = hit + term.length;
            }
            body += esc(e.text.slice(at));
        } else body = esc(e.text);
        // callsigns of logins and transmissions bold, not while searching (the text found is marked)
        if (!term && (e.kind === 'join' || e.kind === 'stream')) body = body.replace(LOG_CALLSIGN, '<b>$1</b>');
        html.push('<span' + (e.kind ? ' class="k-' + e.kind + '"' : '') + '><span class="t">' + esc(e.time) + '</span>' + body + '</span>');
    });
    renderLogLegend(counts);
    pre.innerHTML = html.length ? html.join('\n') : '<span class="t">' + (term || logFilter ? 'No line with that' : 'No lines yet') + '</span>';
    if (atEnd) pre.scrollTop = pre.scrollHeight;
}

function refreshStatus() {
    adminPost('status', {}, function (resp) {
        if (resp.status !== 'ok') return;
        q('status-reflector').textContent = resp.reflector || '?';
        var v = URF.state.info && URF.state.info.version;
        q('status-version').textContent = v || resp.version || '?';
        // Populate module dropdowns from available modules
        if (resp.modules) {
            // a string of letters ("ADMSZ"), or a list of them
            var mods = Array.prototype.slice.call(resp.modules).map(function (m) { return [m, m]; });
            fillSelect('add-module', mods);
            fillSelect('dcs-local-mod', mods);
            fillSelect('ysf-local-mod', mods);
        }
        // Show/hide protocol options based on what's active
        var protos = [];
        // one entry per MMDVMClient connection when there are several
        var clis = resp.mmdvm_clients || [];
        if (clis.length > 1) {
            clis.forEach(function (c) { protos.push(['mmdvmclient' + (c.client > 1 ? parseInt(c.client, 10) : ''), c.name + ' (' + c.network + ')']); });
        } else if (resp.mmdvm_active) protos.push(['mmdvmclient', 'MMDVMClient']);
        if (resp.svx_active) protos.push(['svxreflector', 'SvxReflector']);
        if (resp.svxs_active) protos.push(['svx', 'SVX']);
        if (!resp.mmdvm_active && !resp.svx_active && !resp.svxs_active) protos.push(['', 'No TG protocol active']);
        fillSelect('add-protocol', protos);
        syncTimeslot();
        // Reconnect buttons
        var cliBtns = q('mmdvm-reconnect-list');
        cliBtns.innerHTML = '';
        if (clis.length > 1) {
            display('btn-reconnect-mmdvm', false);
            clis.forEach(function (c) {
                append(cliBtns, '<button class="btn" onclick="URFAdmin.doReconnect(\'mmdvmclient\',' + parseInt(c.client, 10) + ')" title="' + esc(c.network) + (c.connected ? '' : ', not connected') + '">Reconnect ' + esc(c.name) + '</button> ');
            });
        } else display('btn-reconnect-mmdvm', !!resp.mmdvm_active);
        display('btn-reconnect-svx', !!resp.svx_active);
        display('btn-reconnect-dcsclient', !!resp.dcsclient_active);
        display('btn-reconnect-dextraclient', !!resp.dextraclient_active);
        display('btn-reconnect-dplusclient', !!resp.dplusclient_active);
        display('dcs-mapping-section', resp.dcsclient_active || resp.dextraclient_active || resp.dplusclient_active);
        display('btn-reconnect-ysfclient', !!resp.ysfclient_active);
        display('ysf-mapping-section', !!resp.ysfclient_active);
        display('svxs-user-section', !!resp.svxs_active);
        display('svxs-peers-section', !!resp.svxs_active);
        if (resp.svxs_active) refreshSvxsPeerList();
        pluginNames = Object.create(null);
        (resp.plugins || []).forEach(function (p) { pluginNames[String(p.name).toLowerCase()] = p.name; });
        renderPluginSections(resp.plugins);
        display('mmdvm-user-section', !!resp.mmdvm_server_active);
        display('mmdvm-peers-section', !!resp.mmdvm_server_active);
        if (resp.mmdvm_server_active) { refreshMmdvmUserList(); refreshMmdvmPeerList(); }

        syncIndex();

        // Block rules — collect bidirectional pairs
        var blockedPairs = {};  // "A|B" (sorted) -> true
        if (resp.blocks && resp.blocks.length > 0) {
            resp.blocks.forEach(function (b) {
                if (b.from === b.to) return;
                blockedPairs[[b.from, b.to].sort().join('|')] = true;
            });
            var html = '';
            Object.keys(blockedPairs).forEach(function (k) {
                var parts = k.split('|');
                html += '<button type="button" class="btn small danger" onclick="URFAdmin.doToggleBlock(\'unblock\',' + jsArg(parts[0]) + ',' + jsArg(parts[1]) + ')" title="Unblock">'
                    + esc(parts[0]) + ' &#8596; ' + esc(parts[1]) + ' &#10005;</button>';
            });
            q('block-rules').innerHTML = html;
        } else {
            q('block-rules').innerHTML = '<span class="muted">No protocol pair is blocked.</span>';
        }

        // Populate protocol dropdowns from active protocols
        if (resp.active_protocols) {
            var list = resp.active_protocols.slice().sort().map(function (p) { return [p, p]; });
            fillSelect('block-proto-a', list);
            fillSelect('block-proto-b', list);
        }
    });
}

function refreshTCStats() {
    adminPost('tc_stats', {}, function (resp) {
        var body = tbody('tc-table-body');
        if (resp.status === 'ok' && resp.modules) {
            var codecNames = { 0: '-', 1: 'D-Star', 2: 'DMR', 3: 'Codec2/1600', 4: 'Codec2/3200', 5: 'P25', 6: 'USRP/PCM', 7: 'SVX/OPUS', 8: 'Service/PCM' };
            resp.modules.forEach(function (m) {
                var connLabel = m.connected ? '<span class="state-ok">connected</span>' : '<span class="state-bad">disconnected</span>';
                var streamLabel = m.streaming ? '<span class="txtag">TX</span> ' + esc(m.user || '?') : '<span class="muted">idle</span>';
                var codec = codecNames[m.codec_in] || '-';
                var rtt = '-';
                var packets = m.total_packets || 0;
                var mismatches = m.mismatch_count || 0;
                if (!m.connected) {
                    codec = '-'; packets = '-'; mismatches = '-';
                } else if (m.rt_count > 0 && m.rt_min_ms >= 0) {
                    rtt = m.rt_min_ms + ' / ' + m.rt_avg_ms + ' / ' + m.rt_max_ms + ' ms';
                }
                append(body,
                    '<tr>' +
                    '<td>' + esc(m.module) + '</td>' +
                    '<td>' + connLabel + '</td>' +
                    '<td>' + streamLabel + '</td>' +
                    '<td>' + esc(codec) + '</td>' +
                    '<td>' + esc(packets) + '</td>' +
                    '<td>' + esc(mismatches) + '</td>' +
                    '<td>' + esc(rtt) + '</td>' +
                    '</tr>'
                );
            });
        }
        if (!resp.modules || resp.modules.length === 0) append(body, '<tr class="empty"><td colspan="7">No transcoded modules</td></tr>');
    });
}

// the sections of urfd's plugins, drawn from the description each plugin gives
// in the status (plugins[].ui, see docs/PLUGINS.md); nothing here knows a plugin
var pluginUi = {};      // section element id -> {plugin, section}
var pluginUiKey = '';   // what is drawn, so it is drawn again only after a change

function pluginSlug(s) { return String(s).toLowerCase().replace(/[^a-z0-9]+/g, '-'); }

function renderPluginSections(plugins) {
    var active = (plugins || []).filter(function (p) { return p.active && Array.isArray(p.ui) && p.ui.length; });
    var key = JSON.stringify(active.map(function (p) { return [p.name, p.ui]; }));
    if (key === pluginUiKey) return;
    pluginUiKey = key;
    pluginUi = {};
    var nav = q('plugin-nav'), box = q('plugin-sections');
    nav.innerHTML = ''; box.innerHTML = '';
    active.forEach(function (p) {
        p.ui.forEach(function (sec) {
            var id = 'plugin-' + pluginSlug(p.name) + '-' + pluginSlug(sec.id || '');
            var title = sec.title || p.name;
            var cols = Array.isArray(sec.columns) ? sec.columns : [];
            var ncol = cols.length + (sec.remove ? 1 : 0);
            pluginUi[id] = { plugin: p.name, section: sec };
            append(nav, '<a href="#' + id + '">' + esc(title) + '</a>');
            var html = '<section class="admin-sec" id="' + id + '">' +
                '<header><h2>' + esc(title) + '</h2>' + (sec.list ? '<button class="btn small quiet" data-plugin-refresh="' + id + '">Refresh</button>' : '') + '</header>';
            if (sec.form && Array.isArray(sec.form.fields)) {
                html += '<form class="form-row" data-plugin-form="' + id + '">';
                sec.form.fields.forEach(function (f) {
                    html += '<label>' + esc(f.label || f.name) +
                        ' <input type="' + (f.type === 'password' ? 'password' : 'text') + '" class="field w-' + (f.width === 'm' ? 'm' : 's') + '" name="' + esc(f.name) + '"' +
                        (f.placeholder ? ' placeholder="' + esc(f.placeholder) + '"' : '') + (f.required ? ' required' : '') + '></label>';
                });
                html += '<button type="submit" class="btn primary">' + esc(sec.form.submit || 'Add') + '</button></form>';
            }
            if (sec.list) {
                html += '<div class="scroll"><table class="t' + (ncol <= 3 ? ' narrow' : '') + '"><thead><tr>' +
                    cols.map(function (c) { return '<th>' + esc(c.label || c.key) + '</th>'; }).join('') + (sec.remove ? '<th></th>' : '') +
                    '</tr></thead><tbody><tr class="empty"><td colspan="' + ncol + '">Loading</td></tr></tbody></table></div>';
            }
            append(box, html + '</section>');
        });
    });
    refreshPluginSections();
    syncIndex();
}

function pluginCell(c, row) {
    var v = row[c.key];
    if (c.format === 'list') v = (Array.isArray(v) && v.length) ? v.join(', ') : '';
    else if (c.format === 'time') v = v ? new Date(v * 1000).toLocaleString() : '';
    else if (c.format === 'bool') v = v ? 'yes' : 'no';
    var html = (v === undefined || v === null || v === '') ? '-' : esc(v);
    if (c.source) html += dbTag(row[c.source]);
    return '<td>' + html + '</td>';
}

function refreshPluginSection(id) {
    var ui = pluginUi[id];
    if (!ui || !ui.section.list) return;
    var sec = ui.section, cols = Array.isArray(sec.columns) ? sec.columns : [];
    pluginPost(ui.plugin, sec.list.command, {}, function (resp) {
        var sect = q(id); if (!sect) return;
        var body = sect.querySelector('tbody');
        body.innerHTML = '';
        var rows = (resp.status === 'ok' && Array.isArray(resp[sec.list.rows])) ? resp[sec.list.rows] : [];
        rows.forEach(function (row) {
            var tr = '<tr>' + cols.map(function (c) { return pluginCell(c, row); }).join('');
            if (sec.remove)
                tr += '<td><button class="btn small danger" data-plugin-remove="' + id + '" data-value="' + esc(row[sec.remove.key]) + '">Remove</button></td>';
            append(body, tr + '</tr>');
        });
        if (!rows.length)
            append(body, '<tr class="empty"><td colspan="' + (cols.length + (sec.remove ? 1 : 0)) + '">' + esc(sec.list.empty || 'Nothing to show') + '</td></tr>');
    });
}

function refreshPluginSections() { Object.keys(pluginUi).forEach(refreshPluginSection); }

function dbTag(source) {
    // users from the credential database get a tag, those from urfd.ini none
    return source === 'db' ? ' <span class="muted">(database)</span>' : '';
}

// the service that has the users who are not in urfd.ini ([Credentials] Backend = api)
function managedHint(id, service) {
    var e = q(id);
    if (e) e.textContent = service ? 'Service ' + service + ' manages the users. Here are only those in urfd.ini, and only they can be changed.' : '';
    display(id, !!service);
}

function connState(on) { return on ? '<span class="state-ok">connected</span>' : '<span class="state-bad">not connected</span>'; }

function refreshCredentials() {
    adminPost('credentials_status', {}, function (resp) {
        var body = tbody('cred-table-body');
        if (resp.status !== 'ok') {
            append(body, '<tr class="empty"><td colspan="2">' + esc(resp.message || 'No answer') + '</td></tr>');
            return;
        }
        if (resp.backend === 'ini') {
            append(body, '<tr class="empty"><td colspan="2">No database: the logins come from urfd.ini only ([Credentials] Backend = ini)</td></tr>');
            display('btn-cred-flush', false);
            return;
        }
        var program = resp.backend === 'api';
        [
            ['Backend', program ? 'service ' + esc(resp.service) : esc(resp.backend)],
            [program ? 'Program' : 'Database', connState(resp.connected)],
            ['Logins in the cache', esc(resp.cached)],
            ['Cache hits / misses', esc(resp.hits) + ' / ' + esc(resp.misses)],
            [program ? 'Lookups without the program' : 'Database errors', esc(resp.errors)]
        ].forEach(function (r) { append(body, '<tr><th scope="row">' + r[0] + '</th><td>' + r[1] + '</td></tr>'); });
        display('btn-cred-flush', true);
    });
}

function doCredentialsFlush() {
    adminPost('credentials_flush', {}, function (resp) {
        showAlert(resp, 'cred-alerts');
        refreshCredentials();
    });
}

// the operator's programs ([Service.<name>]); the section is there with one at least
function refreshServices() {
    adminPost('services_status', {}, function (resp) {
        var list = resp.status === 'ok' ? resp.services : [];
        display('sec-services', list.length > 0);
        syncIndex();
        var body = tbody('services-table-body');
        list.forEach(function (s) {
            var talks = s.connected && s.allow.some(function (a) { return a === 'voice' || a === 'announce'; });
            append(body, '<tr><td>' + esc(s.name) + '</td><td>' +
                connState(s.connected) +
                '</td><td>' + esc(s.allow.join(', ')) + '</td><td class="act">' +
                (talks ? '<button class="btn small danger" data-name="' + esc(s.name) + '" onclick="URFAdmin.doServiceStop(this.dataset.name)">Stop</button>' : '') + '</td></tr>');
        });
    });
}

function doServiceStop(name) {
    adminPost('service_stop', { name: name }, function (resp) { showAlert(resp, 'services-alerts'); });
}

// how the rules of [Access] are read and who decides, never whom they are about; the section is
// there with [Access] only
function refreshAccessRules() {
    adminPost('access_status', {}, function (resp) {
        var there = resp.status === 'ok' && resp.enabled;
        display('sec-rules', there);
        syncIndex();
        if (!there) return;
        var program = resp.backend === 'api', database = !program && resp.backend !== 'ini';
        var rows = [['Backend', program ? 'service' : esc(resp.backend)]];
        if (database) rows.push(['Database', connState(resp.connected)]);
        if (resp.service) rows.push(['Deciding service', esc(resp.service) + ', ' + connState(resp.service_connected)]);
        rows.push(['Rules', esc(resp.rules)],
            ['Last read', resp.last_read ? esc(new Date(resp.last_read * 1000).toLocaleString()) : 'never'],
            ['Without a rule', program ? 'the service decides' : ({ allow: 'listen and talk', listen: 'listen only', deny: 'nothing' })[resp['default']] + ' <span class="muted">(Default = ' + esc(resp['default']) + ')</span>']);
        if (resp.left_out.length) rows.push(['Rows left out', resp.left_out.map(function (l) {
            return '<span class="state-bad">' + (l.rows ? esc(l.rows) + ' &times; ' : '') + esc(l.reason) + '</span>';
        }).join('<br>')]);
        var body = tbody('rules-table-body');
        rows.forEach(function (r) { append(body, '<tr><th scope="row">' + r[0] + '</th><td>' + r[1] + '</td></tr>'); });
    });
}

// the settings of the stations that send their position to a number of [APRS]; the section is
// there with a number at least. No answer has a position or when one came
var APRS_BY = { station: 'by the station', admin: 'here', ini: 'in urfd.ini', 'default': 'default' };

var aprsStations = [];

function refreshAprs() {
    adminPost('aprs_list', {}, function (resp) {
        var there = resp.status === 'ok' && !!resp.numbers;
        display('sec-aprs', there);
        syncIndex();
        if (!there) return;
        q('aprs-default').textContent = 'Default of ' + resp.numbers.split(',').join(', ') + ': ' + (resp['default'].on ? 'on' : 'off') +
            (resp['default'].on_by === 'admin' ? ' (set here)' : '') + ', every ' + resp['default'].interval + ' s' + (resp['default'].interval_by === 'admin' ? ' (set here)' : '') +
            (resp.readable ? '' : '. aprs.dat cannot be read, nobody is sent (see the log).');
        aprsStations = resp.stations;
        var body = tbody('aprs-table-body');
        var cell = function (value, by) { return '<td>' + esc(value) + (by === 'default' ? '' : ' <span class="muted">' + APRS_BY[by] + '</span>') + '</td>'; };
        resp.stations.forEach(function (s) {
            var state = s.on ? 'on' : 'off, ' + APRS_BY[s.on_by];
            // all but an off by the station, which stays
            var there = s.admin || (s.on && s.on_by === 'station') || [s.interval_by, s.ssid_by, s.text_by].indexOf('station') >= 0;
            append(body, '<tr><td>' + esc(s.dmrid) + '</td><td>' + esc(s.call || '-') + '</td>' +
                (s.on ? cell(state, s.on_by) : '<td><span class="state-bad">' + esc(state) + '</span></td>') +
                cell(s.interval + ' s', s.interval_by) + cell(s.ssid === null ? '-' : s.ssid, s.ssid_by) + cell(s.text || '-', s.text_by) + '<td class="act">' +
                '<button class="btn small quiet" data-id="' + esc(s.dmrid) + '" onclick="URFAdmin.editAprs(this.dataset.id)">Edit</button>' +
                (there ? ' <button class="btn small danger" data-id="' + esc(s.dmrid) + '" onclick="URFAdmin.removeAprs(this.dataset.id)">Delete</button>' : '') + '</td></tr>');
        });
        if (!resp.stations.length)
            append(body, '<tr class="empty"><td colspan="7">Every station has the default</td></tr>');
    });
}

// a field left empty is not set: urfd.ini or the default has it
function aprsFields(prefix, names) {
    var f = {};
    names.forEach(function (n) {
        var v = String(val(prefix + n)).trim();
        if (v !== '') f[n] = n === 'on' ? v === 'on' : n === 'text' ? v : Number(v);
    });
    return f;
}

function setAprs() {
    var f = aprsFields('aprs-', ['dmrid', 'on', 'interval', 'ssid', 'text']);
    adminPost('aprs_set', f, function (resp) { showAlert(resp, 'aprs-alerts'); refreshAprs(); });
}

// what somebody set for the station into the form, as Set station replaces all of it
function editAprs(id) {
    var s = aprsStations.filter(function (e) { return String(e.dmrid) === id; })[0];
    if (!s) return;
    var own = function (by, value) { return by === 'station' || by === 'admin' ? value : ''; };
    q('aprs-dmrid').value = s.dmrid;
    q('aprs-on').value = own(s.on_by, s.on ? 'on' : 'off');
    q('aprs-interval').value = own(s.interval_by, s.interval);
    q('aprs-ssid').value = own(s.ssid_by, s.ssid);
    q('aprs-text').value = own(s.text_by, s.text);
    q('aprs-interval').focus();
}

function setAprsDefault() {
    adminPost('aprs_default', aprsFields('aprs-default-', ['on', 'interval']), function (resp) { showAlert(resp, 'aprs-alerts'); refreshAprs(); });
}

function removeAprs(id) {
    adminPost('aprs_unset', { dmrid: Number(id) }, function (resp) { showAlert(resp, 'aprs-alerts'); refreshAprs(); });
}

// the index marks the section in view: the last one whose top has passed a quarter of the window
function markIndex() {
    var links = Array.prototype.filter.call(document.querySelectorAll('.admin-index a[href^="#"]'), function (a) { return a.style.display !== 'none'; });
    var cur = null, line = window.innerHeight / 4;
    links.forEach(function (a) {
        var sec = document.getElementById(a.getAttribute('href').slice(1));
        if (sec && sec.getBoundingClientRect().top <= line) cur = a;
    });
    if (!cur && links.length) cur = links[0];
    links.forEach(function (a) { if (a === cur) a.setAttribute('aria-current', 'true'); else a.removeAttribute('aria-current'); });
}
window.addEventListener('scroll', function () { if (mounted) markIndex(); }, { passive: true });

// the index lists only the sections the running protocols use
function syncIndex() {
    document.querySelectorAll('.admin-index a[href^="#"]').forEach(function (a) {
        var sec = document.getElementById(a.getAttribute('href').slice(1));
        a.style.display = (sec && sec.style.display !== 'none') ? '' : 'none';
    });    markIndex();
}

function showAlert(resp, target) {
    var box = q(target || 'admin-alerts');
    if (!box) return;
    var cls = resp.status === 'ok' ? 'ok' : 'bad';
    box.innerHTML = '<div class="alert ' + cls + '" role="status"><span>' + esc(resp.message || resp.status) + '</span>' +
        '<button type="button" class="close" aria-label="Dismiss" onclick="this.parentNode.remove()">&times;</button></div>';
}

function formatSeconds(s) {
    if (s < 0) return '<span class="muted">none</span>';
    return Math.floor(s / 60) + ':' + String(s % 60).padStart(2, '0');
}

// the timeslot belongs to MMDVMClient talkgroups only
function syncTimeslot() { display('ts-group', String(val('add-protocol')).indexOf('mmdvmclient') === 0); }

var MARKUP = '' +
'<div id="admin-login" style="display:none;">' +
'    <form class="login-card" id="login-form">' +
'        <div><h1>Admin</h1><p class="lede">Sign in with [Admin] User and Password from urfd.ini. The dashboard keeps no copy of them.</p></div>' +
'        <div id="login-error" class="alert bad" role="alert" style="display:none;"></div>' +
'        <label>User <input type="text" class="field" id="admin-user" autocomplete="username" autocapitalize="off" spellcheck="false"></label>' +
'        <label>Password <input type="password" class="field" id="admin-password" autocomplete="current-password" required></label>' +
'        <button type="submit" class="btn primary">Sign in</button>' +
'    </form>' +
'</div>' +
'<div id="admin-content" style="display:none;">' +
'    <div class="tbl-head" style="margin-bottom:1.5rem">' +
'        <div><h1>Admin</h1><p class="lede"><span id="status-reflector">-</span>, urfd <span id="status-version">-</span>. Lists refresh every 10 seconds.</p></div>' +
'        <button class="btn quiet" onclick="URFAdmin.doLogout()">Sign out</button>' +
'    </div>' +
'    <div id="admin-alerts" style="margin-bottom:1rem"></div>' +
'    <div class="admin">' +
'        <nav class="admin-index" aria-label="Admin sections">' +
'            <a href="#sec-tg">Talkgroups</a>' +
'            <a href="#dcs-mapping-section">D-Star links</a>' +
'            <a href="#ysf-mapping-section">YSF links</a>' +
'            <a href="#svxs-user-section">SVX users</a>' +
'            <a href="#svxs-peers-section">SVX nodes</a>' +
'            <span id="plugin-nav" style="display:contents"></span>' +
'            <a href="#mmdvm-user-section">MMDVM users</a>' +
'            <a href="#mmdvm-peers-section">MMDVM nodes</a>' +
'            <a href="#sec-access">Access lists</a>' +
'            <a href="#sec-cred">Credentials</a>' +
'            <a href="#sec-services">Services</a>' +
'            <a href="#sec-rules">Access rules</a>' +
'            <a href="#sec-aprs">APRS</a>' +
'            <a href="#sec-tc">Transcoder</a>' +
'            <a href="#sec-ctl">Protocol controls</a>' +
'            <a href="#sec-maint">Maintenance</a>' +
'            <a href="#sec-log">Log</a>' +
'        </nav>' +
'        <div class="admin-body">' +
'            <section class="admin-sec" id="sec-tg">' +
'                <header><h2>Talkgroups</h2><button class="btn small quiet" onclick="URFAdmin.refreshTGList()">Refresh</button></header>' +
'                <form class="form-row" data-submit="addTG">' +
'                    <label>Protocol <select class="field w-m" id="add-protocol"><option value="mmdvmclient">MMDVMClient</option><option value="svxreflector">SvxReflector</option></select></label>' +
'                    <label>Talkgroup <input type="number" class="field w-s" id="add-tg" placeholder="26207" required></label>' +
'                    <label>Module <select class="field w-xs" id="add-module" required><option value="">-</option></select></label>' +
'                    <label id="ts-group">Timeslot <select class="field w-xs" id="add-ts"><option value="2">TS2</option><option value="1">TS1</option></select></label>' +
'                    <label>Timeout in s <input type="number" class="field w-s" id="add-ttl" value="900"></label>' +
'                    <button type="submit" class="btn primary">Add talkgroup</button>' +
'                </form>' +
'                <div class="scroll"><table class="t"><thead><tr><th>Protocol</th><th>Talkgroup</th><th>Module</th><th>Timeslot</th><th>Type</th><th>Direction</th><th>Ends in</th><th></th></tr></thead>' +
'                    <tbody id="tg-table-body"><tr class="empty"><td colspan="8">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="dcs-mapping-section" style="display:none;">' +
'                <header><h2>D-Star links</h2><button class="btn small quiet" onclick="URFAdmin.refreshDcsMapList()">Refresh</button></header>' +
'                <form class="form-row" data-submit="addDcsMap">' +
'                    <label>Protocol <select class="field w-s" id="dcs-proto"><option value="dcs">DCS</option><option value="dextra">DExtra</option><option value="dplus">DPlus</option></select></label>' +
'                    <label>Host <input type="text" class="field w-l" id="dcs-host" placeholder="dcs001.xreflector.net" required></label>' +
'                    <label>Port <input type="number" class="field w-s" id="dcs-port" value="30051"></label>' +
'                    <label>Remote module <select class="field w-xs" id="dcs-remote-mod"></select></label>' +
'                    <label>Local module <select class="field w-xs" id="dcs-local-mod"><option value="">-</option></select></label>' +
'                    <button type="submit" class="btn primary">Connect</button>' +
'                </form>' +
'                <div class="scroll"><table class="t"><thead><tr><th>Protocol</th><th>Reflector</th><th>Remote module</th><th>Local module</th><th>Status</th><th></th></tr></thead>' +
'                    <tbody id="dcs-map-table-body"><tr class="empty"><td colspan="6">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="ysf-mapping-section" style="display:none;">' +
'                <header><h2>YSF links</h2><button class="btn small quiet" onclick="URFAdmin.refreshYsfMapList()">Refresh</button></header>' +
'                <form class="form-row" data-submit="addYsfMap">' +
'                    <label>Host <input type="text" class="field w-l" id="ysf-host" placeholder="ysf.reflector.net" required></label>' +
'                    <label>Port <input type="number" class="field w-s" id="ysf-port" value="42000"></label>' +
'                    <label>Local module <select class="field w-xs" id="ysf-local-mod"><option value="">-</option></select></label>' +
'                    <label>DG-ID <input type="number" class="field w-xs" id="ysf-dgid" value="0" min="0" max="99"></label>' +
'                    <button type="submit" class="btn primary">Connect</button>' +
'                </form>' +
'                <div class="scroll"><table class="t"><thead><tr><th>Reflector</th><th>Local module</th><th>DG-ID</th><th>Status</th><th></th></tr></thead>' +
'                    <tbody id="ysf-map-table-body"><tr class="empty"><td colspan="5">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="svxs-user-section" style="display:none;">' +
'                <header><h2>SVX users</h2><button class="btn small quiet" onclick="URFAdmin.refreshSvxsUserList()">Refresh</button></header>' +
'                <p class="hint" id="svxs-user-managed" style="display:none;"></p>' +
'                <form class="form-row" data-submit="addSvxsUser">' +
'                    <label>Callsign <input type="text" class="field w-s" id="svxs-callsign" placeholder="N0CALL" required></label>' +
'                    <label>Password <input type="text" class="field w-m" id="svxs-password" required></label>' +
'                    <button type="submit" class="btn primary">Add user</button>' +
'                </form>' +
'                <div class="scroll"><table class="t narrow"><thead><tr><th>Callsign</th><th></th></tr></thead>' +
'                    <tbody id="svxs-user-table-body"><tr class="empty"><td colspan="2">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="svxs-peers-section" style="display:none;">' +
'                <header><h2>SVX nodes</h2><button class="btn small quiet" onclick="URFAdmin.refreshSvxsPeerList()">Refresh</button></header>' +
'                <div class="scroll"><table class="t"><thead><tr><th>Callsign</th><th>Talkgroups</th><th>Software</th><th>UDP</th><th>Connected since</th></tr></thead>' +
'                    <tbody id="svxs-peers-table-body"><tr class="empty"><td colspan="5">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <div id="plugin-sections"></div>' +
'            <section class="admin-sec" id="mmdvm-user-section" style="display:none;">' +
'                <header><h2>MMDVM users</h2><button class="btn small quiet" onclick="URFAdmin.refreshMmdvmUserList()">Refresh</button></header>' +
'                <p class="hint" id="mmdvm-user-managed" style="display:none;"></p>' +
'                <div id="mmdvm-user-alerts"></div>' +
'                <form class="form-row" data-submit="addMmdvmUser">' +
'                    <label>Callsign or DMR ID <input type="text" class="field w-m" id="mmdvm-user-id" placeholder="N0CALL or 2634000" required></label>' +
'                    <label>Password, optional <input type="text" class="field w-m" id="mmdvm-user-pw"></label>' +
'                    <button type="submit" class="btn primary">Add user</button>' +
'                </form>' +
'                <div class="scroll"><table class="t narrow"><thead><tr><th>DMR ID</th><th>Callsign</th><th></th></tr></thead>' +
'                    <tbody id="mmdvm-user-table-body"><tr class="empty"><td colspan="3">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="mmdvm-peers-section" style="display:none;">' +
'                <header><h2>MMDVM nodes</h2><button class="btn small quiet" onclick="URFAdmin.refreshMmdvmPeerList()">Refresh</button></header>' +
'                <div class="scroll"><table class="t"><thead><tr><th>Callsign</th><th>DMR ID</th><th>RX / TX in MHz</th><th>Location</th><th>Modem and software</th><th>Modules</th><th>Connected since</th></tr></thead>' +
'                    <tbody id="mmdvm-peers-table-body"><tr class="empty"><td colspan="7">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-access">' +
'                <header><h2>Access lists</h2><button class="btn small quiet" onclick="URFAdmin.refreshAccessLists()">Refresh</button></header>' +
'                <p class="hint">Callsigns without suffix, * at the end for a prefix.</p>' +
'                <h3>Whitelist <span class="muted" style="font-weight:normal" id="whitelist-file"></span></h3>' +
'                <form class="form-row" data-submit="addWhitelist">' +
'                    <label>Callsign <input type="text" class="field w-m" id="whitelist-callsign" placeholder="N0CALL or DL*" required></label>' +
'                    <label>Note, optional <input type="text" class="field w-l" id="whitelist-note" maxlength="80"></label>' +
'                    <button type="submit" class="btn primary">Add to whitelist</button>' +
'                </form>' +
'                <div class="scroll"><table class="t narrow"><thead><tr><th>Callsign</th><th>Note</th><th></th></tr></thead>' +
'                    <tbody id="whitelist-table-body"><tr class="empty"><td colspan="3">Loading</td></tr></tbody></table></div>' +
'                <h3>Blacklist <span class="muted" style="font-weight:normal" id="blacklist-file"></span></h3>' +
'                <form class="form-row" data-submit="addBlacklist">' +
'                    <label>Callsign <input type="text" class="field w-m" id="blacklist-callsign" placeholder="N0CALL or LX*" required></label>' +
'                    <label>Note, optional <input type="text" class="field w-l" id="blacklist-note" maxlength="80"></label>' +
'                    <button type="submit" class="btn danger">Add to blacklist</button>' +
'                </form>' +
'                <div class="scroll"><table class="t narrow"><thead><tr><th>Callsign</th><th>Note</th><th></th></tr></thead>' +
'                    <tbody id="blacklist-table-body"><tr class="empty"><td colspan="3">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-cred">' +
'                <header><h2>Credential database</h2><button class="btn small quiet" onclick="URFAdmin.refreshCredentials()">Refresh</button></header>' +
'                <div id="cred-alerts"></div>' +
'                <p class="hint">Logins of MMDVM and SVX users (and those of plugins) who are not in urfd.ini. After a change made directly in the database or by the service with the logins, flush the cache so it counts at the next login; changes made on this page count at once.</p>' +
'                <div class="scroll"><table class="t narrow"><tbody id="cred-table-body"><tr class="empty"><td colspan="2">Loading</td></tr></tbody></table></div>' +
'                <div style="margin-top:0.75rem"><button class="btn" id="btn-cred-flush" onclick="URFAdmin.doCredentialsFlush()" style="display:none;">Flush cache</button></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-services" style="display:none;">' +
'                <header><h2>Services</h2><button class="btn small quiet" onclick="URFAdmin.refreshServices()">Refresh</button></header>' +
'                <div id="services-alerts"></div>' +
'                <p class="hint">Your own programs ([Service.&lt;name&gt;] in urfd.ini). Stop ends the announcement and the calls of one, it stays connected.</p>' +
'                <div class="scroll"><table class="t narrow"><thead><tr><th>Name</th><th>Connection</th><th>Allow</th><th></th></tr></thead>' +
'                    <tbody id="services-table-body"></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-rules" style="display:none;">' +
'                <header><h2>Access rules</h2><button class="btn small quiet" onclick="URFAdmin.refreshAccessRules()">Refresh</button></header>' +
'                <p class="hint">Who may listen and talk ([Access] in urfd.ini). While the database cannot be read, the rules read last count; the reason is in the log, as are the numbers of the rows left out.</p>' +
'                <div class="scroll"><table class="t narrow"><tbody id="rules-table-body"></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-aprs" style="display:none;">' +
'                <header><h2>APRS</h2><button class="btn small quiet" onclick="URFAdmin.refreshAprs()">Refresh</button></header>' +
'                <div id="aprs-alerts"></div>' +
'                <p class="hint">DMR radios that send their position to a number of [APRS] go to APRS-IS, where it is public. What is set here replaces what the station set by text, until it sends another one; both count before urfd.ini. A station that switched itself off stays off, also after Edit and Delete.</p>' +
'                <p id="aprs-default"></p>' +
'                <form class="form-row" data-submit="setAprsDefault">' +
'                    <label>Default <select class="field w-s" id="aprs-default-on"><option value="">as urfd.ini</option><option value="on">on</option><option value="off">off</option></select></label>' +
'                    <label>Interval in s <input type="number" class="field w-s" id="aprs-default-interval" min="60" max="3600" placeholder="as urfd.ini"></label>' +
'                    <button type="submit" class="btn">Set default</button>' +
'                </form>' +
'                <form class="form-row" data-submit="setAprs">' +
'                    <label>DMR ID <input type="number" class="field w-s" id="aprs-dmrid" min="1" max="16777215" placeholder="1234567" required></label>' +
'                    <label>Send <select class="field w-s" id="aprs-on"><option value="">default</option><option value="on">on</option><option value="off">off</option></select></label>' +
'                    <label>Interval in s <input type="number" class="field w-s" id="aprs-interval" min="60" max="3600"></label>' +
'                    <label>SSID <input type="number" class="field w-xs" id="aprs-ssid" min="0" max="15"></label>' +
'                    <label>Text <input type="text" class="field w-m" id="aprs-text" maxlength="27"></label>' +
'                    <button type="submit" class="btn primary">Set station</button>' +
'                </form>' +
'                <div class="scroll"><table class="t"><thead><tr><th>DMR ID</th><th>Callsign</th><th>Position</th><th>Interval</th><th>SSID</th><th>Text</th><th></th></tr></thead>' +
'                    <tbody id="aprs-table-body"></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-tc">' +
'                <header><h2>Transcoder</h2><button class="btn small quiet" onclick="URFAdmin.refreshTCStats()">Refresh</button></header>' +
'                <div class="scroll"><table class="t"><thead><tr><th>Module</th><th>Connection</th><th>Stream</th><th>Codec</th><th>Packets</th><th>Mismatches</th><th>Round trip min / avg / max</th></tr></thead>' +
'                    <tbody id="tc-table-body"><tr class="empty"><td colspan="7">Loading</td></tr></tbody></table></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-ctl">' +
'                <header><h2>Protocol controls</h2></header>' +
'                <div class="form-row" style="background:none;border:0;padding:0">' +
'                    <button class="btn" id="btn-reconnect-mmdvm" onclick="URFAdmin.doReconnect(\'mmdvmclient\')">Reconnect MMDVMClient</button>' +
'                    <span id="mmdvm-reconnect-list"></span>' +
'                    <button class="btn" id="btn-reconnect-svx" onclick="URFAdmin.doReconnect(\'svxreflector\')">Reconnect SvxReflector</button>' +
'                    <button class="btn" id="btn-reconnect-dcsclient" onclick="URFAdmin.doReconnect(\'dcsclient\')" style="display:none;">Reconnect DCS client</button>' +
'                    <button class="btn" id="btn-reconnect-dextraclient" onclick="URFAdmin.doReconnect(\'dextraclient\')" style="display:none;">Reconnect DExtra client</button>' +
'                    <button class="btn" id="btn-reconnect-dplusclient" onclick="URFAdmin.doReconnect(\'dplusclient\')" style="display:none;">Reconnect DPlus client</button>' +
'                    <button class="btn" id="btn-reconnect-ysfclient" onclick="URFAdmin.doReconnect(\'ysfclient\')" style="display:none;">Reconnect YSF client</button>' +
'                </div>' +
'                <h3>Blocked protocol pairs</h3>' +
'                <p class="hint">Traffic does not cross between a blocked pair, in either direction.</p>' +
'                <div class="blocks" id="block-rules"></div>' +
'                <div class="form-row">' +
'                    <label>Protocol <select id="block-proto-a" class="field w-m"></select></label>' +
'                    <span aria-hidden="true" style="padding-bottom:0.35rem">&#8596;</span>' +
'                    <label>Protocol <select id="block-proto-b" class="field w-m"></select></label>' +
'                    <button class="btn danger" onclick="URFAdmin.doToggleBlock(\'block\')">Block</button>' +
'                    <button class="btn" onclick="URFAdmin.doToggleBlock(\'unblock\')">Unblock</button>' +
'                    <button class="btn quiet" onclick="URFAdmin.doBlockReset()">Back to urfd.ini</button>' +
'                </div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-maint">' +
'                <header><h2>Maintenance</h2></header>' +
'                <p class="hint">Empties the last heard list for every visitor. It cannot be undone.</p>' +
'                <div><button class="btn danger" onclick="URFAdmin.doClearUsers()">Clear last heard list</button></div>' +
'            </section>' +
'            <section class="admin-sec" id="sec-log">' +
'                <header><h2>Log</h2><input type="search" class="field w-m" id="log-search" placeholder="Search" aria-label="Search the log"><button class="btn small quiet" onclick="URFAdmin.refreshLog()">Refresh</button></header>' +
'                <div class="log-legend" id="log-legend"></div>' +
'                <pre id="log-output" class="log-out"></pre>' +
'            </section>' +
'        </div>' +
'    </div>' +
'</div>';

// what the buttons in the page call
window.URFAdmin = {
    removeTG: removeTG, doKerchunk: doKerchunk, doReconnect: doReconnect, removeDstarMap: removeDstarMap,
    removeYsfMap: removeYsfMap, removeSvxsUser: removeSvxsUser, removeMmdvmUser: removeMmdvmUser,
    doToggleBlock: doToggleBlock, doBlockReset: doBlockReset, doClearUsers: doClearUsers, doLogout: doLogout,
    doServiceStop: doServiceStop, refreshServices: refreshServices, refreshAccessRules: refreshAccessRules, refreshAprs: refreshAprs, editAprs: editAprs, removeAprs: removeAprs, doCredentialsFlush: doCredentialsFlush, refreshTGList: refreshTGList, refreshDcsMapList: refreshDcsMapList,
    refreshYsfMapList: refreshYsfMapList, refreshSvxsUserList: refreshSvxsUserList, refreshSvxsPeerList: refreshSvxsPeerList,
    refreshMmdvmUserList: refreshMmdvmUserList, refreshMmdvmPeerList: refreshMmdvmPeerList, refreshCredentials: refreshCredentials,
    refreshTCStats: refreshTCStats, refreshLog: refreshLog, setLogFilter: setLogFilter, refreshAccessLists: refreshAccessLists, removeAccess: removeAccess
};
var forms = { addTG: addTG, addDcsMap: addDcsMap, addYsfMap: addYsfMap, addSvxsUser: addSvxsUser, addMmdvmUser: addMmdvmUser, setAprs: setAprs, setAprsDefault: setAprsDefault,
    addWhitelist: function () { addAccess('white'); }, addBlacklist: function () { addAccess('black'); } };

URF.pages.admin = {
    refresh: false,
    mount: function (el) {
        mounted = true;
        el.innerHTML = MARKUP;
        // remote module letters A to Z
        var s = q('dcs-remote-mod');
        for (var i = 65; i <= 90; i++) { var o = document.createElement('option'); o.value = o.textContent = String.fromCharCode(i); s.appendChild(o); }
        q('login-form').addEventListener('submit', function (e) { e.preventDefault(); doLogin(); });
        el.addEventListener('submit', function (e) {
            var f = e.target;
            if (f.dataset.submit && forms[f.dataset.submit]) { e.preventDefault(); forms[f.dataset.submit](); return; }
            if (f.dataset.pluginForm) {
                e.preventDefault();
                var id = f.dataset.pluginForm, ui = pluginUi[id];
                if (!ui) return;
                var args = {};
                f.querySelectorAll('input[name]').forEach(function (i) { args[i.name] = i.value; });
                pluginPost(ui.plugin, ui.section.form.command, args, function (resp) {
                    showAlert(resp);
                    if (resp.status === 'ok') { f.reset(); refreshPluginSection(id); }
                });
            }
        });
        el.addEventListener('click', function (e) {
            var r = e.target.closest('[data-plugin-refresh]');
            if (r) { refreshPluginSection(r.dataset.pluginRefresh); return; }
            var d = e.target.closest('[data-plugin-remove]');
            if (d) {
                var id = d.dataset.pluginRemove, ui = pluginUi[id];
                if (!ui) return;
                var args = {};
                args[ui.section.remove.arg || ui.section.remove.key] = d.dataset.value;
                pluginPost(ui.plugin, ui.section.remove.command, args, function (resp) {
                    showAlert(resp);
                    if (resp.status === 'ok') refreshPluginSection(id);
                });
            }
        });
        el.addEventListener('input', function (e) { if (e.target.id === 'log-search') renderLog(); });
        el.addEventListener('change', function (e) {
            if (e.target.id === 'add-protocol') syncTimeslot();
            if (e.target.id === 'dcs-proto') setVal('dcs-port', portDefaults[e.target.value] || 30051);
        });
        pluginUi = {}; pluginUiKey = '';
        if (URF.state.connected) resume();
        else showLogin();
    },
    unmount: function () { mounted = false; stopRefresh(); },
    update: function () {}
};

// a new connection has no login yet: the token logs it in again
URF.onOpen.push(function () { if (mounted) resume(); });
URF.onClose.push(function () { stopRefresh(); });

})();
