#!/usr/bin/env node
/*
 * Drives CANary's pages in a real browser against two simulators and checks what a tap can break:
 * every Settings page at phone and desktop sizes, settings that save on their own, the (i) details,
 * downloads in a browser and inside the Glovebox app (in parts, through a stand-in for the app's
 * bridge), the update flow, "Test this car for a profile", and the tools for profile makers.
 *
 *   build-host/canary-sim --scenario worn --days 1 --parked 1 --port 8097 --state /tmp/simA &
 *   build-host/canary-sim --scenario worn --koeo 1 --speed 4 --port 8098 --state /tmp/simK &
 *   node tools/ui-check.js --parked http://127.0.0.1:8097 --koeo http://127.0.0.1:8098 [--screens DIR]
 *
 * Needs Playwright (npm i playwright-core) and a Chrome; --chrome PATH picks one (default: Playwright's
 * own, else /usr/bin/google-chrome). With --screens it also saves screenshots of the new pages there;
 * with --readme docs/screenshots it retakes the README's Settings pictures.
 */
'use strict';
const fs = require('fs');
const path = require('path');

let pw;
try { pw = require('playwright'); } catch (e) { pw = require('playwright-core'); }

const arg = (k, d) => { const i = process.argv.indexOf(k); return i > 0 ? process.argv[i + 1] : d; };
const PARKED = arg('--parked', 'http://127.0.0.1:8097');
const KOEO = arg('--koeo', 'http://127.0.0.1:8098');
const SCREENS = arg('--screens', '');
const README = arg('--readme', '');
const CHROME = arg('--chrome', fs.existsSync('/usr/bin/google-chrome') ? '/usr/bin/google-chrome' : undefined);
const SIZES = { phone: { width: 390, height: 844 }, desktop: { width: 1280, height: 900 } };
const PAGES = ['wifi', 'glovebox', 'phone', 'vehicle', 'power', 'storage', 'security', 'update', 'support', 'test', 'tools', 'activity', 'about'];

let failed = 0, passed = 0;
function check(ok, what) {
  if (ok) passed++;
  else { failed++; console.log(`FAIL ${what}`); }
}

/* What the Glovebox app puts into the page; saves and links are recorded for the checks. */
function appBridge() {
  window.CANARY_APP = true;
  window.CANARY_APP_FEATURES = ['save', 'open'];
  window.__saved = [];
  window.__opened = [];
  window.CanaryBridge = {
    call(kind, args) {
      const a = JSON.parse(args);
      if (kind === 'save') { window.__saved.push(a); return JSON.stringify({ ok: true, where: 'Downloads' }); }
      if (kind === 'open') { window.__opened.push(a.url); return JSON.stringify({ ok: true }); }
      return JSON.stringify({ ok: false, error: 'not here' });
    },
  };
}

async function newPage(browser, size, app, scale) {
  const ctx = await browser.newContext({ viewport: SIZES[size], deviceScaleFactor: scale || (size === 'phone' ? 2 : 1), acceptDownloads: true, colorScheme: 'light' });
  if (app) await ctx.addInitScript(appBridge);
  const page = await ctx.newPage();
  page.errors = [];
  page.on('pageerror', e => page.errors.push(String(e)));
  page.on('console', m => { if (m.type() === 'error' && !/Failed to load resource/.test(m.text())) page.errors.push(m.text()); });
  return page;
}

async function open(page, base, hash) {
  await page.goto(`${base}/#${hash}`);
  await page.waitForSelector('.page-title');
  await page.waitForFunction(() => !document.querySelector('#dvLoading'), null, { timeout: 15000 });
  await page.waitForTimeout(700);
}

/* Nothing sticks out sideways, and no "undefined" or "NaN" reaches the screen. */
async function looksRight(page, what) {
  const r = await page.evaluate(() => ({
    wide: document.documentElement.scrollWidth - window.innerWidth,
    text: document.querySelector('#view').innerText,
  }));
  check(r.wide <= 1, `${what}: page is ${r.wide}px wider than the screen`);
  check(!/\bundefined\b|\bNaN\b|\[object Object\]|\bnull\b/.test(r.text), `${what}: odd text on the page: ${(/.{0,40}(undefined|NaN|\[object Object\]|\bnull\b).{0,40}/.exec(r.text) || [''])[0]}`);
  check(page.errors.length === 0, `${what}: script errors: ${page.errors.join(' | ')}`);
  page.errors.length = 0;
}

