// Screenshots of the mock dashboard and tcd monitor (mock.js must run):
// node shoot.js <out dir>
// SHOOT=multi (with MOCK_MULTI=1 node mock.js): the tcd monitor for two reflectors,
// desktop and phone width, light and dark, fixed channels and balance
// SHOOT=private (with MOCK_PRIVATE=1, and MOCK_MULTI=1 for two reflectors): the monitor with
// private channels, desktop and phone width, light and dark, cards and compact, and its settings
const { chromium } = require('playwright-core');
const fs = require('fs'), path = require('path');
const out = process.argv[2] || 'out';
fs.mkdirSync(out, { recursive: true });

(async () => {
  // playwright's own Chromium (npx playwright-core install chromium), else the installed Chrome
  const browser = await chromium.launch().catch(() => chromium.launch({ channel: 'chrome' }));
  async function shot(url, file, opts) {
    opts = opts || {};
    const ctx = await browser.newContext({ viewport: { width: opts.width || 1280, height: opts.height || 800 }, deviceScaleFactor: opts.scale || 1, locale: 'en-US', timezoneId: 'UTC', colorScheme: opts.dark ? 'dark' : 'light' });
    if (opts.init) await ctx.addInitScript(opts.init);
    const page = await ctx.newPage();
    await page.goto(url);
    await page.waitForTimeout(opts.wait || 1500);
    if (opts.before) await opts.before(page);
    // a page wider than the window scrolls sideways: said, the picture would hide it
    const wide = await page.evaluate(() => document.documentElement.scrollWidth - document.documentElement.clientWidth);
    if (wide > 0) console.log('WARNING:', file, 'is', wide, 'px wider than the window');
    if (!opts.element) await page.screenshot({ path: path.join(out, file), fullPage: !!opts.full });
    await ctx.close();
    console.log('wrote', file);
  }
  const D = 'http://localhost:8081/', T = 'http://localhost:8082/';
  if (process.env.SHOOT === 'private') {
    const pre = process.env.MOCK_MULTI ? 'private-multi' : 'private-one';
    const compact = async p => { await p.click('#view-compact'); await p.waitForTimeout(800); };
    const settings = async p => { await p.locator('#btn_save').locator('xpath=ancestor::section[1]').screenshot({ path: path.join(out, pre + '-settings.png') }); };
    await shot(T, pre + '.png', { height: 960, wait: 2000, full: true });
    await shot(T, pre + '-dark.png', { dark: true, height: 960, wait: 2000, full: true });
    await shot(T, pre + '-compact.png', { height: 900, wait: 2000, full: true, before: compact });
    await shot(T, pre + '-compact-dark.png', { dark: true, height: 900, wait: 2000, full: true, before: compact });
    await shot(T, pre + '-mobile.png', { width: 390, height: 844, scale: 2, wait: 2000, full: true });
    await shot(T, pre + '-mobile-dark.png', { width: 390, height: 844, scale: 2, dark: true, wait: 2000, full: true });
    await shot(T, pre + '-mobile-compact.png', { width: 390, height: 844, scale: 2, wait: 2000, full: true, before: compact });
    await shot(T, pre + '-settings.png', { wait: 2000, element: true, before: settings });
    await browser.close();
    return;
  }
  if (process.env.SHOOT === 'login') {
    const fill = pw => async p => { await p.fill('#link-user', '1234567'); await p.fill('#link-password', pw); await p.click('#link-form button'); await p.waitForTimeout(500); };
    const allow = async p => { await fill('secret')(p); await p.click('button[data-cmd=link_allow]'); await p.waitForTimeout(500); };
    for (const dark of [false, true]) {
      const d = dark ? '-dark' : '';
      await shot(D + '?show=login', 'login' + d + '.png', { dark, height: 560 });
      await shot(D + '?show=login', 'login-links' + d + '.png', { dark, height: 560, before: fill('secret') });
    }
    // away and back, then a reload: still signed in; signed out: the form
    const stays = async p => {
      await fill('secret')(p);
      const signedIn = async what => { await p.waitForTimeout(700); console.log(what, await p.locator('#link-out').count() ? 'signed in' : 'NOT signed in'); };
      await p.locator('nav a, nav button').filter({ hasText: 'Modules' }).first().click(); await p.waitForTimeout(300);
      await p.locator('nav a, nav button').filter({ hasText: 'Hotspot login' }).first().click(); await signedIn('back on the page:');
      await p.reload(); await signedIn('after a reload:');
      await p.click('#link-out'); await p.waitForTimeout(300); console.log('signed out:', await p.locator('#link-form').count() ? 'form' : 'NO form');
      await p.reload(); await p.waitForTimeout(700); console.log('reload after that:', await p.locator('#link-form').count() ? 'form' : 'NO form');
    };
    await shot(D + '?show=login', 'login-stays.png', { height: 560, before: stays });
    await shot(D + '?show=repeaters', 'login-needed.png', { height: 720 });
    await shot(D + '?show=repeaters', 'login-needed-dark.png', { dark: true, height: 720 });
    await shot(D + '?show=repeaters', 'login-needed-mobile.png', { width: 390, height: 844, scale: 2 });
    await shot(D + '?show=repeaters', 'login-needed-click.png', { height: 560, before: async p => { await p.locator('#main a, main a').filter({ hasText: 'login needed' }).first().click(); await p.waitForTimeout(500); console.log('login needed leads to:', p.url()); } });
    await shot(D + '?show=login', 'login-wrong.png', { height: 560, before: fill('wrong') });
    await shot(D + '?show=login', 'login-allowed.png', { height: 560, before: allow });
    await shot(D + '?show=login', 'login-mobile.png', { width: 390, height: 844, scale: 2, before: fill('secret') });
    await browser.close();
    return;
  }
  if (process.env.SHOOT === 'multi') {
    const pool = v => async p => { await p.selectOption('#device_pool', v); await p.waitForTimeout(1200); };
    const settings = (file, o) => shot(T, file, Object.assign({ wait: 2000, element: true, before: async p => {
      if (o && o.pool) await pool(o.pool)(p);
      await p.locator('#btn_save').locator('xpath=ancestor::section[1]').screenshot({ path: path.join(out, file) });
    } }, o));
    await shot(T, 'multi-monitor.png', { height: 960, wait: 2000, full: true });
    await shot(T, 'multi-monitor-dark.png', { dark: true, height: 960, wait: 2000, full: true });
    await shot(T, 'multi-compact.png', { height: 900, wait: 2000, full: true, before: async p => { await p.click('#view-compact'); await p.waitForTimeout(800); } });
    await shot(T, 'multi-compact-dark.png', { dark: true, height: 900, wait: 2000, full: true, before: async p => { await p.click('#view-compact'); await p.waitForTimeout(800); } });
    await settings('multi-settings.png');
    await settings('multi-settings-dark.png', { dark: true });
    await shot(T, 'multi-balance.png', { height: 960, wait: 2000, full: true, before: pool('2') });
    await shot(T, 'multi-balance-dark.png', { dark: true, height: 960, wait: 2000, full: true, before: pool('2') });
    await shot(T, 'multi-mobile-balance.png', { width: 390, height: 844, scale: 2, wait: 2000, full: true, before: pool('2') });
    await shot(T, 'multi-mobile-balance-dark.png', { width: 390, height: 844, scale: 2, dark: true, wait: 2000, full: true, before: pool('2') });
    await shot(T, 'multi-mobile.png', { width: 390, height: 844, scale: 2, wait: 2000, full: true, before: pool('0') });
    await shot(T, 'multi-mobile-dark.png', { width: 390, height: 844, scale: 2, dark: true, wait: 2000, full: true, before: pool('0') });
    await shot(T, 'multi-mobile-compact.png', { width: 390, height: 844, scale: 2, wait: 2000, full: true, before: async p => { await p.click('#view-compact'); await p.waitForTimeout(800); } });
    await browser.close();
    return;
  }
  await shot(D, 'dashboard-last-heard.png', { height: 720 });
  await shot(D, 'dashboard-last-heard-dark.png', { dark: true, height: 720 });
  await shot(D + '?show=modules', 'dashboard-modules.png', { height: 820 });
  await shot(D + '?show=admin', 'dashboard-admin.png', { init: () => sessionStorage.setItem('urf-admin-token', 'mock-token'), wait: 2500 });
  await shot(D + '?show=admin', 'dashboard-admin-services.png', { init: () => sessionStorage.setItem('urf-admin-token', 'mock-token'), height: 4000, wait: 2500, element: true, before: async p => {
    const first = await p.locator('#sec-services').boundingBox(), last = await p.locator('#sec-aprs').boundingBox();
    await p.screenshot({ path: path.join(out, 'dashboard-admin-services.png'), fullPage: true, clip: { x: first.x - 16, y: first.y - 16, width: first.width + 32, height: last.y + last.height - first.y + 32 } });
  } });
  await shot(D, 'dashboard-mobile.png', { width: 390, height: 844, scale: 2 });
  // with the card of the first private call, open after a click on its key
  const card = async p => { if (await p.locator('#privs .key').count()) { await p.locator('#privs .key').first().click(); await p.waitForTimeout(800); } };
  await shot(T, 'tcd-monitor.png', { height: 1300, wait: 2000, before: card });
  await shot(T, 'tcd-monitor-dark.png', { dark: true, height: 1300, wait: 2000, before: card });
  await shot(T, 'tcd-monitor-vocoders.png', { wait: 2000, element: true, before: async p => {
    const sec = p.locator('#devices').locator('xpath=ancestor::section[1]');
    await sec.screenshot({ path: path.join(out, 'tcd-monitor-vocoders.png') });
  } });
  await shot(T, 'tcd-monitor-settings.png', { wait: 2000, element: true, before: async p => {
    const sec = p.locator('#btn_save').locator('xpath=ancestor::section[1]');
    await sec.screenshot({ path: path.join(out, 'tcd-monitor-settings.png') });
  } });
  await shot(T, 'tcd-monitor-compact.png', { height: 900, wait: 2000, before: async p => { await p.click('#view-compact'); await p.waitForTimeout(800); } });
  await browser.close();
})();
