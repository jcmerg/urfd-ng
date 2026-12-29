/*
 *  URF dashboard: the login page, there when a rule of [Access] asks for a login. D-Star, YSF, NXDN, P25 and M17 send no
 *  password: who logs in here with the DMR ID and password of the MMDVM server says which of
 *  the links of its callsign are its own, and those count as logged in where a rule says listen=login or talk=login.
 */
(function () {
'use strict';

var URF = window.URF, h = URF.h;
var q = function (id) { return document.getElementById(id); };
// the ticket of a login, as long as the tab is open
var KEY = 'urf-link-ticket';
function keep(t) { try { if (t) sessionStorage.setItem(KEY, t); else sessionStorage.removeItem(KEY); } catch (e) { /* only for this page then */ } }
function kept() { try { return sessionStorage.getItem(KEY) || ''; } catch (e) { return ''; } }
var ticket = kept(), callsign = '', days = 0, links = [], message = null;

// a password never over plain HTTP, but to this machine
function isSafe() { return location.protocol === 'https:' || ['localhost', '127.0.0.1', '[::1]'].indexOf(location.hostname) >= 0; }

function date(t) { return new Date(t * 1000).toLocaleDateString(); }

function row(l) {
    var state, button = '';
    if (l.until) {
        state = 'Allowed until ' + h(date(l.until));
        button = '<button class="btn small" type="button" data-link="' + (l.id | 0) + '" data-cmd="link_end">Take back</button>';
    } else if (l.login) state = 'Logged in with a password';
    else if (l.proven) state = 'Allowed, another device of yours is logged in';
    else if (!l.possible) state = '<span class="muted">Not possible for this link</span>';
    else {
        state = 'Not allowed yet';
        button = '<button class="btn small primary" type="button" data-link="' + (l.id | 0) + '" data-cmd="link_allow">This is mine</button>';
    }
    return '<tr><td>' + h(l.protocol) + '</td><td class="nw">' + URF.nodeModules(l) + '</td>'
        + '<td>' + h(l.ip || '') + (l.here ? ' <span class="muted">your connection</span>' : '') + '</td>'
        + '<td class="opt">' + URF.formatSpan(URF.now() - (l.connect_time | 0)) + '</td><td>' + state + (button ? ' ' + button : '') + '</td></tr>';
}

// what a redraw depends on; signed in also the connection: after a new one the links may be
// others and urfd a new one
var shown = '';
function current() {
    return String(!!URF.state.info) + String(!!((URF.state.info || {}).dashboard || {}).login_page) + (ticket ? URF.state.connected : '');
}

function draw() {
    var el = q('login-body');
    if (!el) return;
    shown = current();
    var alert = message ? '<div class="alert ' + (message.ok ? 'ok' : 'bad') + '" role="status">' + h(message.text) + '</div>' : '';
    if (!URF.state.info) { el.innerHTML = '<p class="muted">Connecting to the reflector</p>'; return; }
    if (!(URF.state.info.dashboard || {}).login_page) { el.innerHTML = '<p>This reflector has no login page.</p>'; return; }
    if (!isSafe()) { el.innerHTML = '<div class="alert bad" role="alert">Open this page with https:// to log in. Without it your password could be read on the way.</div>'; return; }
    if (!ticket) {
        el.innerHTML = '<form class="login-card" id="link-form"><div><h1>Hotspot login</h1>'
            + '<p class="lede">For D-Star with G3 terminals, YSF, NXDN, P25 and M17, which send no password. Use the DMR ID and password of your hotspot on this reflector.</p></div>' + alert
            + '<label>DMR ID <input type="text" class="field" id="link-user" inputmode="numeric" autocomplete="username" required></label>'
            + '<label>Password <input type="password" class="field" id="link-password" autocomplete="current-password" required></label>'
            + '<button type="submit" class="btn primary">Sign in</button></form>';
        q('link-form').addEventListener('submit', function (e) { e.preventDefault(); login(q('link-user').value.trim(), q('link-password').value, 3); });
        return;
    }
    el.innerHTML = '<div class="page"><div class="tbl-head"><div><h1>Links of ' + h(callsign) + '</h1>'
        + '<p class="lede">Allow only links you know. It holds for ' + (days | 0) + ' days, or until the internet address of the link changes.</p></div>'
        + '<button class="btn quiet" type="button" id="link-out">Sign out</button></div>' + alert
        + '<div class="scroll"><table class="t"><thead><tr><th>Mode</th><th>Module</th><th>Address</th><th class="opt">Linked for</th><th>Login</th></tr></thead><tbody>'
        + (links.map(row).join('') || '<tr class="empty"><td colspan="5">No link of ' + h(callsign) + ' right now. Connect your hotspot, then reload the page.</td></tr>')
        + '</tbody></table></div></div>';
    q('link-out').addEventListener('click', function () { URF.request('link_logout', { ticket: ticket }); forget(); draw(); });
    el.querySelectorAll('button[data-cmd]').forEach(function (b) {
        b.addEventListener('click', function () { b.disabled = true; change(b.dataset.cmd, Number(b.dataset.link)); });
    });
}

function forget() { ticket = ''; callsign = ''; links = []; message = null; keep(''); }

// signed in already: the links there are now
function list() {
    URF.request('link_list', { ticket: ticket }).then(function (r) {
        if (r.code === 'auth') { forget(); message = { ok: false, text: 'Your login is over, sign in again' }; }
        else if (r.status === 'ok') { callsign = r.callsign; days = r.days; links = r.links || []; }
        else message = { ok: false, text: r.message || 'That did not work' };
        draw();
    });
}

function login(user, password, tries) {
    URF.request('link_login', { user: user, password: password }).then(function (r) {
        // a program that has the logins is only asked by the first try
        if (r.code === 'retry' && tries > 1) { setTimeout(function () { login(user, password, tries - 1); }, 1000); return; }
        message = null;
        if (r.status === 'ok') { ticket = r.ticket; keep(ticket); callsign = r.callsign; days = r.days; links = r.links || []; }
        else message = { ok: false, text: r.message || 'Not accepted' };
        draw();
    });
}

function change(cmd, link) {
    URF.request(cmd, { ticket: ticket, link: link }).then(function (r) {
        if (r.code === 'auth') forget();
        message = r.status === 'ok' ? { ok: true, text: cmd === 'link_allow' ? 'This link counts as logged in now.' : 'Taken back.' } : { ok: false, text: r.message || 'That did not work' };
        if (r.status === 'ok') links = r.links || [];
        draw();
    });
}

URF.pages.login = {
    mount: function (el) { shown = ''; el.innerHTML = '<div id="login-body"></div>'; },
    unmount: function () { message = null; },
    // only when something changed: not while somebody types
    update: function () {
        if (current() === shown) return;
        shown = current();
        if (ticket && URF.state.connected && URF.state.info && (URF.state.info.dashboard || {}).login_page && isSafe()) list();
        else draw();
    }
};
})();