async function shot(page, name, full) {
  if (!SCREENS) return;
  await page.screenshot({ path: path.join(SCREENS, name), fullPage: !!full });
}

/* The VIN's serial part, network names and addresses must not be in what people send. */
function clean(text, what) {
  check(!/3VV2B7AX5JM012345/.test(text), `${what}: holds the full VIN`);
  check(!/HomeNet/.test(text), `${what}: holds the Wi-Fi name`);
  check(!/10\.0\.10\.50/.test(text), `${what}: holds the IP address`);
}

async function downloadInBrowser(page, sel, what) {
  const [dl] = await Promise.all([page.waitForEvent('download', { timeout: 60000 }), page.click(sel)]);
  const file = await dl.path();
  const text = fs.readFileSync(file, 'utf8');
  check(text.length > 50, `${what}: empty download`);
  return { name: dl.suggestedFilename(), text };
}

async function run() {
  if (SCREENS) fs.mkdirSync(SCREENS, { recursive: true });
  const browser = await pw.chromium.launch({ executablePath: CHROME, args: ['--no-sandbox'] });

  /* the README's pictures, at 2x, before anything changes the simulators */
  if (README) {
    let page = await newPage(browser, 'desktop', false, 2);
    await open(page, PARKED, '/device');
    await page.screenshot({ path: path.join(README, 'device-settings.png') });
    await page.context().close();
    page = await newPage(browser, 'phone', false, 2);
    await open(page, PARKED, '/device');
    await page.screenshot({ path: path.join(README, 'mobile-settings.png') });
    await open(page, PARKED, '/device/update');
    await page.waitForSelector('#upBody .set-card', { timeout: 15000 });
    await page.waitForTimeout(1500);
    await page.screenshot({ path: path.join(README, 'mobile-update.png') });
    await open(page, KOEO, '/device/test');
    await page.waitForSelector('#tsBody .set-card', { timeout: 15000 });
    await page.screenshot({ path: path.join(README, 'mobile-test-car.png') });
    await page.context().close();
  }

  /* every page, both sizes */
  for (const size of Object.keys(SIZES)) {
    const page = await newPage(browser, size, false);
    await open(page, PARKED, '/device');
    const rows = await page.$$eval('#setHome .nav-row', r => r.length);
    check(rows >= 12, `${size}: Settings has ${rows} rows`);
    await looksRight(page, `${size} settings`);
    await shot(page, `${size}-settings.png`, size === 'phone');
    for (const p of PAGES) {
      await open(page, PARKED, `/device/${p}`);
      if (p === 'update') await page.waitForSelector('#upBody .set-card', { timeout: 15000 });
      if (p === 'support') await page.waitForFunction(() => !/Loading/.test(document.querySelector('#supDrives').innerText), null, { timeout: 15000 });
      await looksRight(page, `${size} ${p}`);
      check(await page.$('.back') !== null, `${size} ${p}: no way back`);
    }
    await page.context().close();
  }

  /* settings save the moment they change */
  {
    const page = await newPage(browser, 'phone', false);
    await open(page, PARKED, '/device/power');
    const was = await page.$eval('input[data-set=sleep_enabled]', el => el.checked);
    await page.click('label.set-row.toggle');
    await page.waitForSelector('.toast:not([hidden])', { timeout: 5000 }).catch(() => {});
    let cfg = await (await page.request.get(`${PARKED}/api/config`)).json();
    check(cfg.config.power.sleep_enabled === !was, 'switching sleep off saved nothing');
    await page.click('label.set-row.toggle');
    await page.waitForTimeout(800);
    cfg = await (await page.request.get(`${PARKED}/api/config`)).json();
    check(cfg.config.power.sleep_enabled === was, 'switching sleep back on saved nothing');
    await page.fill('input[data-set=sleep_delay_min]', '7');
    await page.press('input[data-set=sleep_delay_min]', 'Tab');
    await page.waitForTimeout(800);
    cfg = await (await page.request.get(`${PARKED}/api/config`)).json();
    check(cfg.config.power.sleep_delay_s === 420, `typed 7 minutes, saved ${cfg.config.power.sleep_delay_s} s`);
    await page.fill('input[data-set=sleep_delay_min]', '5');
    await page.press('input[data-set=sleep_delay_min]', 'Tab');
    await page.waitForTimeout(800);

    /* the units row is a plain choice on the home page */
    await open(page, PARKED, '/device');
    await page.selectOption('select[data-set=units]', '0');
    await page.waitForTimeout(800);
    cfg = await (await page.request.get(`${PARKED}/api/config`)).json();
    check(cfg.config.units_imperial === false, 'choosing kilometres saved nothing');
    check(/Kilometres/.test(await page.innerText('#setHome')), 'the units row did not change');
    await page.selectOption('select[data-set=units]', '1');
    await page.waitForTimeout(800);

    /* debug mode: off to begin with, switched on for a week, its record downloads, and off again */
    await open(page, PARKED, '/device/support');
    const debug = 'input[data-set=debug]';
    check(await page.$eval(debug, el => !el.checked), 'debug mode is on without anyone switching it on');
    await page.$eval(debug, el => el.closest('label').click());
    await page.waitForTimeout(1200);
    cfg = await (await page.request.get(`${PARKED}/api/config`)).json();
    if (cfg.config.debug) { /* 0.8 and later */
      const days = (cfg.config.debug.until - Date.now() / 1000) / 86400;
      check(cfg.config.debug.on && days > 6.9 && days < 7.1, `debug mode saved ${JSON.stringify(cfg.config.debug)}`);
      check(/Switches itself off/.test(await page.innerText('.toggle:has(input[data-set=debug])')), 'debug mode does not say when it ends');
      await open(page, PARKED, '/device');
      check(/Debug mode is on/.test(await page.innerText('#setHome')), 'Settings does not say that debug mode is on');
      await open(page, PARKED, '/device/support');
      const rec = await (await page.request.get(`${PARKED}/api/support/trace`)).text();
      check(/canary-trace|\+\d+ \w+ /.test(rec), 'debug mode recorded nothing');
      await page.$eval(debug, el => el.closest('label').click());
      await page.waitForTimeout(1200);
      cfg = await (await page.request.get(`${PARKED}/api/config`)).json();
      check(!cfg.config.debug.on && !cfg.config.debug.until, 'debug mode did not switch off');
    }

    /* (i) opens and closes its details */
    await open(page, PARKED, '/device/support');
    const btn = await page.$('[data-tech=bundle]');
    await btn.click();
    check(await page.$eval('#tech-bundle', el => !el.hidden), 'the (i) did not open its details');
    await btn.click();
    check(await page.$eval('#tech-bundle', el => el.hidden), 'the (i) did not close its details');
    await looksRight(page, 'after changing settings');
    await page.context().close();
  }

  /* downloads in a browser */
  {
    const page = await newPage(browser, 'desktop', false);
    await open(page, PARKED, '/device/support');
    await page.waitForFunction(() => !/Loading/.test(document.querySelector('#supDrives').innerText), null, { timeout: 15000 });
    /* CANary names the file itself, and knows no time zone: the date is UTC's */
    const ymd = new Date().toISOString().slice(0, 10).replace(/-/g, '');
    for (const [dl, name, kind] of [['/api/support/bundle', `canary-support-${ymd}.json`, 'json'], ['/api/support/debug', `canary-debug-${ymd}.json`, 'json'],
      ['/api/support/snapshot', `canary-snapshot-${ymd}.json`, 'json'], ['/api/support/log', `canary-log-${ymd}.txt`, 'text'], ['/api/support', 'canary-answers-3VV2B7AX5JM.json', 'json']]) {
      const got = await downloadInBrowser(page, `button[data-dl="${dl}"]`, dl);
      check(got.name === name, `${dl}: saved as ${got.name}, not ${name}`);
      if (kind === 'json') { try { JSON.parse(got.text); } catch (e) { check(false, `${dl}: not JSON`); } }
      clean(got.text, dl);
    }
    const drive = await page.$('#supDrives button[data-dl]');
    check(!!drive, 'no recorded drive to download');
    if (drive) {
      const got = await downloadInBrowser(page, '#supDrives button[data-dl]', 'a drive');
      check(/^canary-drive-.*\.cnl$/.test(got.name), `a drive saved as ${got.name}`);
      check(/^#|^CANARY|^\{/.test(got.text) || got.text.length > 1000, 'a drive recording looks wrong');
      clean(got.text, 'a drive recording');
    }
    await looksRight(page, 'downloads');
    await page.context().close();
  }

  /* inside the app: big answers in parts, saved through the bridge; links go to the phone's browser */
  {
    const page = await newPage(browser, 'phone', true);
    await open(page, PARKED, '/device/support');
    const sizes = {};
    page.on('request', r => { const m = /length=(\d+)/.exec(r.url()); if (m) sizes[m[1]] = (sizes[m[1]] || 0) + 1; });
    for (const dl of ['/api/support/bundle', '/api/support']) {
      await page.click(`button[data-dl="${dl}"]`);
      await page.waitForFunction(n => window.__saved.length >= n, dl === '/api/support' ? 2 : 1, { timeout: 90000 });
    }
    const saved = await page.evaluate(() => window.__saved.map(s => ({ name: s.name, mime: s.mime, text: atob(s.data) })));
    check(saved.length === 2, `the app saved ${saved.length} files, not 2`);
    for (const s of saved) {
      let ok = true;
      try { JSON.parse(new TextDecoder().decode(Uint8Array.from(s.text, c => c.charCodeAt(0)))); } catch (e) { ok = false; }
      check(ok, `${s.name}: what the app saved is not whole JSON`);
      clean(s.text, `${s.name} in the app`);
    }
    check(Object.keys(sizes).length && Object.keys(sizes).every(n => +n <= 49152), 'the app asked for parts bigger than 48 KB');
    check(saved[0] && saved[0].text.length > 49152, 'the support bundle was small enough to need no parts; the check proves nothing');
    await page.click('a[data-outside]');
    check((await page.evaluate(() => window.__opened.length)) === 1, 'a GitHub link did not go to the phone’s browser');
    /* Live: the list once (in parts), then only values */
    await open(page, PARKED, '/live');
    await page.waitForTimeout(5000);
    await looksRight(page, 'live in the app');
    await page.context().close();
  }

  /* updates: the page looks on GitHub by itself, then one tap installs */
  {
    const page = await newPage(browser, 'phone', false);
    await open(page, PARKED, '/device/update');
    await page.waitForSelector('[data-act=upd-install]', { timeout: 15000 });
    await shot(page, 'phone-update.png', true);
    check(/is available|canary 0\.\d+\.\d+/i.test(await page.innerText('#upBody')), 'the update page shows no new version');
    await page.click('[data-act=upd-install]');
    await page.waitForFunction(() => /Downloading from GitHub/.test(document.querySelector('#upBody').innerText), null, { timeout: 10000 });
    await shot(page, 'phone-update-installing.png');
    await page.waitForFunction(() => /restarting|does not install/.test(document.body.innerText), null, { timeout: 40000 });
    await looksRight(page, 'update installing');
    await page.context().close();
  }

  /* an update sent from the phone over a connection that keeps dropping: it goes on where it was, never from the start */
  {
    const page = await newPage(browser, 'phone', true);
    await page.addInitScript(() => {
      /* the app's side of fetching a release from GitHub, with a made-up one of 600 KB */
      const SIZE = 600000, VER = '9.9.9', NAME = `canary-wican-pro-${VER}.bin`;
      const rel = { tag_name: `v${VER}`, name: `CANary ${VER}`, body: '- One change', published_at: '2026-12-21T12:00:00Z', html_url: 'https://github.com/au12/CANary/releases/tag/v9.9.9',
        assets: [{ name: NAME, size: SIZE, browser_download_url: 'https://github.com/x/fw' }, { name: 'SHA256SUMS', size: 90, browser_download_url: 'https://github.com/x/sums' }] };
      const files = { fw: 'x'.repeat(SIZE), sums: `${'ab'.repeat(32)}  ${NAME}\n`, latest: JSON.stringify(rel) };
      const jobs = {};
      window.CANARY_APP_FEATURES = ['save', 'open', 'fetch'];
      const before = window.CanaryBridge.call;
      window.CanaryBridge.call = (kind, args) => {
        const a = JSON.parse(args);
        if (kind === 'fetchStart') { const id = `j${Object.keys(jobs).length}`; jobs[id] = files[a.url.split('/').pop()]; return JSON.stringify({ id }); }
        if (kind === 'fetchStatus') return JSON.stringify({ got: jobs[a.id].length, size: jobs[a.id].length, done: true });
        if (kind === 'fetchChunk') return JSON.stringify({ data: btoa(jobs[a.id].substr(a.offset, a.length)) });
        if (kind === 'fetchDone') return JSON.stringify({ ok: true });
        return before(kind, args);
      };
    });
    let begins = 0, pieces = 0, finishes = 0, away = 0;
    await page.route('**/api/**', async route => {
      const url = route.request().url();
      if (Date.now() < away) return route.fulfill({ status: 503, contentType: 'application/json', body: '{"ok":false,"error":"CANary isn\u2019t connected"}' });
      if (/update\/begin/.test(url)) begins++;
      if (/update\/chunk/.test(url)) {
        pieces++;
        if (pieces === 4) { away = Date.now() + 4000; return route.abort(); }                    /* lost before it got there */
        if (pieces === 9) { await route.fetch(); away = Date.now() + 2500; return route.abort(); } /* it got there; its answer did not come back */
      }
      if (/update\/finish/.test(url) && ++finishes === 1) { await route.fetch(); return route.abort(); }
      return route.continue();
    });
    await open(page, PARKED, '/device/update');
    if (await page.$('[data-act=upd-phone-check]')) await page.click('[data-act=upd-phone-check]');
    await page.waitForSelector('[data-act=upd-phone]', { timeout: 15000 });
    await page.click('[data-act=upd-phone]');
    await page.waitForFunction(() => /goes on from/.test(document.querySelector('#upBody').innerText), null, { timeout: 20000 });
    await shot(page, 'phone-update-again.png');
    await page.waitForFunction(() => /restarting with the new version|class="err"/.test(document.querySelector('#upBody').innerHTML), null, { timeout: 60000 });
    const said = await page.innerText('#upBody');
    check(/restarting with the new version/.test(said), `an update over a dropping connection ended with: ${said}`);
    check(begins === 1, `the update started ${begins} times instead of going on`);
    check(pieces >= 25 && pieces <= 27, `${pieces} pieces were sent for a firmware of 25`);
    await page.context().close();
  }

  /* a big download over the same kind of connection comes out whole */
  {
    const page = await newPage(browser, 'phone', true);
    let n = 0, away = 0;
    await page.route('**/api/support/bundle**', async route => {
      if (Date.now() < away) return route.fulfill({ status: 503, contentType: 'application/json', body: '{"ok":false}' });
      if (++n === 2) { away = Date.now() + 2500; return route.abort(); }
      return route.continue();
    });
    await open(page, PARKED, '/device/support');
    await page.click('button[data-dl="/api/support/bundle"]');
    await page.waitForFunction(() => window.__saved.length === 1, null, { timeout: 60000 });
    const text = await page.evaluate(() => atob(window.__saved[0].data));
    let whole = true;
    try { JSON.parse(text); } catch (e) { whole = false; }
    check(whole && text.length > 49152 && n >= 3, `a bundle fetched over a dropping connection is not whole (${text.length} B, ${n} requests)`);
    await page.context().close();
  }

  /* home notices: a newer version shows on top */
  {
    const page = await newPage(browser, 'desktop', false);
    await open(page, PARKED, '/device');
    check(/available/.test(await page.innerText('#setHome')), 'no notice for the newer version on Settings');
    await shot(page, 'desktop-settings.png');
    await page.context().close();
  }

  /* Test this car for a profile, on the car with the ignition on */
  {
    const page = await newPage(browser, 'phone', false);
    await page.request.post(`${KOEO}/api/wake`); /* as "Look for the car": CANary goes quiet when the ignition is left on */
    await page.waitForTimeout(2000);
    await open(page, KOEO, '/device/test');
    await page.waitForSelector('[data-act=test-start]');
    check(!(await page.$eval('[data-act=test-start]', b => b.disabled)), 'Start is greyed out with the ignition on');
    await shot(page, 'phone-test.png', true);
    await page.check('input[name=tsPlan][value=quick]');
    await page.click('[data-act=test-start]');
    await page.waitForSelector('[data-act=test-stop]', { timeout: 10000 });
    await page.waitForTimeout(6000);
    await shot(page, 'phone-test-running.png', true);
    await looksRight(page, 'test running');
    await page.waitForSelector('button[data-dl="/api/report/file"]', { timeout: 300000 });
    await shot(page, 'phone-test-done.png', true);
    const got = await downloadInBrowser(page, 'button[data-dl="/api/report/file"]', 'the vehicle report');
    let rep = null;
    try { rep = JSON.parse(got.text); } catch (e) { check(false, 'the vehicle report is not JSON'); }
    if (rep) {
      check(rep.format === 'canary-vehicle-report', 'the vehicle report has the wrong format name');
      check(Array.isArray(rep.units) && rep.units.length >= 2, `the vehicle report found ${rep.units ? rep.units.length : 0} control units`);
      check(Array.isArray(rep.obd) && rep.obd.length >= 1, 'the vehicle report has no OBD-II units');
    }
    clean(got.text, 'the vehicle report');
    await looksRight(page, 'test done');
    await page.context().close();
  }

  /* tools: ask a unit, by name and by address, and search a range */
  {
    const page = await newPage(browser, 'desktop', false);
    await page.request.post(`${KOEO}/api/wake`);
    await page.waitForTimeout(2000);
    await open(page, KOEO, '/device/tools');
    await page.waitForFunction(() => document.querySelector('select[data-units]').options.length > 1, null, { timeout: 10000 });
    const form = 'form[data-form=diag]';
    /* what was sent, for the failure message */
    let sent = '';
    page.on('request', rq => { if (/\/api\/diag\/request/.test(rq.url())) sent = rq.postData() || '(no body)'; });
    const ask = async (tx, data) => {
      /* the unit list has to be in place and the fields filled before Send: a fast runner got there first */
      await page.waitForFunction(() => document.querySelector('form[data-form=diag] select[name=unit]').value !== '', null, { timeout: 10000 });
      await page.fill(`${form} input[name=tx]`, tx);
      await page.fill(`${form} input[name=data]`, data);
      await page.waitForFunction(([t, d]) => {
        const f = document.querySelector('form[data-form=diag]');
        return f.elements.tx.value === t && f.elements.data.value === d;
      }, [tx, data], { timeout: 5000 });
      sent = '';
      await page.click(`${form} button.primary`);
      await page.waitForFunction(() => /\S/.test(document.querySelector('#dvDiag').innerText) && !/Asking/.test(document.querySelector('#dvDiag').innerText), null, { timeout: 20000 });
      const out = await page.innerText('#dvDiag');
      const state = await page.evaluate(() => {
        const f = document.querySelector('form[data-form=diag]');
        return `unit=${f.elements.unit.value} tx=${f.elements.tx.value} data=${f.elements.data.value} forms=${document.querySelectorAll('form[data-form=diag]').length}`;
      });
      return { out, why: `${out} [sent ${sent}; form ${state}]` };
    };
    let a = await ask('', '22 F1 90');
    check(/62 F1 90/.test(a.out) && /As text/.test(a.out), `asking the engine for its VIN: ${a.why}`);
    a = await ask('714', '22 F1 87');
    check(/62 F1 87/.test(a.out) && /77E/.test(a.out), `asking 714 for its part number: ${a.why}`);
    a = await ask('7E0', '2E F1 90 00');
    let out = a.out;
    check(/only reads|not allowed|read/i.test(out), `a write was not refused plainly: ${a.why}`);
    const disc = 'form[data-form=discover]';
    await page.fill(`${disc} input[name=from]`, 'F180');
    await page.fill(`${disc} input[name=to]`, 'F19F');
    await page.click(`${disc} button.primary`);
    await page.waitForFunction(() => /Finished|Stopped/.test(document.querySelector('#dvDiscover').innerText), null, { timeout: 120000 });
    out = await page.innerText('#dvDiscover');
    check(/F187/.test(out), `searching F180 to F19F found no F187: ${out.slice(0, 200)}`);
    await page.click('[data-act=support]');
    await page.waitForSelector('#dvSupport table', { timeout: 30000 });
    await shot(page, 'desktop-tools.png', true);
    await looksRight(page, 'tools');
    await page.context().close();
  }

  await browser.close();
  console.log(`${passed + failed} checks, ${failed} failed`);
  process.exit(failed ? 1 : 0);
}

run().catch(e => { console.error(e); process.exit(2); });
