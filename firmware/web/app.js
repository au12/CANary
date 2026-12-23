/* CANary on-device web interface. No dependencies and no build step: this file is what the browser runs.
   SPDX-License-Identifier: GPL-3.0-or-later */
(() => {
'use strict';

const $ = (s, r = document) => r.querySelector(s);
const $$ = (s, r = document) => Array.from(r.querySelectorAll(s));
const view = $('#view');
const ESC = { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' };
const esc = s => String(s == null ? '' : s).replace(/[&<>"']/g, c => ESC[c]);
const icon = (id, cls) => `<svg${cls ? ` class="${cls}"` : ''} aria-hidden="true"><use href="#i-${id}"/></svg>`;
const BUILD = (document.currentScript && document.currentScript.src.split('?v=')[1]) || '';

const S = { st: null, fails: 0, cfg: null, profiles: [], activeProfile: '', dtc: null, meta: null, imperial: true, timeSent: false, away: null };

/* ───────── talking to the device ───────── */

async function api(path, o = {}) {
  const init = { method: o.method || (o.body !== undefined || o.raw !== undefined ? 'POST' : 'GET'), cache: 'no-store', headers: {} };
  if (o.body !== undefined) {
    init.body = JSON.stringify(o.body);
    init.headers['Content-Type'] = 'application/json';
  } else if (o.raw !== undefined) {
    init.body = o.raw;
    init.headers['Content-Type'] = 'text/plain';
  }
  const ctl = new AbortController();
  /* over Bluetooth everything takes longer */
  const timer = setTimeout(() => ctl.abort(), (o.timeout || 9000) * (window.CANARY_APP ? 2 : 1));
  init.signal = ctl.signal;
  let res;
  try {
    res = await fetch(path, init);
  } catch (e) {
    throw new Error(e.name === 'AbortError' ? 'CANary did not answer in time. It may be busy, asleep or out of reach.' : 'Can’t reach CANary.');
  } finally {
    clearTimeout(timer);
  }
  let data = null;
  try { data = await res.json(); } catch (e) { /* an empty or non-JSON answer */ }
  if (!res.ok || (data && data.ok === false)) {
    const err = new Error((data && data.error) || `CANary answered with an error (${res.status})`);
    err.status = res.status;
    throw err;
  }
  return data;
}

let toastTimer;
function toast(msg, bad) {
  const t = $('#toast');
  t.textContent = msg;
  t.className = 'toast' + (bad ? ' bad' : '');
  t.hidden = false;
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { t.hidden = true; }, bad ? 6500 : 2600);
}

/* Replaces markup only when it changed, so polling never flickers or drops a text selection. */
function setHTML(el, html) {
  if (el && el.__html !== html) {
    el.innerHTML = html;
    el.__html = html;
  }
}

/* ───────── numbers, units and time ───────── */

const IMPERIAL = {
  'km': ['mi', 0.621371, 0], 'km/h': ['mph', 0.621371, 0], 'kPa': ['psi', 0.1450377, -1],
  'L': ['gal', 0.2641721, 1], 'L/h': ['gal/h', 0.2641721, 1], 'Nm': ['lb-ft', 0.7375621, 0],
};

/* The device always speaks metric; the reader chooses what to see. "Δ" marks a difference rather than a level. */
function conv(v, unit, dec) {
  let u = unit || '';
  if (S.imperial) {
    if (u === '°C') return { v: v * 1.8 + 32, u: '°F', dec };
    if (u === 'Δ°C') return { v: v * 1.8, u: '°F', dec };
    const c = IMPERIAL[u];
    if (c) return { v: v * c[1], u: c[0], dec: c[2] < 0 ? (Math.abs(v * c[1]) >= 100 ? 0 : 1) : Math.min(2, dec + c[2]) };
  }
  if (u.charAt(0) === 'Δ') u = u.slice(1);
  return { v, u, dec };
}

function num(v, dec) {
  let r = Number(Number(v).toFixed(dec));
  if (r === 0) r = 0; /* never "-0" */
  return r.toLocaleString(undefined, { minimumFractionDigits: dec, maximumFractionDigits: dec });
}

function dur(s) {
  s = Math.max(0, Math.round(s));
  if (s < 90) return `${s} s`;
  const m = Math.floor(s / 60), r = s % 60;
  if (m < 10 && r >= 5) return `${m} min ${r} s`;
  if (s < 3600) return `${Math.round(s / 60)} min`;
  return `${Math.floor(m / 60)} h ${m % 60} min`;
}

function stopwatch(s) {
  s = Math.max(0, Math.round(s));
  const h = Math.floor(s / 3600), m = Math.floor(s % 3600 / 60), r = s % 60;
  return h ? `${h}:${String(m).padStart(2, '0')}:${String(r).padStart(2, '0')}` : `${m}:${String(r).padStart(2, '0')}`;
}

const tight = u => !u || u === '%' || u === '°';

/* A reading with its unit, in the reader's units: "25.0 kPa", "3.5°", "7 min". */
function val(v, unit, dec) {
  if (v == null || !isFinite(v)) return 'no reading';
  if (unit === 's') return dur(v);
  const c = conv(v, unit, dec == null ? 1 : dec);
  return num(c.v, c.dec) + (tight(c.u) ? '' : ' ') + c.u;
}

function valParts(v, unit, dec) {
  if (v == null || !isFinite(v)) return null;
  if (unit === 's') return { n: stopwatch(v), u: '' };
  const c = conv(v, unit, dec == null ? 1 : dec);
  return { n: num(c.v, c.dec), u: c.u };
}

const dist = (km, dec = 0) => val(km, 'km', dec);

/* a test result to three significant figures: 0.455, 62, 1.2 */
function sig3(v) {
  return v == null ? '–' : String(Number(Number(v).toPrecision(3)));
}

function bytes(n) {
  if (n >= 1e9) return `${num(n / 1e9, 1)} GB`;
  if (n >= 1e6) return `${num(n / 1e6, 1)} MB`;
  if (n >= 1e3) return `${num(n / 1e3, 0)} KB`;
  return `${n} bytes`;
}

const known = unix => unix > 1600000000;
const dayStart = d => new Date(d.getFullYear(), d.getMonth(), d.getDate()).getTime();
const clock = unix => new Date(unix * 1000).toLocaleTimeString(undefined, { hour: 'numeric', minute: '2-digit' });

function when(unix) {
  if (!known(unix)) return 'Time not known';
  const d = new Date(unix * 1000);
  const days = Math.round((dayStart(new Date()) - dayStart(d)) / 86400000);
  if (days === 0) return `Today, ${clock(unix)}`;
  if (days === 1) return `Yesterday, ${clock(unix)}`;
  const opt = { weekday: 'short', day: 'numeric', month: 'short' };
  if (d.getFullYear() !== new Date().getFullYear()) opt.year = 'numeric';
  return `${d.toLocaleDateString(undefined, opt)}, ${clock(unix)}`;
}

/* The same, for the middle of a sentence. */
const whenIn = unix => when(unix).replace(/^(Today|Yesterday)/, w => w.toLowerCase());

function ago(unix) {
  const s = Date.now() / 1000 - unix;
  if (s < 90) return 'just now';
  if (s < 3600) return `${Math.round(s / 60)} min ago`;
  if (s < 86400 * 2) return `${Math.round(s / 3600)} h ago`;
  return `${Math.round(s / 86400)} days ago`;
}

const COUNT = ['No', 'One', 'Two', 'Three', 'Four', 'Five', 'Six', 'Seven', 'Eight', 'Nine'];
const count = n => COUNT[n] || String(n);
const plural = (n, one, many) => (n === 1 ? one : many || one + 's');

/* ───────── status vocabulary ───────── */

const SEV = {
  critical: ['crit', 'crit', 'Critical'], warning: ['warn', 'warn', 'Warning'], advisory: ['adv', 'info', 'Advisory'],
  ok: ['ok', 'check', 'Passed'], nodata: ['wait', 'wait', 'Waiting for data'], unavailable: ['off', 'dash', 'Not available'],
};
const RANK = { critical: 3, warning: 2, advisory: 1 };
const lamp = sev => {
  const s = SEV[sev] || SEV.nodata;
  return `<span class="lamp ${s[0]}" role="img" aria-label="${s[2]}">${icon(s[1])}</span>`;
};
const pill = (text, cls) => `<span class="pill${cls ? ' ' + cls : ''}">${esc(text)}</span>`;

const CAR_STATE = {
  running: 'Engine running', ignition_on: 'Ignition on', off: 'Car off',
  detecting: 'Looking for the car', identifying: 'Identifying the car', starting: 'Starting up',
};

async function dtcDb() {
  if (!S.dtc) {
    try {
      S.dtc = await api('/dtc.json' + (BUILD ? `?v=${BUILD}` : ''));
    } catch (e) {
      return { codes: {}, patterns: [], ranges: [] };
    }
  }
  return S.dtc;
}

/* The "What does this mean?" guide (knowledge/ in the repository), loaded once. */
async function guideDb() {
  if (!S.guide && window.CanaryGuide) {
    try {
      S.guide = CanaryGuide.load(await api('/guide.json' + (BUILD ? `?v=${BUILD}` : '')));
    } catch (e) {
      return null;
    }
  }
  return S.guide || null;
}

/* What to check first for a check, from the guide, as HTML. */
function guideCheck(id) {
  if (!S.guide) return '';
  const g = S.guide.check(id, (v, u) => val(v, u, 0));
  if (!g || !g.first.length) return '';
  return `<div><div class="causes-title">What to check first</div><ol class="steps">${g.first.map(x => `<li>${esc(x)}</li>`).join('')}</ol>${g.urgencyText ? `<p class="urgency u-${esc(g.urgency)}">${esc(g.urgencyText)}</p>` : ''}</div>`;
}

/* A reading explained in a dialog: what it is, what is normal, and what this engine run says. */
async function explainReading(s) {
  const g = await guideDb();
  if (!g) return;
  const fmt = (v, u) => val(v, u, s.dec);
  const stats = s.min != null ? { min: s.min, max: s.max, avg: s.v != null ? s.v : (s.min + s.max) / 2 } : null;
  const coolant = Live.byId && Live.byId.coolant_temp;
  const ctx = coolant && coolant.v != null ? { warm: coolant.v >= 70 } : {};
  const x = g.reading(s.id, { name: s.name, unit: s.unit }, stats, fmt, ctx);
  if (x.verdictText === 'The usual range applies once the engine is warm, and it was not warm yet.') x.verdictText = 'The usual range applies once the engine is warm, and it is still warming up.';
  if (x.verdictText) x.verdictText = x.verdictText.replace('On this drive', 'Since the engine started');
  let d = $('#explain');
  if (!d) {
    d = document.createElement('dialog');
    d.id = 'explain';
    d.className = 'explain';
    document.body.appendChild(d);
    d.addEventListener('click', e => { if (e.target === d || e.target.closest('[data-close]')) d.close(); });
  }
  d.innerHTML = `<div class="explain-in"><header><h2>${esc(x.title)}</h2><button class="btn ghost" data-close aria-label="Close">${icon('x')}</button></header>${g.html(x)}</div>`;
  d.showModal();
}

/* What a code means: exact text when it is a standard code, otherwise the system it belongs to. */
function dtcText(db, code) {
  if (db.codes[code]) return { text: db.codes[code], exact: true };
  for (const p of db.patterns) {
    const m = new RegExp(p.re).exec(code);
    if (m) return { text: p.text.replace(/\{(\d)\}/g, (_, i) => m[+i]), exact: true };
  }
  for (const r of db.ranges) if (new RegExp(r.re).test(code)) return { text: r.text, exact: false };
  return { text: 'No description available', exact: false };
}

/* The line under a code: which control unit holds it, how it failed if the unit says, and what its state means. */
function codeNote(db, c, state) {
  const parts = [c.module || c.ecu || ''];
  const ftb = c.ftb ? (db.failure_types || {})[c.ftb.toString(16).toUpperCase().padStart(2, '0')] : '';
  if (ftb) parts.push(`Reported as: ${ftb}`);
  if (!dtcText(db, c.code).exact) parts.push('The car maker defines the exact fault for this code');
  if (state) parts.push(state.replace(/\.$/, ''));
  return `<span>${esc(parts.filter(Boolean).join('. '))}.</span>`;
}

/* ───────── frame: navigation, top bar, connection ───────── */

function renderFrame() {
  const st = S.st;
  if (!st) return;
  const vs = st.vehicle.state;
  const parts = [`<span><i class="dot ${vs === 'running' ? 'run' : vs === 'ignition_on' ? 'ign' : ''}"></i>${CAR_STATE[vs] || esc(vs)}</span>`];
  if (st.net.connected) parts.push(`<span class="opt">${icon('wifi')}${esc(st.net.ssid)}</span>`);
  else if (st.net.ap_active) parts.push(`<span class="opt">${icon('wifi')}Own network: ${esc(st.net.ap_ssid)}</span>`);
  if (st.sync.configured) {
    let s;
    if (st.sync.busy && st.sync.up_total > 0) s = `Uploading ${Math.round(100 * st.sync.up_done / st.sync.up_total)}%`;
    else if (st.sync.busy) s = 'Syncing';
    else if (st.sync.last_error) s = 'Sync failed';
    else if (known(st.sync.last_ok)) s = `Synced ${ago(st.sync.last_ok)}`;
    else s = 'Not synced yet';
    parts.push(`<a href="#/device/glovebox" class="opt" style="text-decoration:none"><span>${icon('up')}${s}</span></a>`);
  }
  if (st.battery_v != null) parts.push(`<span>Battery ${num(st.battery_v, 1)} V</span>`);
  setHTML($('#topState'), parts.join(''));

  const foot = [`<strong>${esc(st.device.name)}</strong>`, esc(st.vehicle.profile.name)];
  if (st.vehicle.vin) foot.push(esc(st.vehicle.vin));
  foot.push(`Firmware ${esc(st.device.fw)}`);
  setHTML($('#railFoot'), foot.map(x => `<span>${x}</span>`).join(''));

  const att = $('#navAttention');
  att.hidden = !st.health.attention;
  att.textContent = st.health.attention;
  att.className = 'nav-count ' + (SEV[st.health.worst] || SEV.ok)[0];
  const codes = $('#navCodes');
  codes.hidden = !st.health.dtc_count;
  codes.textContent = st.health.dtc_count;
  codes.className = 'nav-count' + (st.health.mil ? ' warn' : '');
  document.title = st.device.name && st.device.name !== 'CANary' ? `${st.device.name} \u2013 CANary` : 'CANary';
}

function setBanner() {
  const b = $('#banner');
  let msg = '';
  if (S.away) msg = S.away;
  else if (S.fails >= 2 && !Phone.can('link')) msg = 'Can’t reach CANary. It may be asleep because the car is off, or this device has left its network. Still trying.';
  b.hidden = !msg;
  if (msg) b.textContent = msg;
}

async function pollStatus() {
  try {
    const st = await api('/api/status', { timeout: 5000 });
    const first = !S.st;
    S.st = st;
    S.imperial = !!st.units_imperial;
    S.fails = 0;
    if (S.away && S.awayDone && S.awayDone(st)) return;
    if (!S.timeSent) {
      S.timeSent = true;
      api('/api/time', { body: { unix: Math.floor(Date.now() / 1000), tz_offset_min: -new Date().getTimezoneOffset() } }).catch(() => {});
    }
    renderFrame();
    if (first && page && page.tick) page.tick();
    if (page && page.onStatus) page.onStatus(st);
  } catch (e) {
    S.fails++;
  }
  setBanner();
}

/* After a restart or an update the device drops off for a while; wait for it and reload the page. */
function waitForRestart(message) {
  const bootBefore = S.st ? S.st.device.uptime_s : 0;
  let gone = false;
  S.away = message;
  S.awayDone = st => {
    if (!gone && st.device.uptime_s >= bootBefore) return false;
    location.reload();
    return true;
  };
  setBanner();
  const watch = setInterval(() => {
    if (S.fails > 0) gone = true;
  }, 500);
  setTimeout(() => { gone = true; clearInterval(watch); }, 20000);
}

/* ───────── limit gauge ───────── */

const decOf = x => (Number.isInteger(x) ? 0 : Number.isInteger(Math.round(x * 1e6) / 1e5) ? 1 : 2);

/* Shows where a reading sits against its thresholds. The scale is piecewise: the healthy range gets a fixed
   share and each alert band an equal share of the rest, so bands stay readable however the numbers are spaced.
   Checks that can fail in both directions get alert bands on both sides of the healthy range. */
function gauge(m, compact) {
  const lv = (m.levels || []).filter(l => l.value != null);
  if (!lv.length || m.value == null) return '';
  const hi = lv.filter(l => l.op.charAt(0) === 'g').sort((a, b) => a.value - b.value); /* mild to severe */
  const lo = lv.filter(l => l.op.charAt(0) === 'l').sort((a, b) => a.value - b.value); /* severe to mild */
  const stepOf = a => (a.length > 1 ? (a[a.length - 1].value - a[0].value) / (a.length - 1) : Math.max(Math.abs(a[0].value) * 0.25, 1e-6));
  const v = m.value, both = lo.length && hi.length;
  let okFrom, okTo;
  if (both) {
    okFrom = lo[lo.length - 1].value;
    okTo = hi[0].value;
  } else if (hi.length) {
    const first = hi[0].value, step = stepOf(hi);
    okTo = first;
    okFrom = first > 0 && first / step <= 6 ? 0 : first - 3 * step;
    if (v < okFrom) okFrom = v - step * 0.25;
  } else {
    const first = lo[lo.length - 1].value, step = stepOf(lo);
    okFrom = first;
    okTo = first < 0 && -first / step <= 6 ? 0 : first + 3 * step;
    if (v > okTo) okTo = v + step * 0.25;
  }
  const okW = both ? 40 : 46, sideW = both ? 30 : 54;
  const stops = [], zones = [], ticks = [];
  const tdec = Math.max.apply(null, lv.map(l => decOf(l.value)));
  let x = 0;
  if (lo.length) {
    const w = sideW / lo.length;
    stops.push([lo[0].value - stepOf(lo), 0]);
    lo.forEach(l => {
      zones.push([w, l.severity]);
      x += w;
      stops.push([l.value, x]);
      ticks.push({ at: x, label: val(l.value, m.unit, tdec), sev: l.severity, word: 'below' });
    });
  } else {
    stops.push([okFrom, 0]);
  }
  zones.push([okW, 'ok']);
  x += okW;
  if (hi.length) {
    const w = sideW / hi.length;
    hi.forEach(h => {
      stops.push([h.value, x]);
      ticks.push({ at: x, label: val(h.value, m.unit, tdec), sev: h.severity, word: 'above' });
      zones.push([w, h.severity]);
      x += w;
    });
    stops.push([hi[hi.length - 1].value + stepOf(hi), 100]);
  } else {
    stops.push([okTo, 100]);
  }
  let pos = v <= stops[0][0] ? 0 : 100;
  for (let i = 1; i < stops.length; i++) {
    if (v <= stops[i][0]) {
      const a = stops[i - 1], b = stops[i];
      pos = v <= a[0] ? a[1] : a[1] + (b[1] - a[1]) * (v - a[0]) / ((b[0] - a[0]) || 1);
      break;
    }
  }
  pos = Math.max(1, Math.min(99, pos));
  const spoken = `Reading ${val(v, m.unit, m.dec)}. ` + ticks.map(k => `${SEV[k.sev][2]} ${k.word} ${k.label}`).join(', ') + '.';
  const bar = `<div class="limit" role="img" aria-label="${esc(spoken)}"><div class="track">${zones.map(z => `<i class="zone ${SEV[z[1]][0]}" style="width:${z[0]}%"></i>`).join('')}</div><i class="needle" style="left:${pos.toFixed(1)}%"></i></div>`;
  if (compact) return bar;
  return `<div class="limit-wrap">${bar}<div class="limit-ticks" aria-hidden="true">${ticks.map(k => `<span style="left:${k.at.toFixed(1)}%">${esc(k.label)}</span>`).join('')}</div></div>`;
}

/* The sentence for a check, re-rendered from its template so the figure appears in the reader's units. */
function say(m) {
  if (m.tpl && m.value != null) return m.tpl.replace('{value}', val(m.value, m.unit, m.dec));
  return m.text || '';
}

/* A finding that needs attention: what, how much, where it sits against its limits, and on request why. */
function findingOpen(m, open) {
  const causes = (m.causes || []).length
    ? `<div><div class="causes-title">Common causes</div><ul class="causes">${m.causes.map(c => `<li>${esc(c)}</li>`).join('')}</ul></div>` : '';
  const first = guideCheck(m.id);
  const why = m.detail || causes || first
    ? `<details class="why" data-why="${esc(m.id)}"${open ? ' open' : ''}><summary>${icon('chev')}What does this mean?</summary>${m.detail ? `<p>${esc(m.detail)}</p>` : ''}${causes}${first}</details>` : '';
  return `<article class="finding open">${lamp(m.status)}<h3>${esc(m.headline || m.title)}</h3>
    <div class="value">${m.value != null ? esc(val(m.value, m.unit, m.dec)) : ''}</div>
    <p class="say">${esc(say(m))}</p><div class="more">${gauge(m)}${why}</div></article>`;
}

/* ───────── Health ───────── */

const Health = {
  every: 3000,
  enter() {
    view.innerHTML = '<div id="hBody"></div>';
    this.tick();
  },
  async tick() {
    if (!S.st) return;
    let f, d, db, t;
    try {
      [f, d, db, , t] = await Promise.all([api('/api/findings'), api('/api/dtcs'), dtcDb(), guideDb(), api('/api/selftests').catch(() => null)]);
    } catch (e) {
      return;
    }
    const el = $('#hBody');
    if (el) setHTML(el, this.render(S.st, f, d, db) + this.extras(t) + '<p class="footnote"><a href="#/usedcar">Checking a car before buying it?</a> CANary can look it over.</p>');
  },
  render(st, f, d, db) {
    /* watched figures are followed drive by drive, never judged: they get their own list */
    const watched = f.monitors.filter(m => m.watch && m.status !== 'unavailable');
    const mons = f.monitors.filter(m => !m.watch);
    const bad = mons.filter(m => RANK[m.status]).sort((a, b) => RANK[b.status] - RANK[a.status]);
    const passed = mons.filter(m => m.status === 'ok');
    const waiting = mons.filter(m => m.status === 'nodata');
    const absent = mons.filter(m => m.status === 'unavailable');
    const codeSev = d.codes.length ? d.severity : 'ok';
    const things = bad.length + (RANK[codeSev] ? 1 : 0);
    const worst = [codeSev].concat(bad.map(m => m.status)).reduce((a, b) => ((RANK[b] || 0) > (RANK[a] || 0) ? b : a), 'ok');
    const vs = st.vehicle.state;
    const drive = f.trip_active ? 'so far on this drive' : 'on the last drive';

    let cls = 'none', glyph = 'nodata', head, sub;
    if (things) {
      cls = SEV[worst][0];
      glyph = worst;
      const top = bad[0] && RANK[bad[0].status] >= (RANK[codeSev] || 0) ? (bad[0].headline || bad[0].title) : `${d.codes.length} trouble ${plural(d.codes.length, 'code')} stored`;
      if (worst === 'advisory') {
        head = `${count(things)} ${plural(things, 'thing')} to keep an eye on`;
        sub = 'Nothing needs doing yet. CANary keeps watching and will raise it if it gets worse.';
      } else {
        head = `${count(things)} ${plural(things, 'thing needs', 'things need')} attention`;
        sub = worst === 'critical'
          ? `Most serious: ${top}. Have it looked at before driving much further.`
          : 'Nothing looks urgent, but it is worth having checked soon.';
      }
    } else if (passed.length) {
      cls = 'ok';
      glyph = 'ok';
      head = 'All clear';
      sub = `${passed.length === 1 ? 'The one check' : `All ${passed.length} checks`} completed ${drive} passed.`
        + (waiting.length ? ` ${count(waiting.length)} more ${plural(waiting.length, 'is', 'are')} still collecting data.` : '');
    } else if (vs === 'running' || vs === 'ignition_on') {
      head = 'Collecting data';
      sub = 'The first results appear after a few minutes of driving.';
    } else if (vs === 'off') {
      head = 'No drive checked yet';
      sub = 'CANary checks the engine while it runs. Take the car for a drive, then look again.';
    } else {
      head = 'Looking for the car';
      sub = 'Plug CANary into the diagnostic port and switch the ignition on.';
    }

    const odo = st.odometer_km != null ? dist(st.odometer_km) : 'Not read yet';
    const facts = [
      ['Checks passed', passed.length + bad.length ? `${passed.length} of ${passed.length + bad.length + waiting.length}` : 'None yet'],
      ['Trouble codes', d.codes.length ? String(d.codes.length) : 'None'],
      ['Odometer', odo],
      ['Battery', st.battery_v != null ? `${num(st.battery_v, 1)} V` : 'No reading'],
    ];
    let html = `<section class="verdict ${cls}">${lamp(glyph)}<h1>${esc(head)}</h1><p>${esc(sub)}</p>
      <div class="verdict-facts">${facts.map(x => `<div><b>${esc(x[1])}</b>${x[0]}</div>`).join('')}</div></section>`;

    if (things) {
      let rows = '';
      const codeRow = () => {
        const names = d.codes.slice(0, 4).map(c => `${c.code} ${dtcText(db, c.code).text}`).join('; ') + (d.codes.length > 4 ? '; and more' : '');
        return `<article class="finding open">${lamp(codeSev)}<h3>${d.codes.length} trouble ${plural(d.codes.length, 'code')} stored</h3><div class="value"></div>
          <p class="say">${esc(names)}</p><div class="more"><div><a class="btn small" href="#/codes">See trouble codes</a></div></div></article>`;
      };
      let codeDone = !RANK[codeSev];
      for (const m of bad) {
        if (!codeDone && RANK[codeSev] > RANK[m.status]) {
          rows += codeRow();
          codeDone = true;
        }
        rows += findingOpen(m, this.why[m.id] != null ? this.why[m.id] : m === bad[0]);
      }
      if (!codeDone) rows += codeRow();
      html += `<h2 class="group-title">Needs attention</h2><div class="sheet">${rows}</div>`;
    }
    html += this.setup(st);
    if (passed.length) {
      html += `<h2 class="group-title">Passed <small>${passed.length} ${plural(passed.length, 'check')} ${drive}</small></h2><div class="sheet">`
        + passed.map(m => `<article class="finding compact">${lamp('ok')}<h3>${esc(m.title)}</h3><p class="say">${esc(say(m))}</p>${gauge(m, true)}</article>`).join('') + '</div>';
    }
    const seenWatch = watched.filter(m => m.status === 'ok' && m.value != null);
    if (seenWatch.length) {
      html += `<h2 class="group-title">Watched <small>figures ${drive}, followed without a verdict</small></h2><div class="sheet">`
        + seenWatch.map(m => `<article class="finding compact wide">${lamp('nodata')}<h3>${esc(m.title)}</h3><p class="say">${esc(say(m))}</p></article>`).join('') + '</div>';
    }
    if (waiting.length) {
      html += `<details class="fold"${this.open.waiting ? ' open' : ''} data-fold="waiting"><summary>${icon('chev')}Waiting for data <small>${waiting.length} ${plural(waiting.length, 'check')}</small></summary><div class="sheet">`
        + waiting.map(m => {
          /* held back because a reading it measures has not moved: a dead sensor or a wrong identifier, not a verdict */
          if (m.stuck) return `<article class="finding compact wide">${lamp('nodata')}<h3>${esc(m.title)}</h3><p class="say">${esc(m.text)}</p></article>`;
          const seen = m.seen_s > 0 ? `${dur(m.seen_s)} so far.` : 'None yet on this drive.';
          return `<article class="finding compact wide">${lamp('nodata')}<h3>${esc(m.title)}</h3><p class="say">Needs ${dur(m.need_s)} of ${esc(m.needs || 'the right driving conditions')}. ${seen}</p></article>`;
        }).join('') + '</div></details>';
    }
    if (absent.length) {
      html += `<details class="fold"${this.open.absent ? ' open' : ''} data-fold="absent"><summary>${icon('chev')}Not available on this car <small>${absent.length} ${plural(absent.length, 'check')}</small></summary><div class="sheet">`
        + absent.map(m => `<article class="finding compact wide">${lamp('unavailable')}<h3>${esc(m.title)}</h3><p class="say">${m.why ? `This car does not report: ${esc(m.why)}.` : 'Not supported by this car.'}</p></article>`).join('')
        + '</div></details>';
    }
    return html;
  },
  /* What the car says about itself: its service counters and the results of its own tests (OBD service 06). */
  extras(t) {
    if (!t) return '';
    let html = '';
    if (t.service && t.service.length) {
      html += `<h2 class="group-title">Service, as the car counts it</h2><div class="sheet">` + t.service.map(s => {
        const parts = [];
        if (s.km != null) parts.push(s.km < 0 ? `${dist(-s.km)} overdue` : `due in ${dist(s.km)}`);
        if (s.days != null) parts.push(s.days < 0 ? `${count(-s.days)} ${plural(-s.days, 'day')} overdue` : `due in ${count(s.days)} ${plural(s.days, 'day')}`);
        const late = (s.km != null && s.km < 0) || (s.days != null && s.days < 0);
        const soon = !late && ((s.km != null && s.km < 1600) || (s.days != null && s.days < 30));
        return `<div class="setup">${lamp(late ? 'warning' : soon ? 'advisory' : 'ok')}<div><b>${esc(s.name)}</b><span>${esc(parts.join(', '))}</span></div></div>`;
      }).join('') + `</div><p class="footnote">The car’s own count since its last reset. Glovebox can keep a reminder in step with it.</p>`;
    }
    const tests = t.tests || [];
    if (tests.length) {
      /* The device says which limits are real ("allowed 0 to 65535" limits nothing) and whether a result is
         near one; results from older firmware fall back to the plain distance from either end. */
      const near = x => x.close != null ? x.close : x.passed && x.max > x.min && Math.min(x.value - x.min, x.max - x.value) / (x.max - x.min) < 0.1;
      const unit = x => x.unit === '°' ? '°' : x.unit ? ' ' + esc(x.unit) : '';
      const allowed = x => {
        const l = x.limits || 'both';
        if (l === 'none') return 'no limit set';
        if (l === 'min') return `at least ${sig3(x.min)}${unit(x)}`;
        if (l === 'max') return `at most ${sig3(x.max)}${unit(x)}`;
        return `allowed ${sig3(x.min)} to ${sig3(x.max)}`;
      };
      const failed = tests.filter(x => !x.passed), close = tests.filter(near);
      const head = failed.length ? `${failed.length} failed` : close.length ? `${close.length} close to the limit` : 'all passed';
      const row = x => {
        const span = x.max - x.min, pos = span > 0 ? Math.max(0, Math.min(100, 100 * (x.value - x.min) / span)) : 50;
        const st = !x.passed ? 'warning' : near(x) ? 'advisory' : 'ok';
        const bar = (x.limits || 'both') === 'both' ? `<div class="st-bar" aria-hidden="true"><i style="left:${pos.toFixed(1)}%"></i></div>` : '';
        return `<article class="finding compact wide">${lamp(st)}<h3>${esc(x.name)}</h3><p class="say">${sig3(x.value)}${unit(x)}, ${allowed(x)}${!x.passed ? '. Failed.' : near(x) ? '. Passing, but close to the limit.' : ''}</p>
          ${bar}</article>`;
      };
      html += `<details class="fold"${this.open.tests || failed.length ? ' open' : ''} data-fold="tests"><summary>${icon('chev')}The car’s own tests <small>${tests.length} results, ${head}</small></summary>
        <p class="footnote">The engine computer tests parts such as the catalytic converter and oxygen sensors while you drive. A result close to its limit is often the first sign of wear, well before a warning light. Read ${known(t.read_at) ? whenIn(t.read_at) : 'on the last drive'}.</p>
        <div class="sheet">${failed.concat(close, tests.filter(x => x.passed && !near(x))).map(row).join('')}</div></details>`;
    }
    return html;
  },
  open: { waiting: false, absent: false, tests: false },
  why: {},
  /* What is still missing before CANary can do its whole job. Disappears once both are done. */
  setup(st) {
    const rows = [];
    if (!st.net.connected && !st.phones && !window.CANARY_APP_ENGINE) rows.push(['Join your home Wi-Fi', 'CANary syncs whenever the car comes home. Or pair the Glovebox app to carry the drives.', 'wifi']);
    if (!st.sync.configured) rows.push(['Connect to Glovebox', 'It keeps the odometer up to date and turns your drives into a weekly report.', 'glovebox']);
    if (!rows.length) return '';
    return `<h2 class="group-title">Finish setting up</h2><div class="sheet">${rows.map(r => `<div class="setup">${lamp('nodata')}<div><b>${r[0]}</b><span>${r[1]}</span></div><a class="btn small" href="#/device/${r[2]}">Set up</a></div>`).join('')}</div>`;
  },
};
view.addEventListener('toggle', e => {
  const d = e.target.dataset || {};
  if (page !== Health) return;
  if (d.fold) Health.open[d.fold] = e.target.open;
  if (d.why) Health.why[d.why] = e.target.open;
}, true);

/* ───────── Live data ───────── */

const GROUPS = [['engine', 'Engine'], ['boost', 'Boost'], ['fuel', 'Fuel'], ['ignition', 'Ignition'], ['valve timing', 'Valve timing'],
  ['temperatures', 'Temperatures'], ['lubrication', 'Lubrication'], ['transmission', 'Transmission'], ['electrical', 'Electrical'], ['status', 'Status']];

function sparkPaths(hist) {
  const pts = hist.filter(x => x != null);
  if (pts.length < 2) return ['', ''];
  let lo = Math.min.apply(null, pts), hi = Math.max.apply(null, pts);
  if (hi - lo < 1e-9) { lo -= 1; hi += 1; }
  const W = 150, H = 34, pad = 4, n = pts.length;
  const xy = pts.map((p, i) => [(i / (n - 1)) * W, H - pad - ((p - lo) / (hi - lo)) * (H - pad * 2)]);
  const line = xy.map((p, i) => `${i ? 'L' : 'M'}${p[0].toFixed(1)} ${p[1].toFixed(1)}`).join('');
  return [line, `${line}L${W} ${H}L0 ${H}Z`];
}

const Live = {
  every: 2000,
  filter: '',
  all: false,
  shape: '',
  /* Over Bluetooth the whole list (100 KB and more for a big profile) is fetched once, in parts, and after
     that only the values (/api/live, a few KB); the small charts' history is kept here. */
  async overLink() {
    const key = this.all ? 'all' : 'some';
    if (!this.meta || this.metaKey !== key || Date.now() - this.metaAt > 120000) {
      const d = await getJSON(this.all ? '/api/signals' : '/api/signals?available=1');
      this.meta = d;
      this.metaKey = key;
      this.metaAt = Date.now();
      this.past = this.past || {};
      d.signals.forEach(x => { this.past[x.id] = this.past[x.id] || []; });
      return d;
    }
    const lv = await api('/api/live');
    if (this.liveProfile && lv.profile !== this.liveProfile) this.meta = null; /* another profile: the list again next time */
    this.liveProfile = lv.profile;
    const now = Date.now(), step = now - (this.pastAt || 0) >= 1900;
    if (step) this.pastAt = now;
    this.meta.signals.forEach(x => {
      const v = lv.v[x.id];
      x.v = v == null ? null : v;
      const h = this.past[x.id] || (this.past[x.id] = []);
      if (step) {
        h.push(x.v);
        if (h.length > 90) h.shift();
      }
      x.hist = h;
      if (x.v != null) {
        x.min = x.min == null ? x.v : Math.min(x.min, x.v);
        x.max = x.max == null ? x.v : Math.max(x.max, x.v);
      }
    });
    return this.meta;
  },
  enter() {
    guideDb();
    view.innerHTML = `<h1 class="page-title">Live data</h1>
      <p class="page-sub" id="lvSub"></p>
      <div class="actions" id="lvMark" hidden><button class="btn small" type="button" data-act="mark">Mark this moment</button><span class="muted" id="lvMarkSaid"></span></div>
      <div class="toolbar"><input class="field" id="lvFind" type="search" placeholder="Find a reading" aria-label="Find a reading" value="${esc(this.filter)}">
        <label class="check"><input type="checkbox" id="lvAll"${this.all ? ' checked' : ''}>Include readings this car does not report</label></div>
      <div id="lvBody"></div>`;
    this.shape = '';
    $('#lvFind').addEventListener('input', e => { this.filter = e.target.value.trim().toLowerCase(); this.shape = ''; this.tick(); });
    $('#lvAll').addEventListener('change', e => { this.all = e.target.checked; this.shape = ''; this.tick(); });
    this.tick();
  },
  async tick() {
    if (!S.st) return;
    let d;
    try {
      d = APP ? await this.overLink() : await api('/api/signals?hist=1');
    } catch (e) {
      const b = $('#lvBody');
      if (b && !this.shape) setHTML(b, `<div class="sheet empty"><h3>Readings did not arrive</h3>${esc(e.message)}</div>`);
      return;
    }
    const body = $('#lvBody');
    if (!body) return;
    const vs = S.st.vehicle.state, st = S.st.vehicle;
    const sub = vs === 'running' || vs === 'ignition_on'
      ? `Reading ${st.signals_live} values from the car, ${st.dongle ? 'as quickly as the OBD dongle lets it' : 'the fastest several times a second'}.${st.learning ? ` Still working out what this car answers (${st.learning} requests left to try).` : ''}`
      : 'The car is off, so nothing is being read. Values appear when the ignition is switched on.';
    $('#lvSub').textContent = sub;
    $('#lvMark').hidden = !S.st.trip.active;

    const q = this.filter;
    const list = d.signals.filter(s => (this.all || s.available) && (!q || s.name.toLowerCase().includes(q) || s.id.includes(q)));
    this.byId = Object.fromEntries(list.map(s => [s.id, s]));
    const shape = d.profile + '|' + S.imperial + '|' + list.map(s => s.id + (s.available ? '' : '!')).join(',');
    if (shape !== this.shape) {
      this.shape = shape;
      let html = '';
      const order = GROUPS.map(g => g[0]);
      const names = Object.fromEntries(GROUPS);
      const groups = {};
      // Readings imported by the hundred ("extended") go in one folded group of their own unless searched for.
      const more = [];
      list.forEach(s => {
        if (s.extended && !q) { more.push(s); return; }
        const g = order.includes(s.group) ? s.group : 'other';
        (groups[g] = groups[g] || []).push(s);
      });
      const row = s => `<div class="sig${s.available ? '' : ' na'}" data-id="${esc(s.id)}">
          <div class="name">${esc(s.name)}<span>${s.available ? esc(s.source) + (s.verified ? ' · confirmed on a real car' : '') : s.extended && S.st && S.st.dongle ? 'Needs a CANary device: an OBD dongle has no time for it' : 'Not reported by this car'}</span></div>
          <svg class="spark" viewBox="0 0 150 34" preserveAspectRatio="none" aria-hidden="true"><path class="fillp"/><path class="ln"/></svg>
          <div class="val"></div><button class="what-btn" data-explain="${esc(s.id)}" aria-label="What does ${esc(s.name)} mean?" title="What does this mean?">?</button></div>`;
      order.concat('other').forEach(g => {
        const rows = groups[g];
        if (!rows) return;
        html += `<h2 class="group-title">${names[g] || 'Other'}</h2><div class="sheet">` + rows.map(row).join('') + '</div>';
      });
      if (more.length) {
        html += `<details class="more-readings"${this.moreOpen ? ' open' : ''}><summary><h2 class="group-title">${more.length} more ${plural(more.length, 'reading')} this car reports</h2></summary>
          <p class="footnote">Recorded with every drive and asked for every minute or so. No check uses them yet; search finds them by name.</p><div class="sheet">${more.map(row).join('')}</div></details>`;
      }
      if (!list.length) html = `<div class="sheet empty"><h3>Nothing matches</h3>${q ? 'Try a shorter word, or include the readings this car does not report.' : 'No readings yet. They appear once CANary has identified the car.'}</div>`;
      body.innerHTML = html;
      body.onclick = e => {
        const b = e.target.closest('[data-explain]');
        if (b && this.byId[b.dataset.explain]) explainReading(this.byId[b.dataset.explain]);
      };
      const det = $('.more-readings', body);
      if (det) det.addEventListener('toggle', () => { this.moreOpen = det.open; });
    }
    const rows = {};
    $$('.sig', body).forEach(r => { rows[r.dataset.id] = r; });
    list.forEach(s => {
      const row = rows[s.id];
      if (!row) return;
      const p = s.available ? valParts(s.v, s.unit, s.dec) : null;
      setHTML($('.val', row), p ? `${esc(p.n)}${p.u ? `<small>${esc(p.u)}</small>` : ''}` : (s.available ? '<span class="idle">waiting</span>' : ''));
      const paths = s.hist && s.hist.length > 1 ? sparkPaths(s.hist) : ['', ''];
      const spark = $('.spark', row);
      $('.ln', spark).setAttribute('d', paths[0]);
      $('.fillp', spark).setAttribute('d', paths[1]);
      if (s.min != null) row.title = `Lowest ${val(s.min, s.unit, s.dec)}, highest ${val(s.max, s.unit, s.dec)} since the engine started`;
    });
  },
};

/* ───────── Trouble codes ───────── */

const Codes = {
  every: 5000,
  enter() {
    view.innerHTML = '<h1 class="page-title">Trouble codes</h1><div id="cdBody"></div>';
    this.tick();
  },
  async tick() {
    if (!S.st || (this.hold && Date.now() < this.hold)) return; /* a question or a result about clearing is showing */
    let d, db;
    try {
      [d, db] = await Promise.all([api('/api/dtcs'), dtcDb(), guideDb()]);
      if (d.codes.some(c => c.frame) && !this.names) {
        const s = await api('/api/signals');
        this.names = Object.fromEntries(s.signals.map(x => [x.id, x]));
      }
    } catch (e) {
      return;
    }
    const el = $('#cdBody');
    if (!el) return;
    const mods = d.modules.length;
    const readAt = known(d.read_at) ? ` Last read ${whenIn(d.read_at)}.` : '';
    let html = `<p class="page-sub">${d.read_at ? `CANary asks ${mods} control ${plural(mods, 'unit')} for stored faults at the start of every drive and every few minutes after.${readAt}` : 'Codes are read when the ignition is switched on.'}</p>`;
    html += `<div class="sheet mil ${d.mil ? 'on' : ''}">${lamp(d.mil ? 'warning' : d.read_at ? 'ok' : 'nodata')}<div><b>${d.mil ? 'The check engine light is on' : d.read_at ? 'The check engine light is off' : 'Not read yet'}</b>
      <span>${d.mil ? 'The engine computer has confirmed a fault that affects emissions.' : d.read_at ? 'The engine computer is not asking for attention.' : 'Switch the ignition on and CANary will read the codes.'}</span></div></div>`;
    if (d.codes.length) {
      const order = { stored: 0, permanent: 1, pending: 2 };
      const codes = d.codes.slice().sort((a, b) => (order[a.kind] || 0) - (order[b.kind] || 0) || a.code.localeCompare(b.code));
      html += `<h2 class="group-title">${codes.length} ${plural(codes.length, 'code')}</h2><div class="sheet">` + codes.map(c => {
        const t = dtcText(db, c.code);
        const kind = c.kind === 'pending' ? ['Pending', 'adv', 'Seen once. It becomes a stored code if it happens again.']
          : c.kind === 'permanent' ? ['Permanent', '', 'Stays until the car has re-tested itself and passed.']
            : ['Stored', 'warn', 'Confirmed by the control unit.'];
        const g = S.guide ? S.guide.code(c.code) : null;
        const more = g && (g.causes.length || g.check.length)
          ? `<details class="why"><summary>${icon('chev')}What does this mean?</summary>${g.causes.length ? `<div><div class="causes-title">Likely causes, most common first</div><ul class="causes">${g.causes.map(x => `<li>${esc(x)}</li>`).join('')}</ul></div>` : ''}${g.check.length ? `<div><div class="causes-title">What to check first</div><ol class="steps">${g.check.map(x => `<li>${esc(x)}</li>`).join('')}</ol></div>` : ''}${g.urgencyText ? `<p class="urgency u-${esc(g.urgency)}">${esc(g.urgencyText)}</p>` : ''}</details>`
          : g && g.fallback && !t.exact ? `<p class="footnote">${esc(g.fallback)}</p>` : '';
        const fr = c.frame ? Object.entries(c.frame).filter(([k, v]) => k !== 'code' && v != null) : [];
        const frame = fr.length ? `<details class="why"><summary>${icon('chev')}Conditions when it was stored</summary><dl class="kv frame">${fr.map(([k, v]) => {
          const s = (this.names || {})[k] || { name: k, unit: '', dec: 1 };
          return `<dt>${esc(s.name)}</dt><dd>${esc(val(v, s.unit, s.dec))}</dd>`;
        }).join('')}</dl></details>` : '';
        return `<div class="code">${lamp(c.kind === 'pending' ? 'advisory' : c.kind === 'permanent' ? 'nodata' : 'warning')}<div class="id">${esc(c.code)}</div>
          <div class="what">${esc(t.text)}${codeNote(db, c, kind[2])}${more}${frame}</div>${pill(kind[0], kind[1])}</div>`;
      }).join('') + '</div>';
    } else if (d.read_at) {
      html += `<div class="sheet empty" style="margin-top:14px"><h3>No trouble codes</h3>None of the ${mods} control ${plural(mods, 'unit')} CANary asked has a fault stored.</div>`;
    }
    if (d.read_at) html += `<p class="footnote">Asked: ${d.modules.map(esc).join(', ')}.</p>`;
    const clearable = d.codes.filter(c => c.kind !== 'permanent');
    if (window.CANARY_APP && clearable.length) {
      html += `<div class="section clear-codes"><h2>Clear codes</h2>
        <p>Only after the fault is fixed. Clearing erases what a mechanic needs to find the cause, turns the check engine light off until the fault comes back, and resets the car's emissions readiness, so it fails an inspection for the next few days of driving. Permanent codes stay until the car has re-tested itself.</p>
        <p class="muted">Switch the ignition on with the engine off. Glovebox notes it in the car's history.</p>
        <div class="actions" id="cdClear"><button class="btn small" type="button" data-act="codes-clear">Clear ${clearable.length} ${plural(clearable.length, 'code')}…</button></div></div>`;
    } else {
      html += `<p class="footnote">${window.CANARY_APP ? 'Codes can be cleared here once the car has stored one.' : 'CANary only reads. Codes can only be cleared from the Glovebox phone app, with the engine off, because clearing them also erases what a mechanic needs to find the cause.'}</p>`;
    }
    setHTML(el, html);
  },
  async clear(step) {
    const box = $('#cdClear');
    if (!box) return;
    this.hold = Date.now() + (step === 'ask' ? 60000 : 20000);
    if (step === 'ask') {
      box.innerHTML = `<div class="out">Clear the codes now? This can't be undone. <span class="actions" style="display:inline-flex;margin-left:8px"><button class="btn small danger" type="button" data-act="codes-clear-yes">Clear them</button><button class="btn small" type="button" data-act="codes-clear-no">Keep them</button></span></div>`;
      return;
    }
    box.innerHTML = '<div class="out">Clearing…</div>';
    try {
      const r = await api('/api/codes/clear', { body: { confirm: 'clear' }, timeout: 15000 });
      const n = (r.cleared || []).length;
      box.innerHTML = `<div class="out">Cleared${n ? ` ${r.cleared.map(esc).join(', ')}` : ''}. CANary reads the codes again to show what is left.</div>`;
    } catch (e) {
      box.innerHTML = `<div class="out">${esc(e.message || 'It did not work.')}</div>`;
    }
  },
};

/* ───────── Checking a car before buying it ───────── */

const UsedCar = {
  every: 5000,
  enter() {
    view.innerHTML = `<h1 class="page-title">Check a car</h1>
      <p class="page-sub">Plug CANary into a car you are thinking of buying and switch the ignition on (engine running is better). This page gathers what the car says about itself and points out what is worth asking about. It only reads.</p>
      <div id="ucBody"></div>`;
    this.tick();
  },
  async tick() {
    if (!S.st) return;
    let sig, d, t;
    try {
      [sig, d, t] = await Promise.all([api('/api/signals'), api('/api/dtcs'), api('/api/selftests').catch(() => null)]);
    } catch (e) {
      return;
    }
    const el = $('#ucBody');
    if (!el) return;
    const by = Object.fromEntries(sig.signals.map(s => [s.id, s]));
    const num = id => (by[id] && by[id].v != null && isFinite(by[id].v) ? by[id].v : null);
    const show = id => by[id] && num(id) != null ? val(num(id), by[id].unit, by[id].dec) : null;
    const st = S.st, vs = st.vehicle.state;
    const flags = [], fine = [];
    if (vs !== 'running' && vs !== 'ignition_on') flags.push(['nodata', 'The car is off', 'Switch the ignition on. With the engine running, more is read.']);
    const perm = d.codes.filter(c => c.kind === 'permanent'), stored = d.codes.filter(c => c.kind === 'stored'), pend = d.codes.filter(c => c.kind === 'pending');
    if (d.mil) flags.push(['warning', 'The check engine light is on', 'The engine computer has confirmed a fault. Ask what it is and whether it was looked at.']);
    if (num('mil_dist') > 0) flags.push(['advisory', `Driven ${show('mil_dist')} with the check engine light on`, 'Since the light last came on.']);
    if (perm.length) flags.push(['warning', `${perm.length} permanent ${plural(perm.length, 'code')}: ${perm.map(c => c.code).join(', ')}`, 'A permanent code stays after codes are cleared, until the car has re-tested itself and passed. Clearing codes does not hide it.']);
    if (stored.length) flags.push(['warning', `${stored.length} stored ${plural(stored.length, 'code')}: ${stored.map(c => c.code).join(', ')}`, 'See Trouble codes for what each one means.']);
    if (pend.length) flags.push(['advisory', `${pend.length} pending ${plural(pend.length, 'code')}: ${pend.map(c => c.code).join(', ')}`, 'Seen once; it becomes a stored code if it happens again.']);
    const clr = num('clr_dist'), warm = num('warmups');
    if (clr != null && (clr < 160 || (warm != null && warm < 10))) {
      flags.push(['warning', `Codes were cleared recently: ${show('clr_dist')} ago${warm != null ? `, ${warm} warm-ups` : ''}`,
        'Clearing codes (or disconnecting the battery) turns the light off and restarts the car\'s self-tests, so a fault can be present without a code for a while. Ask why they were cleared; an inspection station would see the self-tests as not ready.']);
    } else if (clr != null) {
      fine.push(`Codes last cleared ${show('clr_dist')} ago${warm != null ? ` (${warm} warm-ups)` : ''}: long enough for the self-tests to have run.`);
    }
    if (t && t.tests && t.tests.length) {
      const failed = t.tests.filter(x => !x.passed);
      if (failed.length) flags.push(['warning', `${failed.length} of the car's own self-tests failed`, failed.map(x => x.name).join(', ')]);
      else fine.push(`All ${t.tests.length} of the car's own self-tests passed.`);
    }
    const rest = t && t.battery ? t.battery.rest_v : null;
    if (rest != null && isFinite(rest) && rest < 12.3) flags.push(['advisory', `Battery at rest ${num(rest, 2)} V`, 'A healthy battery rests at 12.5 V or more.']);
    if (!d.codes.length && d.read_at) fine.push(`No trouble codes in the ${d.modules.length} control ${plural(d.modules.length, 'unit')} CANary asked.`);
    if (!d.mil && d.read_at) fine.push('The check engine light is off.');
    const odo = st.odometer_km != null ? dist(st.odometer_km) : null;
    let html = `<div class="sheet"><dl class="kv">
      <dt>VIN</dt><dd>${st.vehicle.vin ? esc(st.vehicle.vin) : 'Not read (some cars only give it with the ignition on)'}</dd>
      <dt>Odometer</dt><dd>${odo ? esc(odo) + ' <span class="muted">from the instrument cluster; compare it with the dash and the service records</span>' : 'Not read yet'}</dd>
      <dt>Battery</dt><dd>${st.battery_v != null ? num(st.battery_v, 2) + ' V' : 'Not measured'}</dd></dl></div>`;
    html += `<h2 class="group-title">${flags.filter(f => f[0] !== 'nodata').length ? 'Worth asking about' : 'Nothing that stands out'}</h2><div class="sheet">` +
      (flags.length ? flags.map(f => `<article class="finding open">${lamp(f[0])}<h3>${esc(f[1])}</h3><p class="say">${esc(f[2])}</p></article>`).join('')
        : '<div class="sheet empty"><h3>No red flags</h3>Nothing CANary can read suggests a hidden problem. A test drive and an inspection still matter.</div>') + '</div>';
    if (fine.length) html += `<h2 class="group-title">Looks fine</h2><div class="sheet"><ul class="causes">${fine.map(x => `<li>${esc(x)}</li>`).join('')}</ul></div>`;
    html += '<p class="footnote">Mileage tampering can\'t always be seen from the OBD port. A car that was clear of codes days ago tells you less than one driven for months since.</p>';
    setHTML(el, html);
  },
};

/* ───────── Trips ───────── */

function uploadPill(t, st) {
  if (t.uploaded_at > 0) return pill(t.raw ? 'Uploaded' : 'Uploaded, removed here', 'ok');
  if (st && st.sync.uploading === t.id && st.sync.up_total > 0) return pill(`Uploading ${Math.round(100 * st.sync.up_done / st.sync.up_total)}%`, 'adv');
  if (!t.raw) return pill('Summary only');
  if (st && st.sync.configured && st.sync.mode !== 'lubelogger') return pill('Waiting to upload');
  return pill('On this device');
}

const Trips = {
  every: 4000,
  enter() {
    view.innerHTML = '<h1 class="page-title">Trips</h1><p class="page-sub" id="trSub"></p><div id="trBody"></div>';
    this.tick();
  },
  async tick() {
    if (!S.st) return;
    let d;
    try {
      d = await api('/api/trips');
    } catch (e) {
      return;
    }
    const el = $('#trBody');
    if (!el) return;
    const st = S.st;
    $('#trSub').textContent = !st.storage.present
      ? 'No storage found. Drives are still checked, but nothing is recorded.'
      : !st.storage.logging ? 'Recording is switched off in the device settings.'
        : st.storage.kind === 'internal'
          ? 'No SD card, so drives are kept in CANary\'s own storage, which holds a few hours of driving. Raw data is removed as soon as Glovebox has received it; the summary stays.'
          : `Every drive is recorded to the SD card. Raw data is removed ${d.retention_days} ${plural(d.retention_days, 'day')} after Glovebox has received it; the summary stays.`;
    let html = '';
    if (st.trip.active) {
      html += `<div class="sheet"><a class="trip" href="#/trips/${encodeURIComponent(st.trip.id)}">${`<span class="lamp rec" role="img" aria-label="Recording"><i></i></span>`}
        <div class="when">Driving now<span>${st.trip.recording ? 'Recording' : 'Not recording'}, ${bytes(st.trip.bytes)}</span></div>
        <div class="num">${esc(dist(st.trip.distance_km, 1))}<span>distance</span></div><div class="num opt">${dur(st.trip.duration_s)}<span>so far</span></div><div class="num opt"></div>${pill('In progress', 'adv')}</a></div>`;
    }
    const trips = d.trips.filter(t => t.id !== d.active);
    if (trips.length) {
      html += `<h2 class="group-title">${trips.length} recorded ${plural(trips.length, 'drive')}</h2><div class="sheet">` + trips.map(t => {
        const sev = RANK[t.worst] ? t.worst : 'ok';
        return `<a class="trip" href="#/trips/${encodeURIComponent(t.id)}">${lamp(sev)}
          <div class="when">${esc(when(t.start))}<span>${t.findings ? `${t.findings} ${plural(t.findings, 'finding')}` : 'All checks passed'}<i class="only-narrow">, ${esc(dist(t.distance_km, 1))} in ${dur(t.duration_s)}</i></span></div>
          <div class="num opt">${esc(dist(t.distance_km, 1))}<span>distance</span></div><div class="num opt">${dur(t.duration_s)}<span>duration</span></div>
          <div class="num opt">${esc(val(t.max_speed, 'km/h', 0))}<span>top speed</span></div>${uploadPill(t, st)}</a>`;
      }).join('') + '</div>';
    } else if (!st.trip.active) {
      html += '<div class="sheet empty" style="margin-top:16px"><h3>No drives recorded yet</h3>A drive is saved once the engine has run for more than 20 seconds.</div>';
    }
    setHTML(el, html);
  },
};

/* Nice round axis steps. */
function niceStep(span, target) {
  const raw = span / target, mag = Math.pow(10, Math.floor(Math.log10(raw))), f = raw / mag;
  return (f < 1.5 ? 1 : f < 3 ? 2 : f < 7 ? 5 : 10) * mag;
}

const CHART_DEFAULT = ['speed', 'rpm', 'boost', 'coolant_temp', 'fuel_trim_b1', 'vbat'];

const Trip = {
  every: 0,
  id: null,
  sum: null,
  picked: null,
  series: [],
  async enter(id) {
    this.id = id;
    this.sum = null;
    this.series = [];
    view.innerHTML = `<a class="back" href="#/trips">${icon('chev')}Trips</a><div id="tdBody"><p class="muted" style="margin-top:16px">Loading the drive</p></div>`;
    const live = S.st && S.st.trip.active && S.st.trip.id === id;
    try {
      if (!S.meta) {
        const sig = await api('/api/signals');
        S.meta = Object.fromEntries(sig.signals.map(s => [s.id, s]));
      }
      await dtcDb();
      this.sum = live ? null : await api(`/api/trips/${encodeURIComponent(id)}`);
    } catch (e) {
      if (!live) {
        $('#tdBody').innerHTML = `<div class="sheet empty" style="margin-top:16px"><h3>That drive is not on the device</h3>${esc(e.message)}</div>`;
        return;
      }
    }
    if (this.id !== id) return;
    const have = this.sum ? Object.keys(this.sum.signals || {}).filter(k => this.sum.signals[k].n > 1) : Object.keys(S.meta).filter(k => S.meta[k].available);
    this.have = have;
    if (!this.picked) this.picked = CHART_DEFAULT.slice();
    this.render();
    this.load();
    if (live) this.every = 5000;
    else this.every = 0;
  },
  tick() {
    if (!this.sum) this.load();
  },
  render() {
    const s = this.sum, st = S.st, db = S.dtc || { codes: {}, patterns: [], ranges: [] };
    let html;
    if (s) {
      const avg = s.duration_s > 0 ? s.distance_km / (s.duration_s / 3600) : 0;
      const stats = [[dist(s.distance_km, 1), 'Distance'], [dur(s.duration_s), 'Duration'], [val(s.max_speed, 'km/h', 0), 'Top speed'], [val(avg, 'km/h', 0), 'Average speed']];
      /* economy first, the way Glovebox shows it; a drive too short for a meaningful figure just says how much fuel went */
      if (s.fuel_l > 0.05 && s.distance_km >= 1) stats.push([S.imperial ? num(s.distance_km * 0.621371 / (s.fuel_l * 0.2641721), 1) + ' mpg' : num(s.fuel_l / s.distance_km * 100, 1) + ' L/100 km', val(s.fuel_l, 'L', 1) + ' used']);
      else if (s.fuel_l > 0) stats.push([val(s.fuel_l, 'L', 1), 'Fuel used']);
      if (s.odo_end_km > 0) stats.push([dist(s.odo_end_km), 'Odometer']);
      html = `<h1 class="page-title">${esc(when(s.start))}</h1><p class="page-sub">${esc(s.vin || 'Unknown car')}, recorded with the ${esc((S.st && S.st.vehicle.profile.id === s.profile ? S.st.vehicle.profile.name : s.profile) || 'default')} profile.</p>
        <div class="stats" style="margin-top:16px">${stats.map(x => `<div><b>${esc(x[0])}</b>${x[1]}</div>`).join('')}</div>`;
      const bad = (s.findings || []).filter(m => RANK[m.status]).sort((a, b) => RANK[b.status] - RANK[a.status]);
      const ok = (s.findings || []).filter(m => m.status === 'ok');
      if (bad.length) {
        html += `<h2 class="group-title">Findings on this drive</h2><div class="sheet">${bad.map(m => `<article class="finding open">${lamp(m.status)}<h3>${esc(m.headline || m.title)}</h3>
          <div class="value">${esc(val(m.value, m.unit, m.dec))}</div><p class="say">${esc(say(m))}</p></article>`).join('')}</div>`;
      }
      if ((s.dtcs || []).length) {
        html += `<h2 class="group-title">Trouble codes during this drive</h2><div class="sheet">${s.dtcs.map(c => `<div class="code">${lamp(c.kind === 'pending' ? 'advisory' : 'warning')}<div class="id">${esc(c.code)}</div>
          <div class="what">${esc(dtcText(db, c.code).text)}${codeNote(db, c, '')}</div>${pill(c.kind === 'pending' ? 'Pending' : c.kind === 'permanent' ? 'Permanent' : 'Stored', c.kind === 'pending' ? 'adv' : 'warn')}</div>`).join('')}</div>`;
      }
      if (ok.length) {
        html += `<details class="fold"><summary>${icon('chev')}Passed <small>${ok.length} ${plural(ok.length, 'check')}</small></summary><div class="sheet">${ok.map(m => `<article class="finding compact wide">${lamp('ok')}<h3>${esc(m.title)}</h3><p class="say">${esc(say(m))}</p></article>`).join('')}</div></details>`;
      } else if (!bad.length) {
        html += '<p class="footnote">This drive was too short for any check to finish.</p>';
      }
    } else {
      html = `<h1 class="page-title">Driving now</h1><p class="page-sub">${st ? `${dur(st.trip.duration_s)} and ${dist(st.trip.distance_km, 1)} so far. The charts update as the drive goes on.` : ''}</p>`;
    }
    const raw = s ? !s.raw_deleted && s.bytes > 0 : true;
    html += '<h2 class="group-title">Recorded data</h2>';
    if (raw) {
      html += `<div class="sheet"><div class="chips" id="tdChips"></div><div id="tdCharts" class="charts"><p class="muted" style="padding:16px 18px">Loading charts</p></div>
        <div class="section-foot"><button class="btn small" type="button" data-dl="/api/trips/${encodeURIComponent(this.id)}/log" data-name="canary-drive-${esc(this.id)}.cnl">${icon('down')}Download the recording${s ? ` (${bytes(s.bytes)})` : ''}</button>
        ${s ? uploadPill({ id: s.id, uploaded_at: s.uploaded_at, raw: true }, st) : ''}</div></div>`;
    } else {
      html += `<div class="sheet empty"><h3>Raw data is no longer on the device</h3>It was removed after Glovebox received it${known(s.uploaded_at) ? ` on ${new Date(s.uploaded_at * 1000).toLocaleDateString(undefined, { day: 'numeric', month: 'long' })}` : ''}. The full recording is in Glovebox.</div>`;
    }
    $('#tdBody').innerHTML = html;
    this.chips();
  },
  /* The readings on the charts, each removable, and a list to add another from. */
  chips() {
    const el = $('#tdChips');
    if (!el) return;
    const name = id => (S.meta[id] ? S.meta[id].name : id);
    const shown = this.have.filter(id => this.picked.includes(id));
    const rest = this.have.filter(id => !this.picked.includes(id));
    const groups = {};
    rest.forEach(id => { const g = (S.meta[id] && S.meta[id].group) || 'other'; (groups[g] = groups[g] || []).push(id); });
    const label = Object.fromEntries(GROUPS);
    const opts = Object.keys(groups).map(g => `<optgroup label="${esc(label[g] || 'Other')}">${groups[g].map(id => `<option value="${esc(id)}">${esc(name(id))}</option>`).join('')}</optgroup>`).join('');
    el.innerHTML = shown.map(id => `<button class="chip" data-sig="${esc(id)}" aria-label="Remove ${esc(name(id))} from the charts">${esc(name(id))}<span aria-hidden="true">\u00D7</span></button>`).join('')
      + (rest.length ? `<select class="chip add" id="tdAdd" aria-label="Add a reading to the charts"><option value="">Add a reading</option>${opts}</select>` : '');
    el.onclick = e => {
      const b = e.target.closest('button.chip');
      if (!b) return;
      this.picked = this.picked.filter(id => id !== b.dataset.sig);
      this.chips();
      this.load();
    };
    const add = $('#tdAdd');
    if (add) {
      add.onchange = () => {
        if (!add.value) return;
        this.picked.push(add.value);
        this.chips();
        this.load();
      };
    }
  },
  async load() {
    const box = $('#tdCharts');
    if (!box) return;
    const want = this.have.filter(id => this.picked.includes(id));
    if (!want.length) {
      box.innerHTML = '<p class="muted" style="padding:16px 18px">Pick a reading above to chart it.</p>';
      return;
    }
    const points = Math.max(120, Math.min(600, Math.round(box.clientWidth / 1.5)));
    const id = this.id, out = [];
    try {
      for (let i = 0; i < want.length; i += 6) {
        const d = await api(`/api/trips/${encodeURIComponent(id)}/series?points=${points}&sig=${want.slice(i, i + 6).join(',')}`, { timeout: 20000 });
        d.series.forEach(s => out.push(s));
        this.duration = d.duration_s;
      }
    } catch (e) {
      if (this.id === id) box.innerHTML = `<p class="muted" style="padding:16px 18px">${esc(e.message)}</p>`;
      return;
    }
    if (this.id !== id) return;
    this.series = out.filter(s => s.found && s.t.length > 1);
    this.draw();
  },
  draw() {
    const box = $('#tdCharts');
    if (!box) return;
    if (!this.series.length) {
      box.innerHTML = '<p class="muted" style="padding:16px 18px">Nothing was recorded for those readings on this drive.</p>';
      return;
    }
    const W = Math.max(280, box.clientWidth - 36), H = 136, L = 46, top = 14, bot = 6, T = Math.max(this.duration || 1, 1);
    const x = t => L + (t / T) * (W - L);
    const tstep = niceStep(T / 60, Math.max(3, Math.floor((W - L) / 110))) * 60;
    box.innerHTML = this.series.map((s, k) => {
      const meta = S.meta[s.id] || { dec: 1 };
      const c0 = conv(0, s.unit, meta.dec), f = v => conv(v, s.unit, meta.dec).v;
      const lo = s.lo.map(f), hi = s.hi.map(f), v = s.v.map(f);
      let mn = Math.min.apply(null, lo), mx = Math.max.apply(null, hi);
      const flat = mx - mn < 1e-9;
      const step = flat ? 1 : niceStep(mx - mn, 3);
      const y0 = flat ? mn - 1 : Math.floor(mn / step) * step, y1 = flat ? mx + 1 : Math.ceil(mx / step) * step;
      const y = val_ => top + (1 - (val_ - y0) / (y1 - y0)) * (H - top - bot);
      const gap = (T / s.t.length) * 4;
      let line = '', band = '', seg = [];
      const flush = () => {
        if (seg.length > 1) {
          line += seg.map((i, j) => `${j ? 'L' : 'M'}${x(s.t[i]).toFixed(1)} ${y(v[i]).toFixed(1)}`).join('');
          band += seg.map((i, j) => `${j ? 'L' : 'M'}${x(s.t[i]).toFixed(1)} ${y(hi[i]).toFixed(1)}`).join('')
            + seg.slice().reverse().map(i => `L${x(s.t[i]).toFixed(1)} ${y(lo[i]).toFixed(1)}`).join('') + 'Z';
        }
        seg = [];
      };
      s.t.forEach((t, i) => {
        if (i && t - s.t[i - 1] > gap) flush();
        seg.push(i);
      });
      flush();
      let grid = '';
      const gdec = step >= 1 ? 0 : step >= 0.1 ? 1 : 2;
      for (let g = y0; g <= y1 + step * 1e-6; g += step) {
        grid += `<line class="grid" x1="${L}" x2="${W}" y1="${y(g).toFixed(1)}" y2="${y(g).toFixed(1)}"/><text x="${L - 8}" y="${(y(g) + 4).toFixed(1)}" text-anchor="end">${esc(num(g, gdec))}</text>`;
      }
      let axis = '';
      if (k === this.series.length - 1) {
        for (let t = 0; t <= T; t += tstep) axis += `<text x="${x(t).toFixed(1)}" y="${H + 14}" text-anchor="${x(t) > W - 24 ? 'end' : 'middle'}">${stopwatch(t)}</text>`;
      }
      const summary = flat ? `${num(mn, c0.dec)}${tight(c0.u) ? '' : ' '}${c0.u} throughout` : `${num(mn, c0.dec)} to ${num(mx, c0.dec)}${tight(c0.u) ? '' : ' '}${c0.u}`;
      return `<div class="chart" data-k="${k}"><div class="chart-head"><span>${esc(s.name)}</span><small data-sum="${esc(summary)}">${esc(summary)}</small></div>
        <svg viewBox="0 0 ${W} ${H + (axis ? 18 : 0)}" style="height:${H + (axis ? 18 : 0)}px" role="img" aria-label="${esc(s.name)} over the drive, ${esc(summary)}">
        ${grid}<path class="band" d="${band}"/><path class="line" d="${line}"/><line class="cross" y1="${top}" y2="${H - bot}" x1="0" x2="0" visibility="hidden"/>${axis}</svg></div>`;
    }).join('');
    const charts = $$('.chart', box);
    const move = e => {
      const r = $('svg', charts[0]).getBoundingClientRect();
      const t = Math.max(0, Math.min(T, ((e.clientX - r.left - L) / (r.width - L)) * T));
      charts.forEach((ch, k) => {
        const s = this.series[k], meta = S.meta[s.id] || { dec: 1 };
        let best = 0;
        for (let i = 1; i < s.t.length; i++) if (Math.abs(s.t[i] - t) < Math.abs(s.t[best] - t)) best = i;
        const cross = $('.cross', ch);
        cross.setAttribute('x1', x(s.t[best]).toFixed(1));
        cross.setAttribute('x2', x(s.t[best]).toFixed(1));
        cross.setAttribute('visibility', 'visible');
        $('small', ch).textContent = `${val(s.v[best], s.unit, meta.dec)} at ${stopwatch(s.t[best])}`;
      });
    };
    const leave = () => charts.forEach(ch => {
      $('.cross', ch).setAttribute('visibility', 'hidden');
      const sm = $('small', ch);
      sm.textContent = sm.dataset.sum;
    });
    box.onpointermove = move;
    box.onpointerdown = move;
    box.onpointerleave = leave;
  },
  leave() {
    this.id = null;
  },
};
let resizeTimer;
window.addEventListener('resize', () => {
  clearTimeout(resizeTimer);
  resizeTimer = setTimeout(() => { if (page === Trip && Trip.series.length) Trip.draw(); }, 150);
});

/* ───────── where the page runs: a browser on Wi-Fi, or inside the Glovebox app over Bluetooth ───────── */

const APP = !!window.CANARY_APP;
/* CANary's engine running inside the Glovebox app with an OBD dongle: no device, so no Wi-Fi, power, storage or updates */
const ON_PHONE = !!window.CANARY_APP_ENGINE;
const PART = 48 * 1024; /* the phone link carries one 64 KB message: big answers come in parts this size */

/* What the Glovebox app around the page can do for it (saving files, opening links, fetching from GitHub). */
const Phone = {
  can(f) { return APP && Array.isArray(window.CANARY_APP_FEATURES) && window.CANARY_APP_FEATURES.indexOf(f) >= 0; },
  async call(kind, args) {
    const ios = window.webkit && window.webkit.messageHandlers && window.webkit.messageHandlers.canary;
    if (ios) return ios.postMessage(Object.assign({ kind }, args || {}));
    if (window.CanaryBridge && window.CanaryBridge.call) return JSON.parse(window.CanaryBridge.call(kind, JSON.stringify(args || {})));
    throw new Error('That needs a newer version of the Glovebox app.');
  },
};

/* A link out of the device's pages: a new tab in a browser; in the app, the phone's browser. */
function openOutside(url) {
  if (!APP) {
    window.open(url, '_blank', 'noopener');
  } else if (Phone.can('open')) {
    Phone.call('open', { url }).catch(() => {});
  } else {
    toast(`Open ${url} in your browser`, true);
  }
}
document.addEventListener('click', e => {
  const a = e.target.closest('a[data-outside]');
  if (!a) return;
  e.preventDefault();
  openOutside(a.href);
});

async function fetchPart(path, off, len) {
  const sep = path.indexOf('?') >= 0 ? '&' : '?';
  const ctl = new AbortController();
  const timer = setTimeout(() => ctl.abort(), 40000);
  let res;
  try {
    res = await fetch(`${path}${sep}offset=${off}&length=${len}`, { cache: 'no-store', signal: ctl.signal });
  } catch (e) {
    const slow = e.name === 'AbortError';
    throw Object.assign(new Error(slow ? 'CANary stopped answering part way. Try again.' : 'Lost the connection to CANary.'), { slow });
  } finally {
    clearTimeout(timer);
  }
  if (!res.ok) {
    let msg = '';
    try { msg = (await res.json()).error; } catch (e) { /* not JSON */ }
    const err = new Error(msg || `CANary answered with an error (${res.status})`);
    err.status = res.status;
    throw err;
  }
  const m = /total=(\d+)/.exec(res.headers.get('Content-Type') || '');
  const total = +(res.headers.get('X-Canary-Total') || (m && m[1]) || 0);
  return { bytes: new Uint8Array(await res.arrayBuffer()), total };
}

const pause = ms => new Promise(r => setTimeout(r, ms));

/* No answer at all, rather than CANary saying no: the connection is gone or busy, and comes back by itself. */
const lostTouch = err => !err.status || err.status === 503 || err.status === 504;

/* The same part again after a drop: the app connects again by itself, usually within seconds. On a link so slow
   that a part takes too long, less at once. */
async function fetchPartSurely(path, off, len) {
  for (let tries = 0; ; tries++) {
    try {
      return Object.assign(await fetchPart(path, off, len), { asked: len });
    } catch (err) {
      if (!lostTouch(err) || tries >= 7) throw err;
      if (err.slow) len = Math.max(6 * 1024, len >> 1);
      await pause(1000 + 1000 * tries);
    }
  }
}

/* A whole answer, in parts when the page runs over Bluetooth. onPart(gotBytes, totalBytes) reports progress. */
async function fetchAll(path, onPart) {
  if (!APP) {
    const res = await fetch(path, { cache: 'no-store' });
    if (!res.ok) {
      let msg = '';
      try { msg = (await res.json()).error; } catch (e) { /* not JSON */ }
      throw new Error(msg || `CANary answered with an error (${res.status})`);
    }
    return new Uint8Array(await res.arrayBuffer());
  }
  const parts = [];
  let got = 0, size = 0, again = 0, part = PART;
  for (;;) {
    const p = await fetchPartSurely(path, got, part);
    part = p.asked;
    if (got && p.total && size && p.total !== size && again < 3) {
      /* CANary made the answer anew in between (it restarted, or the pause was long): halves of two don't fit */
      parts.length = got = 0;
      again++;
      continue;
    }
    size = p.total;
    parts.push(p.bytes);
    got += p.bytes.length;
    if (onPart) onPart(got, p.total);
    if (p.bytes.length < part || (size && got >= size)) break;
  }
  const all = new Uint8Array(got);
  let at = 0;
  parts.forEach(x => { all.set(x, at); at += x.length; });
  return all;
}

const utf8 = bytes => new TextDecoder().decode(bytes);
async function getJSON(path, onPart) { return JSON.parse(utf8(await fetchAll(path, onPart))); }

function base64(bytes) {
  let s = '';
  for (let i = 0; i < bytes.length; i += 0x8000) s += String.fromCharCode.apply(null, bytes.subarray(i, i + 0x8000));
  return btoa(s);
}

function stamp() {
  const d = new Date();
  return `${d.getFullYear()}${String(d.getMonth() + 1).padStart(2, '0')}${String(d.getDate()).padStart(2, '0')}`;
}

/* Saves what the device serves at path as a file named name. In a browser that is an ordinary download;
   in the app the page fetches it in parts and hands it to the phone to save or share. */
async function saveFile(path, name, onPart) {
  if (!APP) {
    const a = document.createElement('a');
    a.href = path;
    a.setAttribute('download', name);
    document.body.appendChild(a);
    a.click();
    a.remove();
    return 'Download started';
  }
  if (!Phone.can('save')) throw new Error('Saving files from here needs a newer Glovebox app. Or open CANary’s page over Wi-Fi in a browser.');
  const bytes = await fetchAll(path, onPart);
  const r = await Phone.call('save', { name, mime: /\.json$/.test(name) ? 'application/json' : 'text/plain', data: base64(bytes) });
  if (r && r.cancelled) return ''; /* the person closed the share sheet */
  if (!r || r.ok === false) throw new Error((r && r.error) || 'The phone could not save it.');
  return r.where ? `Saved to ${r.where}` : 'Saved';
}

/* A Download button: data-dl is what to fetch, data-name the file's name; it shows how far along it is. */
async function downloadButton(b) {
  if (b.dataset.busy) return;
  b.dataset.busy = '1';
  const label = b.innerHTML;
  const name = b.dataset.name.replace('{date}', stamp());
  try {
    const said = await saveFile(b.dataset.dl, name, (got, total) => {
      b.textContent = total ? `Fetching ${Math.min(99, Math.round(100 * got / total))}%` : `Fetching ${bytes(got)}`;
    });
    if (said) toast(said);
  } catch (err) {
    toast(err.message, true);
  } finally {
    b.innerHTML = label;
    delete b.dataset.busy;
  }
}

/* ───────── Settings: one short list, a page behind each row ───────── */

const WHY_AWAKE = {
  'sleep is turned off': 'Sleep is switched off',
  'this board cannot measure battery voltage': 'This hardware cannot measure battery voltage, so it stays awake',
  'running from USB power': 'Running from USB power',
  'vehicle is awake': 'The car is awake',
  'vehicle just turned off': 'The car has just been switched off',
  'battery is low': 'The battery is low, so CANary sleeps at once',
  'waiting before sleep': 'The car is off; staying up a few minutes to sync',
  'upload in progress': 'Finishing an upload first',
  'web interface in use': 'Staying awake while this page is open',
  'getting the last drive ready': 'Getting the last drive ready to send',
  'a phone is collecting drives': 'A phone is collecting the drives',
  'installing a firmware update': 'Installing a firmware update',
  'vehicle off': 'The car is off',
};
const signalWord = rssi => (rssi >= -60 ? 'strong signal' : rssi >= -72 ? 'good signal' : rssi >= -82 ? 'weak signal' : 'very weak signal');

async function saveConfig(patch, done) {
  try {
    const d = await api('/api/config', { body: patch });
    S.cfg = d.config;
    S.profiles = d.profiles;
    S.activeProfile = d.active_profile;
    toast(done || 'Saved');
    return true;
  } catch (e) {
    toast(e.message, true);
    return false;
  }
}

/* An (i) that opens technical detail for whoever wants it. */
const infoBtn = id => `<button class="info-btn" type="button" data-tech="${id}" aria-expanded="false" aria-label="Technical details">i</button>`;
const tech = (id, html) => `<div class="tech" id="tech-${id}" hidden>${html}</div>`;

const dotOf = tone => `<i class="sdot ${tone || 'idle'}"></i>`;
function navRow(href, ico, title, value, tone) {
  return `<a class="nav-row" href="${href}"><span class="ico-chip">${icon(ico)}</span><span class="nr-text"><b>${esc(title)}</b>
    ${value != null ? `<span>${tone ? dotOf(tone) : ''}${esc(value)}</span>` : ''}</span>${icon('chev', 'nr-chev')}</a>`;
}
const group = (label, rows) => `${label ? `<h2 class="set-label">${esc(label)}</h2>` : ''}<div class="sheet set-card">${rows.join('')}</div>`;
const notice = (href, tone, text) => `<a class="notice ${tone}" href="${href}">${icon(tone === 'bad' ? 'warn' : 'info')}<span>${esc(text)}</span>${icon('chev')}</a>`;
const subHead = (title, sub) => `<a class="back" href="#/device">${icon('chev')}Settings</a><h1 class="page-title">${esc(title)}</h1>${sub ? `<p class="page-sub">${sub}</p>` : ''}`;
function toggleRow(name, title, sub, on) {
  return `<label class="set-row toggle"><span class="nr-text"><b>${esc(title)}</b>${sub ? `<span>${esc(sub)}</span>` : ''}</span>
    <input type="checkbox" class="switch" data-set="${name}"${on ? ' checked' : ''}></label>`;
}
const infoRow = (label, value, tone, id) => `<div class="set-row info"><span>${esc(label)}</span><b${id ? ` id="${id}"` : ''}>${tone ? dotOf(tone) : ''}${esc(value)}</b></div>`;

const SETTINGS_PAGES = ['wifi', 'glovebox', 'phone', 'vehicle', 'power', 'storage', 'security', 'update', 'support', 'test', 'tools', 'activity', 'about'];

const Device = {
  every: 4000,
  sub: '',
  async enter(sub) {
    this.sub = SETTINGS_PAGES.indexOf(sub) >= 0 ? sub : '';
    view.innerHTML = '<h1 class="page-title">Settings</h1><p class="muted" style="margin-top:12px" id="dvLoading">Loading settings</p>';
    try {
      const [d, link, upd] = await Promise.all([api('/api/config'), api('/api/link').catch(() => null), api('/api/update').catch(() => null)]);
      S.cfg = d.config;
      S.profiles = d.profiles;
      S.activeProfile = d.active_profile;
      S.link = link;
      S.upd = upd;
    } catch (e) {
      const el = $('#dvLoading');
      if (el) el.textContent = e.message;
      return;
    }
    if (page !== Device) return;
    this.draw();
  },
  draw() {
    const fn = this.sub ? Pages[this.sub] : null;
    view.innerHTML = fn ? fn.html() : this.home();
    if (fn && fn.after) fn.after();
    this.live(S.st);
  },
  onStatus(st) { this.live(st); },
  async tick() {
    const fn = this.sub ? Pages[this.sub] : null;
    if (fn && fn.tick) fn.tick();
    else if (!this.sub) setHTML($('#setHome'), this.homeBody());
  },
  leave() { if (Pages.update.poll) clearTimeout(Pages.update.poll); },
  live(st) {
    const fn = this.sub ? Pages[this.sub] : null;
    if (st && fn && fn.live) fn.live(st);
  },
  home() {
    return `<h1 class="page-title">Settings</h1><div id="setHome">${this.homeBody()}</div>`;
  },
  homeBody() {
    const st = S.st, c = S.cfg;
    if (!st || !c) return '';
    const n = st.net, sy = st.sync, sd = st.storage;
    const phones = S.link ? S.link.phones : st.phones || 0;
    const upd = S.upd;
    let out = '';
    /* what needs doing, first and only when it does */
    if (sy.configured && sy.last_error && !sy.busy) out += notice('#/device/glovebox', 'bad', `Glovebox: ${sy.last_error}`);
    if (!ON_PHONE && upd && upd.newer && upd.latest) out += notice('#/device/update', 'info', `${upd.latest.name || 'A new version'} is available`);
    if (!ON_PHONE && !c.wifi.networks.length && !phones && !n.connected) out += notice('#/device/wifi', 'busy', 'Add your home Wi-Fi, or pair the Glovebox app, so drives reach Glovebox.');
    if (ON_PHONE) { /* nothing about storage: the app keeps the drives */ } else if (!sd.present) out += notice('#/device/storage', 'bad', 'No storage: drives are checked but not recorded.');
    else if (sd.total && sd.free / sd.total < 0.05) out += notice('#/device/storage', 'busy', `Storage nearly full: ${bytes(sd.free)} left.`);
    if (st.debug && st.debug.on) out += notice('#/device/support', 'info', 'Debug mode is on.');
    if (st.report && st.report.running) out += notice('#/device/test', 'info', 'Testing the car for a profile. Keep the ignition on.');

    const wifi = n.connected && !n.via_phone ? [`Connected to ${n.ssid}`, 'good'] : n.ap_active ? [`Own network on: ${n.ap_ssid}`, 'busy']
      : c.wifi.networks.length ? [`${c.wifi.networks.length} saved; none in range`, 'idle'] : ['Add your home Wi-Fi', 'busy'];
    let gb;
    const ph = st.phone || {};
    const wait = ph.waiting ? `${ph.waiting} ${plural(ph.waiting, 'drive')} waiting` : 'every drive collected';
    if (!sy.configured) gb = phones ? [`Through the phone app: ${wait}`, ph.waiting ? 'busy' : 'good'] : ['Not set up', 'busy'];
    else if (sy.busy) gb = [sy.up_total > 0 ? `Uploading ${Math.round(100 * sy.up_done / sy.up_total)}%` : 'Syncing now', 'busy'];
    else if (sy.last_error) gb = ['The last sync failed', 'bad'];
    else if (known(sy.last_ok)) gb = [`Synced ${ago(sy.last_ok)}${sy.pending_trips ? `, ${sy.pending_trips} ${plural(sy.pending_trips, 'drive')} waiting` : ''}`, 'good'];
    else gb = ['Not synced yet', 'idle'];
    const prof = (S.profiles.find(p => p.id === S.activeProfile) || {}).name || st.vehicle.profile.name;
    const sleep = c.power.sleep_enabled ? `Sleeps ${Math.round(c.power.sleep_delay_s / 60)} min after the engine stops` : 'Never sleeps';
    const store = sd.present ? `${sd.kind === 'internal' ? 'Own storage' : 'SD card'}, ${bytes(sd.free)} free, ${st.trip.count} ${plural(st.trip.count, 'drive')}` : 'No storage';
    const upText = upd && upd.newer && upd.latest ? [`${upd.latest.version} is available`, 'busy']
      : [`Version ${st.device.fw}${upd && upd.checked_at && upd.latest ? ', up to date' : ''}`, upd && upd.checked_at && upd.latest ? 'good' : null];
    const test = st.report && st.report.running ? ['Running now', 'busy'] : st.report && st.report.ready ? ['A report is ready to download', 'good'] : ['Find everything this car reports', null];
    if (!ON_PHONE) out += group('Connections', [
      navRow('#/device/wifi', 'wifi', 'Wi-Fi', wifi[0], wifi[1]),
      navRow('#/device/glovebox', 'cloud', 'Glovebox', gb[0], gb[1]),
      navRow('#/device/phone', 'phone', 'Phone app', ph.collecting ? `Connected to ${ph.name || 'a phone'}` : phones ? `${phones} ${plural(phones, 'phone')} paired` : 'No phone paired', phones ? 'good' : 'idle'),
    ]);
    out += group('This car', [
      navRow('#/device/vehicle', 'car', 'Vehicle', `${prof}${c.tuned ? ', tuned' : ''}`, st.vehicle.vin ? 'good' : 'idle'),
      `<label class="nav-row select-row"><span class="ico-chip">${icon('units')}</span><span class="nr-text"><b>Units</b><span>${c.units_imperial ? 'Miles, °F and psi' : 'Kilometres, °C and kPa'}</span></span>${icon('updown', 'nr-chev')}
        <select data-set="units" aria-label="Units"><option value="1"${c.units_imperial ? ' selected' : ''}>Miles, °F and psi</option><option value="0"${c.units_imperial ? '' : ' selected'}>Kilometres, °C and kPa</option></select></label>`,
    ]);
    if (!ON_PHONE) out += group('This device', [
      navRow('#/device/power', 'power', 'Power and sleep', sleep, c.power.sleep_enabled ? null : 'busy'),
      navRow('#/device/storage', 'card', 'Storage', store, sd.present ? null : 'bad'),
      navRow('#/device/security', 'lock', 'Name and password', `${c.device_name}, ${c.ui_password_set ? 'password set' : 'no password'}`),
      navRow('#/device/update', 'update', 'Update CANary', upText[0], upText[1]),
    ]);
    out += group('Help', [
      navRow('#/device/support', 'help', 'Help and support', 'Files to send when something is wrong'),
      navRow('#/device/test', 'test', 'Test this car for a profile', test[0], test[1]),
      navRow('#/device/tools', 'tools', 'Tools for profile makers', 'Ask a control unit, search identifiers'),
      navRow('#/device/activity', 'log', 'Activity', 'What CANary has been doing'),
      navRow('#/device/about', 'info', 'About this CANary', `Firmware ${st.device.fw}, running ${dur(st.device.uptime_s)}`),
    ]);
    out += `<p class="set-foot">CANary ${esc(st.device.fw)} · <a href="https://github.com/au12/CANary" data-outside>github.com/au12/CANary</a></p>`;
    return out;
  },
};

/* The pages behind the rows. Each gives its HTML; live() follows the device's state while it is open. */
const Pages = {
  wifi: {
    html() {
      const w = S.cfg.wifi;
      const nets = w.networks.map((nw, i) => `<div class="set-row"><span class="nr-text"><b>${esc(nw.ssid)}</b></span><button class="btn small" data-act="wifi-remove" data-i="${i}">Remove</button></div>`).join('');
      return `${subHead('Wi-Fi', 'CANary joins your home Wi-Fi when the car is parked, to sync and to check for updates. Without it, the Glovebox app carries the drives over Bluetooth.')}
        <div class="sheet set-card"><div class="set-row state" id="pgWifiState"></div></div>
        <h2 class="set-label">Saved networks</h2><div class="sheet set-card">${nets || '<div class="set-row"><span class="muted">None yet.</span></div>'}</div>
        ${w.networks.length >= 4 ? '<p class="footnote">Four networks is the limit. Remove one to add another.</p>' : `<h2 class="set-label">Add a network</h2><div class="sheet set-card"><form class="form pad" data-form="wifi-add">
          <label>Network name<input class="field" name="ssid" required maxlength="32" autocomplete="off" autocapitalize="none" spellcheck="false"></label>
          <label>Password<input class="field" name="pass" type="password" maxlength="64" autocomplete="off"><small>Leave empty for an open network.</small></label>
          <div class="actions"><button class="btn primary">Add network</button><button class="btn" type="button" data-act="wifi-scan">Show networks in range</button></div>
          <div id="dvScan"></div></form></div>`}
        <h2 class="set-label">CANary’s own network</h2><div class="sheet set-card"><form class="form pad" data-form="ap">
          <p class="muted">When no saved network is in range, CANary starts its own so you can always reach this page. Pressing the button on the device does the same for 15 minutes.</p>
          <label>When to run it<select class="field" name="ap_mode" data-set="ap_mode"><option value="0"${w.ap_mode ? '' : ' selected'}>Only when no saved network is in range</option><option value="1"${w.ap_mode ? ' selected' : ''}>Always</option></select></label>
          <label>Its password<input class="field" name="ap_pass" type="password" minlength="8" maxlength="63" autocomplete="off" placeholder="${w.ap_pass_set ? 'Unchanged' : 'None set'}"><small>At least 8 characters. The default is canary-setup.</small></label>
          <div class="actions"><button class="btn primary">Change the password</button><button class="btn" type="button" data-act="ap-on">Turn it on for 15 minutes</button></div>
        </form></div>`;
    },
    live(st) {
      const n = st.net;
      setHTML($('#pgWifiState'), n.connected && !n.via_phone
        ? `${lamp('ok')}<div><b>Connected to ${esc(n.ssid)}</b><span>Address ${esc(n.ip)}, ${signalWord(n.rssi)}. Also reachable as canary.local.</span></div>`
        : `${lamp('nodata')}<div><b>Not connected to Wi-Fi</b><span>${n.ap_active ? `CANary’s own network, ${esc(n.ap_ssid)}, is on.` : n.via_phone ? 'Drives go through the phone app for now.' : 'Looking for a saved network.'}</span></div>`);
    },
  },

  glovebox: {
    html() {
      const g = S.cfg.glovebox;
      return `${subHead('Glovebox', 'Glovebox keeps the odometer up to date and turns your drives into a weekly report.')}
        <div class="sheet set-card"><div class="set-row state" id="pgSyncState"></div>
          <div class="set-row"><span class="muted">The easy way is the Glovebox app: once a phone is paired, it brings the drives to Glovebox by itself. Below is for sending them over Wi-Fi as well.</span></div></div>
        <h2 class="set-label">Without the app</h2><div class="sheet set-card"><form class="form pad" data-form="glovebox">
          <label>Glovebox address<input class="field" name="url" type="url" inputmode="url" placeholder="http://192.168.1.10:8080" value="${esc(g.url)}" autocapitalize="none" spellcheck="false"></label>
          <label>API key<input class="field" name="api_key" type="password" autocomplete="off" placeholder="${g.api_key_set ? 'Saved. Type to replace it' : 'Paste the key'}"><small>Glovebox makes one on the car’s CANary page. Leave it empty if your Glovebox has no sign-in.</small></label>
          <div class="row">
            <label>Vehicle number<input class="field" name="vehicle_id" type="number" min="1" inputmode="numeric" value="${g.vehicle_id || ''}"><small>On the same page in Glovebox. It goes by the VIN, so this is only needed for a car that gives none, for LubeLogger and for a Glovebox before 0.14.</small></label>
            <label>Odometer unit<select class="field" name="odometer_unit"><option value="mi"${g.odometer_unit === 'km' ? '' : ' selected'}>Miles</option><option value="km"${g.odometer_unit === 'km' ? ' selected' : ''}>Kilometres</option></select><small>For a plain LubeLogger server.</small></label>
          </div>
          <label>Odometer correction<input class="field" name="odometer_offset" type="number" step="0.1" value="${g.odometer_offset || 0}"><small>Added to readings sent to a plain LubeLogger server, for a car whose instrument cluster was replaced. With Glovebox, set it on the car’s CANary page.</small></label>
          <div class="actions"><button class="btn primary">Save and sync</button><button class="btn" type="button" data-act="sync">Sync now</button>${g.api_key_set ? '<button class="btn" type="button" data-act="key-clear">Forget the API key</button>' : ''}</div>
        </form></div>
        <div class="sheet set-card">${toggleRow('upload_logs', 'Upload recorded drives', 'For the weekly report. Off: only the odometer is sent.', g.upload_logs)}</div>`;
    },
    live(st) {
      const sy = st.sync;
      let head, text, l = 'ok';
      if (!sy.configured && st.phones) { head = 'Through the phone app'; text = 'The Glovebox app collects the drives over Bluetooth and delivers them. Nothing has to be filled in here.'
        + (st.phone && st.phone.waiting ? ` ${st.phone.waiting} ${plural(st.phone.waiting, 'drive')} waiting for the phone.` : ' The phone has every drive.'); }
      else if (!sy.configured) { l = 'nodata'; head = 'Not connected'; text = 'Pair the Glovebox app, or enter its address below.'; }
      else if (sy.busy) { l = 'nodata'; head = sy.up_total > 0 ? `Uploading a drive, ${Math.round(100 * sy.up_done / sy.up_total)}%` : 'Syncing now'; text = `${sy.pending_trips} ${plural(sy.pending_trips, 'drive')} waiting.`; }
      else if (sy.last_error) { l = 'warning'; head = 'The last sync failed'; text = sy.last_error; }
      else if (known(sy.last_ok)) {
        head = sy.mode === 'lubelogger' ? 'Connected, odometer only' : 'Connected';
        text = `Last synced ${whenIn(sy.last_ok)}.` + (sy.odometer_sent_km != null ? ` Odometer sent: ${dist(sy.odometer_sent_km)}.` : '')
          + (sy.mode === 'lubelogger' ? ' This server takes no drive data, so only the odometer is sent.' : sy.pending_trips ? ` ${sy.pending_trips} ${plural(sy.pending_trips, 'drive')} waiting to upload.` : ' Every drive has been uploaded.');
      } else { l = 'nodata'; head = 'Not synced yet'; text = st.net.connected ? 'CANary syncs within a minute of joining Wi-Fi.' : 'CANary syncs when it joins Wi-Fi, or through the phone app.'; }
      setHTML($('#pgSyncState'), `${lamp(l)}<div><b>${esc(head)}</b><span>${esc(text)}</span></div>`);
    },
  },

  phone: {
    html() {
      return `${subHead('Phone app', 'The Glovebox app connects to CANary over Bluetooth in the car: live readings and codes on the phone, and it collects your drives and brings them to Glovebox. One phone at a time: the first to connect has CANary for the drive.')}
        <div class="sheet set-card"><div class="set-row state" id="pgSeat"></div></div>
        <div class="sheet set-card"><div class="set-row block" id="pgLink"><span class="muted">Loading</span></div></div>
        <p class="footnote">Pair from the app: Settings, then CANary. The first phone needs no code. After that, a phone signed in to Glovebox gets the code from Glovebox by itself, or you type the code shown here.</p>
        <div id="pgSessions"></div>
        <div class="sheet set-card"><div class="set-row"><span class="nr-text"><b>Start over</b><span>A new code, and every paired phone has to pair again.</span></span><button class="btn small" type="button" data-act="link-new">New code</button></div></div>`;
    },
    after() { Pages.phone.load(); },
    tick() { Pages.phone.load(); },
    /* the phone that has CANary */
    seat(d) {
      const s = d.seat || {}, who = s.phone || 'A phone';
      if (!s.taken) return `${lamp('nodata')}<div><b>No phone has CANary</b><span>The first one to connect gets it.</span></div>`;
      if (!s.connected) return `${lamp('advisory')}<div><b>${esc(who)} just dropped out</b><span>Its place is kept for a minute, then another phone can step in.</span></div>`;
      return `${lamp('ok')}<div><b>${esc(who)} has CANary</b><span>For ${dur(s.since_s)}. Another phone can step in when this one has been gone for a minute, or take over with “Use this phone instead” in its app.</span></div>`;
    },
    /* the last connections, with why each ended in words */
    sessions(d) {
      const why = { 8: 'out of range', 19: 'the app let go', 21: 'CANary went to sleep', 22: 'CANary hung up', 5: 'pairing failed', 6: 'the phone or CANary lost the pairing', 34: 'the phone stopped answering', 62: 'could not connect' };
      const list = (d.sessions || []).slice(0, 6);
      if (!list.length) return '';
      return `<h2 class="set-label">Last connections</h2><div class="sheet set-card">${list.map(x => `<div class="set-row info"><span>${esc(x.phone || (x.stage > 1 ? 'A phone' : 'Did not sign in'))}<small class="muted"> ${known(x.at) ? esc(whenIn(x.at)) : ''}</small></span><b>${x.stage === 4 ? 'another phone had CANary' : x.reason ? `${dur(x.secs)}, ${esc(why[x.reason] || `ended (${x.reason})`)}` : `connected, ${dur(x.secs)}`}</b></div>`).join('')}</div>`;
    },
    async load() {
      try {
        const d = await api('/api/link');
        S.link = d;
        setHTML($('#pgSeat'), this.seat(d));
        setHTML($('#pgLink'), `<span class="muted">Pairing code</span><p class="pair-code" aria-label="Pairing code">${esc(d.code.slice(0, 3))} ${esc(d.code.slice(3))}</p>
          <span class="muted">${d.phones ? `${d.phones} ${plural(d.phones, 'phone')} paired.` : d.open_setup ? 'No phone paired yet. The first phone pairs without this code.' : 'No phone paired yet.'}</span>`);
        setHTML($('#pgSessions'), this.sessions(d));
      } catch (e) {
        setHTML($('#pgLink'), `<span class="muted">${esc(e.message)}</span>`);
      }
    },
  },

  vehicle: {
    html() {
      const cur = S.cfg.vehicle.profile;
      const autoName = (S.profiles.find(p => p.id === S.activeProfile) || {}).name || S.activeProfile;
      const opts = [`<option value="auto"${cur === 'auto' ? ' selected' : ''}>Choose from the VIN${cur === 'auto' ? ` (now ${esc(autoName)})` : ''}</option>`]
        .concat(S.profiles.map(p => `<option value="${esc(p.id)}"${cur === p.id ? ' selected' : ''}>${esc(p.name)}</option>`));
      return `${subHead('Vehicle', 'A profile tells CANary what this car can report beyond the standard data, and which checks to run.')}
        <div class="sheet set-card" id="pgCar"></div>
        <div class="sheet set-card"><div class="set-row"><span class="nr-text"><b>Look for the car now</b><span>When the ignition is on but CANary has not noticed.</span></span><button class="btn small" data-act="wake">Look</button></div></div>
        <h2 class="set-label">Profile</h2><div class="sheet set-card"><div class="form pad">
          <label>Vehicle profile<select class="field" data-set="profile">${opts.join('')}</select><small>Picked from the VIN. Choose one yourself only if the pick is wrong. No profile for your car? <a href="#/device/test">Test it for one</a>.</small></label></div>
          ${toggleRow('tuned', 'The engine has a tune', 'Checks on what a tune raises on purpose (boost, ignition timing, knock) allow for it.', S.cfg.tuned)}</div>`;
    },
    live(st) {
      const v = st.vehicle;
      setHTML($('#pgCar'), [
        infoRow('Car', CAR_STATE[v.state] || v.state, v.state === 'running' ? 'good' : v.state === 'ignition_on' ? 'busy' : null),
        infoRow('VIN', v.vin || (v.unsure ? 'CANary was unplugged. It reads the VIN when the ignition comes on' : 'Not read yet')),
        infoRow('Profile in use', v.profile.name),
        infoRow('Connection', v.can_bitrate ? `CAN at ${v.can_bitrate / 1000} kbit/s, ${v.can_id_bits}-bit` : 'Not detected yet'),
        infoRow('Readings', `${v.signals_live} of ${v.signals_total} on this car${v.learning ? `, still testing ${v.learning}` : ''}`),
        infoRow('Odometer', st.odometer_km != null ? `${dist(st.odometer_km)}${known(st.odometer_time) ? `, read ${ago(st.odometer_time)}` : ''}` : 'Not read yet'),
      ].join(''));
    },
  },

  power: {
    html() {
      const p = S.cfg.power;
      return `${subHead('Power and sleep', 'CANary stays plugged in. To protect the battery it sleeps when the car is off and wakes when the engine starts. While asleep it sends nothing on the car’s network and this page cannot be reached.')}
        <div class="sheet set-card"><div class="set-row state" id="pgPowerState"></div></div>
        <div class="sheet set-card">${toggleRow('sleep_enabled', 'Sleep when the car is off', 'Off only for testing on a bench: CANary would drain the battery.', p.sleep_enabled)}
          <div class="form pad">
          <label>Stay awake after the engine stops<input class="field" type="number" min="1" max="60" data-set="sleep_delay_min" value="${Math.round(p.sleep_delay_s / 60)}"><small>Minutes. Long enough to reach Wi-Fi and finish uploading.</small></label>
          <label>Wake above<input class="field" type="number" step="0.1" min="12.8" max="14.4" data-set="wake_voltage" value="${p.wake_voltage}"><small>Volts. A resting battery is about 12.6, a running engine about 14.</small></label></div></div>`;
    },
    live(st) {
      const p = st.power;
      setHTML($('#pgPowerState'), `${lamp(p.can_sleep ? 'nodata' : 'ok')}<div><b>${p.can_sleep ? 'Going to sleep' : 'Awake'}</b><span>${esc(WHY_AWAKE[p.why] || p.why)}. Battery ${st.battery_v != null ? num(st.battery_v, 2) + ' V' : 'not measured'}.</span></div>`);
    },
  },

  storage: {
    html() {
      const l = S.cfg.log;
      return `${subHead('Storage', 'Where drives are kept until Glovebox has them.')}
        <div class="sheet set-card"><div class="set-row block" id="pgCard"></div></div>
        <div class="sheet set-card">${toggleRow('log_enabled', 'Record every drive', 'Off: drives are still checked, but not recorded.', l.enabled)}
          <div class="form pad"><label>Keep raw data after upload<input class="field" type="number" min="1" max="365" data-set="retention_days" value="${l.retention_days}"><small>Days. After that only each drive’s summary stays; Glovebox keeps the full recording.</small></label></div></div>
        <div class="sheet set-card"><div class="set-row"><span class="nr-text"><b>${S.st && S.st.storage.kind === 'internal' ? 'Erase the storage' : 'Erase the card'}</b><span>Every recorded drive on CANary, uploaded or not.</span></span><button class="btn small danger" type="button" data-act="format">Erase…</button></div><div id="dvFormat"></div></div>`;
    },
    live(st) {
      const sd = st.storage, used = sd.total - sd.free, internal = sd.kind === 'internal';
      setHTML($('#pgCard'), sd.present
        ? `<div class="state">${lamp(internal ? 'advisory' : 'ok')}<div><b>${internal ? `No SD card: ${bytes(sd.free)} free in CANary’s own storage` : `${bytes(sd.total)} card, ${bytes(sd.free)} free`}</b><span>${st.trip.count} ${plural(st.trip.count, 'drive')} kept${st.trip.active ? ', one being recorded now' : ''}.${internal ? ' Enough for a few hours of driving until Glovebox has them. For long trips away from Wi-Fi and the phone, insert a FAT32 card and restart CANary.' : ''}</span></div></div>
           <div class="meter" role="img" aria-label="${Math.round(100 * used / Math.max(sd.total, 1))}% used"><i style="width:${Math.max(1, Math.round(100 * used / Math.max(sd.total, 1)))}%"></i></div>`
        : `<div class="state">${lamp('warning')}<div><b>No storage found</b><span>Insert a card formatted as FAT32. Without storage, drives are checked but not recorded.</span></div></div>`);
    },
  },

  security: {
    html() {
      const c = S.cfg;
      return `${subHead('Name and password')}
        <div class="sheet set-card"><div class="form pad"><label>Name of this device<input class="field" maxlength="31" data-set="device_name" value="${esc(c.device_name)}"><small>Shown here, in the app and in Glovebox, for example the car it lives in.</small></label></div></div>
        <h2 class="set-label">Password for these pages</h2><div class="sheet set-card"><form class="form pad" data-form="password">
          <p class="muted">${c.ui_password_set ? 'A password is set. The browser asks for it; any user name works. The phone app does not need it.' : 'No password is set: anyone on the same Wi-Fi can open these pages. The phone app never needs one.'}</p>
          <label>New password<input class="field" name="ui_password" type="password" autocomplete="new-password" maxlength="40"></label>
          <div class="actions"><button class="btn primary">Set password</button>${c.ui_password_set ? '<button class="btn" type="button" data-act="password-clear">Remove the password</button>' : ''}</div></form></div>`;
    },
  },

  /* ── Update CANary ── */
  update: {
    html() {
      return `${subHead('Update CANary', 'New versions come from <a href="https://github.com/au12/CANary/releases" data-outside>CANary’s releases on GitHub</a>. CANary downloads one itself over Wi-Fi, or the Glovebox app fetches it and sends it over Bluetooth.')}
        <div id="upBody"><p class="muted">Loading</p></div>
        <div class="sheet set-card">${toggleRow('update_check', 'Look for updates by itself', 'Once a day while on Wi-Fi. It only asks GitHub for the newest version; nothing about you or the car is sent.', S.cfg.update_check)}</div>
        ${APP ? '' : `<h2 class="set-label">Install a file</h2><div class="sheet set-card"><form class="form pad" data-form="ota">
          <p class="muted">For a version that is not on GitHub, or a device without internet. Choose the canary .bin file for the update page (not the -usb.bin one). The current firmware stays until the new one has been checked.</p>
          <label>Firmware file<input class="field file" name="file" type="file" accept=".bin,application/octet-stream" required></label>
          <div class="actions"><button class="btn primary">Install file</button></div><div id="dvOta"></div></form></div>`}
        <p class="footnote">${infoBtn('upd')} How updates work</p>${tech('upd', `CANary asks <code>api.github.com/repos/au12/CANary/releases/latest</code> for the newest full release and offers it when it is newer than ${esc(S.st ? S.st.device.fw : '')}. Installing downloads <code>canary-wican-pro-&lt;version&gt;.bin</code>, checks its SHA-256 against the release’s <code>SHA256SUMS</code> and that it is a CANary image, writes it to the second firmware slot, and only then restarts into it. A download that fails or does not match leaves the firmware in use untouched. Through the phone, the app downloads the same files and sends the firmware in 24 KB pieces; CANary checks it the same way. When the connection drops on the way, it goes on from where it was. The device must be parked (engine off) to install, because it restarts.`)}`;
    },
    after() { Pages.update.refresh(true); },
    poll: null,
    autoChecked: false,
    async refresh(first) {
      let u;
      try { u = await api('/api/update'); } catch (e) {
        setHTML($('#upBody'), `<div class="sheet set-card"><div class="set-row"><span class="muted">${esc(e.message)}</span></div></div>`);
        return;
      }
      S.upd = u;
      /* opening this page is asking: look on GitHub when the last look is over an hour old */
      const stale = !u.checked_at || Date.now() / 1000 - u.checked_at > 3600;
      if (first && stale && u.online && u.state === 'idle' && !this.autoChecked) {
        this.autoChecked = true;
        api('/api/update/check', { method: 'POST' }).then(() => this.refresh()).catch(() => {});
      }
      this.render(u);
      clearTimeout(this.poll);
      if (page === Device && Device.sub === 'update' && ['checking', 'downloading', 'receiving', 'restarting'].indexOf(u.state) >= 0)
        this.poll = setTimeout(() => this.refresh(), 1200);
    },
    render(u) {
      const el = $('#upBody');
      if (!el) return;
      const busy = ['checking', 'downloading', 'receiving', 'restarting'].indexOf(u.state) >= 0;
      if (this.phoneJob) return; /* the phone's transfer draws its own progress */
      let h = `<div class="sheet set-card"><div class="set-row state">${lamp(u.newer ? 'advisory' : u.latest ? 'ok' : 'nodata')}<div><b>${u.newer ? `This CANary has ${esc(u.current)}` : `CANary ${esc(u.current)}${u.latest ? ' is up to date' : ''}`}</b>
        <span>${u.checked_at ? `Checked ${whenIn(u.checked_at)}.` : 'Not checked yet.'} ${u.online ? '' : 'CANary is not on Wi-Fi right now.'}</span></div></div>`;
      if (u.state === 'checking') h += `<div class="set-row"><span class="muted">Asking GitHub for the newest version…</span></div>`;
      if (u.state === 'downloading' || u.state === 'receiving' || u.state === 'restarting') {
        const pct = u.total ? Math.round(100 * u.done / u.total) : 0;
        h += `<div class="set-row block"><b>${u.state === 'restarting' ? 'Installed. CANary is restarting with the new version.' : u.state === 'receiving' ? `Receiving from the phone, ${pct}%` : `Downloading from GitHub, ${pct}%`}</b>
          <div class="meter"><i style="width:${u.state === 'restarting' ? 100 : Math.max(2, pct)}%"></i></div><span class="muted">Keep the car parked and this page open.</span></div>`;
      }
      if (u.state === 'failed' && u.error) h += `<div class="set-row"><span class="err">${esc(u.error)}</span></div>`;
      h += '</div>';
      if (u.newer && u.latest) {
        const l = u.latest;
        h += `<h2 class="set-label">${esc(l.name || 'CANary ' + l.version)}</h2><div class="sheet set-card">
          <div class="set-row block">${l.published ? `<span class="muted">Released ${esc(new Date(l.published).toLocaleDateString(undefined, { day: 'numeric', month: 'long', year: 'numeric' }))}${l.size ? `, ${bytes(l.size)}` : ''}</span>` : ''}
          <div class="notes">${mdLite(l.notes || '')}</div>${l.page ? `<a href="${esc(l.page)}" data-outside>All the details on GitHub</a>` : ''}</div>
          <div class="set-row actions">${this.installButtons(u)}</div></div>`;
      } else if (!busy) {
        h += `<div class="sheet set-card"><div class="set-row actions">${u.online ? '<button class="btn" type="button" data-act="upd-check">Check again</button>'
          : Phone.can('fetch') ? '<button class="btn" type="button" data-act="upd-phone-check">Check with this phone</button>'
            : '<span class="muted">Connect CANary to Wi-Fi with internet to check for updates.</span>'}</div></div>`;
      }
      setHTML(el, h);
    },
    installButtons(u) {
      if (!u.parked) return '<span class="muted">Park the car (engine off) to install: CANary restarts to finish.</span>';
      const b = [];
      if (u.online && (!u.latest || u.latest.files_known !== false)) b.push(`<button class="btn primary" type="button" data-act="upd-install">Install ${esc(u.latest.version)}</button>`);
      else if (u.online) b.push('<button class="btn primary" type="button" data-act="upd-check">Check again to install</button>');
      if (Phone.can('fetch')) b.push(`<button class="btn${b.length ? '' : ' primary'}" type="button" data-act="upd-phone">${b.length ? 'Send it from this phone instead' : `Install ${esc(u.latest.version)} from this phone`}</button>`);
      if (!b.length) b.push('<span class="muted">CANary needs Wi-Fi with internet to download it, or open this page in the Glovebox app.</span>');
      return b.join('');
    },
    /* Sends the firmware in pieces. A drop on the way costs nothing: CANary keeps what it has for a while and says
       how far it got, so it goes on from there once the phone has connected again. Works with every CANary that
       takes updates from the phone. */
    async sendFirmware(job, sha, ver, say) {
      const pct = off => Math.min(100, Math.round(100 * off / job.size));
      const no = msg => Object.assign(new Error(msg), { status: 400 });
      const again = async off => {
        for (const until = Date.now() + 180000; Date.now() < until;) {
          say(`Connecting to CANary again. It goes on from ${pct(off)}%.`, pct(off));
          await pause(1500);
          try { return await api('/api/update', { timeout: 6000 }); } catch (e) { /* not back yet */ }
        }
        throw no('CANary stopped answering. Is the phone near the car, with the ignition on? The version in use is untouched; try again.');
      };
      let off = -1, step = 24576, starts = 0, hiccups = 0;
      while (off < job.size) {
        try {
          if (off < 0) {
            if (++starts > 4) throw no('The connection to CANary kept dropping. Stay close to the car and try again.');
            const begin = await api('/api/update/begin', { body: { size: job.size, sha256: sha, version: ver }, timeout: 30000 });
            step = begin.chunk || step;
            off = 0;
          }
          const piece = await Phone.call('fetchChunk', { id: job.id, offset: off, length: Math.min(step, job.size - off) });
          if (!piece || !piece.data) throw no('The phone lost the download. Try again.');
          const r = await api(`/api/update/chunk?offset=${off}`, { method: 'POST', raw: piece.data, timeout: 30000 });
          off = r && r.next > off ? r.next : off + step;
          say(`Sending to CANary, ${pct(off)}%`, pct(off));
        } catch (err) {
          /* out of order: the answer to the last piece got lost, not the piece */
          if (!(lostTouch(err) || (err.status === 409 && off >= 0)) || ++hiccups > 60) throw err;
          const u = await again(Math.max(off, 0));
          if (u.current === ver) return;
          off = u.state === 'receiving' && u.total === job.size ? u.done : -1;
        }
      }
      for (let tries = 0; ; tries++) {
        try {
          await api('/api/update/finish', { method: 'POST', timeout: 30000 });
          return;
        } catch (err) {
          if (!lostTouch(err)) throw err;
          const u = await again(job.size); /* it may be restarting into the new version already */
          if (u.current === ver || u.state === 'restarting') return;
          if (u.state !== 'receiving' || tries > 3) throw no(u.error || 'CANary did not finish the update. Try again.');
        }
      }
    },
    /* The phone fetches the release from GitHub and sends the firmware to CANary. */
    phoneJob: false,
    async viaPhone(checkOnly) {
      const el = $('#upBody');
      const say = (t, pct) => setHTML(el, `<div class="sheet set-card"><div class="set-row block"><b>${esc(t)}</b>${pct != null ? `<div class="meter"><i style="width:${Math.max(2, pct)}%"></i></div>` : ''}<span class="muted">Keep the car parked and this page open.</span></div></div>`);
      const u = S.upd;
      this.phoneJob = true;
      try {
        say('Asking GitHub for the newest version…');
        const rel = JSON.parse(await phoneText(`https://api.github.com/repos/${u.repo}/releases/latest`));
        const ver = String(rel.tag_name || '').replace(/^v/i, '');
        const want = `${u.asset_prefix || 'canary-wican-pro-'}${ver}.bin`;
        const asset = (rel.assets || []).find(a => a.name === want), sums = (rel.assets || []).find(a => a.name === 'SHA256SUMS');
        if (!ver || !asset || !sums) throw new Error(`The newest release (${ver || 'unknown'}) has no firmware for this device.`);
        if (checkOnly || !(cmpVer(ver, u.current) > 0)) {
          this.phoneJob = false;
          S.upd = Object.assign({}, u, { latest: { version: ver, name: rel.name, notes: rel.body, published: rel.published_at, size: asset.size, page: rel.html_url, files_known: false }, newer: cmpVer(ver, u.current) > 0, checked_at: Math.floor(Date.now() / 1000) });
          this.render(S.upd);
          return;
        }
        const line = (await phoneText(sums.browser_download_url)).split('\n').find(l => l.trim().endsWith(want));
        const sha = line ? line.trim().split(/\s+/)[0].toLowerCase() : '';
        if (!/^[0-9a-f]{64}$/.test(sha)) throw new Error('Could not read the release’s checksums.');
        const job = await phoneDownload(asset.browser_download_url, (got, total) => say(`Downloading to the phone, ${total ? Math.round(100 * got / total) : 0}%`, total ? 100 * got / total : 0));
        await this.sendFirmware(job, sha, ver, say);
        Phone.call('fetchDone', { id: job.id }).catch(() => {});
        say('Installed. CANary is restarting with the new version.', 100);
        waitForRestart(`Installing CANary ${ver}. It restarts, and this page reloads by itself.`);
      } catch (err) {
        api('/api/update/abort', { method: 'POST' }).catch(() => {});
        setHTML(el, `<div class="sheet set-card"><div class="set-row"><span class="err">${esc(err.message)}</span></div><div class="set-row actions"><button class="btn" type="button" data-act="upd-back">Back</button></div></div>`);
      } finally {
        this.phoneJob = false;
      }
    },
  },

  /* ── Help and support ── */
  support: {
    html() {
      const dl = (path, name, label) => `<button class="btn small" type="button" data-dl="${path}" data-name="${name}">${icon('down')}${label || 'Download'}</button>`;
      const row = (id, title, say, detail, button) => `<div class="set-row dl-row"><span class="nr-text"><b>${esc(title)} ${infoBtn(id)}</b><span>${say}</span>${tech(id, detail)}</span>${button}</div>`;
      return `${subHead('Help and support', 'Something not working, or want your car supported? Download what is needed here and attach it to <a href="https://github.com/au12/CANary/issues/new/choose" data-outside>an issue on GitHub</a>. Nothing is sent anywhere by itself.')}
        <div class="sheet set-card"><div class="set-row dl-row lead"><span class="nr-text"><b>Support bundle ${infoBtn('bundle')}</b><span>The one file to attach to a problem report: debug info, a snapshot of right now and the device log.</span>${tech('bundle', 'One JSON file: <code>debug</code>, <code>snapshot</code>, <code>log</code> (the newest 3,000 lines) and <code>trace</code> (debug mode’s record, when it was on) as described below. About 100 to 500 KB. Over Bluetooth it takes up to a minute.')}</span>${dl('/api/support/bundle', 'canary-support-{date}.json')}</div></div>
        <p class="footnote">These files leave out passwords, keys, Wi-Fi names, addresses and the serial part of the VIN (the last six characters). Drive data shows when and how the car was driven.</p>
        <h2 class="set-label">One at a time</h2><div class="sheet set-card">
          ${row('debug', 'Debug info', 'Firmware, hardware, settings and how this car is read.', 'JSON: firmware and build, reset reason, memory, storage; every setting as set or not set (never its value); the car’s state, CAN speed and identifier length, which units answer standard requests and their support lists; every request of the vehicle profile and whether this car answers it (the same as <i>What this car answers</i>), readings learned as frozen; the recent events.', dl('/api/support/debug', 'canary-debug-{date}.json'))}
          ${row('snap', 'Telemetry snapshot', 'Every reading, check and code at this moment. Best taken with the engine running.', 'JSON: <code>/api/status</code>, <code>/api/findings</code> (every check with its value, limits and status), <code>/api/dtcs</code>, the readings this car reports with value, lowest, highest and average since the engine started, the car’s own self-tests, battery rest and cranking voltage and service counters. Values are metric.', dl('/api/support/snapshot', 'canary-snapshot-{date}.json'))}
          ${row('log', 'Device log', 'What CANary has been doing: Wi-Fi, syncs, drives, warnings and errors.', 'Plain text: <code>device.log.1</code> then <code>device.log</code> from storage (up to about 1 MB), one event a line with time, seconds since start and level. Network names, the Glovebox address and the VIN’s serial part are replaced.', dl('/api/support/log', 'canary-log-{date}.txt'))}
          ${row('answers', 'What this car answers', 'Which of the profile’s readings this car gave, and which it refused.', 'JSON from <code>/api/support</code>: per request of the vehicle profile its control unit, service and identifier, whether the car answered, good and failed replies, and the readings that use it.', dl('/api/support', 'canary-answers-{model}.json'))}
        </div>
        <h2 class="set-label">Debug mode</h2><div class="sheet set-card">
          ${toggleRow('debug', 'Debug mode', S.cfg.debug && S.cfg.debug.on ? (S.cfg.debug.until ? `On. Switches itself off ${whenIn(S.cfg.debug.until)}.` : 'On.') : `Records in detail what the radio, the uploads and the car’s bus are doing, for finding out why something goes wrong. It switches itself off after a week.${APP ? ' The Glovebox app’s own debug mode switches it on with it, and puts everything in one report.' : ''}`, !!(S.cfg.debug && S.cfg.debug.on))}
          ${row('trace', 'What it recorded', 'Switch it on, repeat what goes wrong, then download this (it is in the support bundle too).', 'Plain text, one line an event: milliseconds since the start, a category and what happened. <code>ble</code> connections, signal strength, intervals and why a connection ended; <code>link</code> every message between phone and CANary with its size and how long it waited; <code>outbox</code> drives being packed; <code>http</code> requests to Glovebox; <code>net</code> Wi-Fi; <code>car</code> its state and bus traffic; <code>pwr</code> why it stays awake; <code>sys</code> memory, stacks and the longest step, every ten seconds. Kept in memory and in <code>trace.log</code> (up to 2 MB, one older file). Network names, the Glovebox address and the VIN’s serial part are replaced.', dl('/api/support/trace', 'canary-trace-{date}.txt'))}
        </div>
        <h2 class="set-label">Drive data</h2><div class="sheet set-card" id="supDrives"><div class="set-row"><span class="muted">Loading</span></div></div>
        <p class="footnote">${infoBtn('drv')} What a recording holds</p>${tech('drv', 'A <code>.cnl</code> file: a header (device, firmware, the VIN without its serial part, profile, start time, the list of readings), then one line a sample: milliseconds since the start, reading number, value; and events (codes, self-tests, marks) on lines starting with <code>!</code>. <code>canary-replay</code> runs a profile’s checks over one. Format: <a href="https://github.com/au12/CANary/blob/main/docs/log-format.md" data-outside>docs/log-format.md</a>.')}
        <h2 class="set-label">Your car is not supported yet?</h2><div class="sheet set-card">
          <a class="nav-row" href="#/device/test"><span class="ico-chip">${icon('test')}</span><span class="nr-text"><b>Test this car for a profile</b><span>Finds everything the car reports and makes the report a profile is written from.</span></span>${icon('chev', 'nr-chev')}</a></div>`;
    },
    after() { Pages.support.drives(); },
    async drives() {
      let d;
      try { d = await api('/api/trips'); } catch (e) {
        setHTML($('#supDrives'), `<div class="set-row"><span class="muted">${esc(e.message)}</span></div>`);
        return;
      }
      const trips = d.trips.filter(t => t.raw).slice(0, 8);
      setHTML($('#supDrives'), trips.length ? trips.map(t => `<div class="set-row dl-row"><span class="nr-text"><b>${esc(when(t.start))}</b><span>${esc(dist(t.distance_km, 1))} in ${dur(t.duration_s)}, ${bytes(t.bytes)}</span></span>
          <button class="btn small" type="button" data-dl="/api/trips/${encodeURIComponent(t.id)}/log" data-name="canary-drive-${esc(t.id)}.cnl">${icon('down')}Recording</button></div>`).join('')
        + `<div class="set-row"><span class="muted">Older drives: <a href="#/trips">Trips</a>.${d.trips.length > trips.length ? ' Drives whose raw data was removed after upload are in Glovebox.' : ''}</span></div>`
        : '<div class="set-row"><span class="muted">No recorded drives on the device. Recordings are removed a few days after Glovebox has them.</span></div>');
    },
  },

  /* ── Test this car for a profile ── */
  test: {
    plan: 'standard',
    html() {
      return `${subHead('Test this car for a profile', 'CANary asks the car everything it can answer: the standard OBD-II data, which control units are on its diagnostic network, what each says about itself, and which identifiers each one answers. The report is what is needed to add this car to CANary, or to fix its profile.')}
        <div id="tsBody"><p class="muted">Loading</p></div>
        <p class="footnote">${infoBtn('test')} Exactly what it asks, and what the report holds</p>${tech('test', `<p>Only read requests, the same allow-list as everything else (services 01, 03, 06, 07, 09, 0A and 22); nothing changes in the car. With the engine running it does not start, and it stops if the engine is started.</p>
          <ol><li><b>Standard OBD-II.</b> Support lists (01 00, 20, …) from every unit that answers the broadcast address, then each supported reading from each unit, vehicle information (09: calibration IDs, CVNs, unit names; the VIN without its serial part), self-test results (06) and stored, pending and permanent codes.</li>
          <li><b>Control units.</b> Every address from 600 to 7F7 (or the 29-bit 18DA<i>xx</i>F1 range) is sent <code>22 F1 90</code>, about 50 ms each; any answer, a refusal included, means a unit is there and says where its replies come from. BMW-style extended addressing is searched when the profile uses it.</li>
          <li><b>Identification.</b> Identifiers F100 to F1FF of each unit: part numbers, software and hardware versions, ODX file names. Serial numbers (F18C, Volkswagen’s FAZIT F17C), fingerprints (F183–F185) and workshop codes (F198, F19A) are left out; only their length is noted.</li>
          <li><b>Identifiers.</b> Service 22 over 0000–FFFF, one range of 4,096 at a time, the likeliest first (engine 1000–1FFF and 2000–2FFF, transmission 1000–1FFF and 7000–7FFF, other units 2000–2FFF and 0000–0FFF), round the units, until the plan’s time is up. Each answer is kept with up to 255 bytes of its data; refusals other than “out of range” are listed with their code.</li></ol>
          <p>The report is JSON, about 50 KB to 2 MB. Its format: <a href="https://github.com/au12/CANary/blob/main/docs/vehicle-report.md" data-outside>docs/vehicle-report.md</a>.</p>`)}`;
    },
    after() { Pages.test.tick(); },
    async tick() {
      let r;
      try { r = await api('/api/report'); } catch (e) { return; }
      const el = $('#tsBody');
      if (!el) return;
      setHTML(el, r.running ? this.running(r) : this.ready(r));
    },
    ready(r) {
      const plans = [['quick', 'Quick', 'About 2 minutes', 'The standard data, the control units and what each says about itself.'],
        ['standard', 'Standard', 'About 20 minutes', 'Also the identifiers most cars use. Recommended for a new profile.'],
        ['thorough', 'Thorough', 'About an hour', 'Searches further, round every unit.'],
        ['everything', 'Everything', 'Hours; stop it any time', 'Every identifier of every unit. Connect a battery charger.']];
      const vs = S.st ? S.st.vehicle.state : '';
      const ign = vs === 'ignition_on', run = vs === 'running';
      const v = r.battery_v;
      let h = '';
      if (r.done) {
        h += `<div class="sheet set-card"><div class="set-row state">${lamp(r.complete ? 'ok' : 'advisory')}<div><b>${r.complete ? 'The report is ready' : 'The test stopped early'}</b>
          <span>${r.complete ? '' : `${esc(r.stopped)} What it found is in the report. `}${r.units} control ${plural(r.units, 'unit')}, ${r.readings} standard readings${r.plan === 'quick' ? '' : `, ${r.identifiers} ${plural(r.identifiers, 'identifier')} answered`}${r.elapsed_s ? `, in ${dur(r.elapsed_s)}` : ''}.</span></div></div>
          ${this.units(r)}
          <div class="set-row actions"><button class="btn primary" type="button" data-dl="/api/report/file" data-name="${esc(r.name || 'canary-report.json')}">${icon('down')}Download the report${r.size ? ` (${bytes(r.size)})` : ''}</button>
          <a class="btn" href="https://github.com/au12/CANary/issues/new?template=car-report.md" data-outside>Send it: new issue on GitHub</a></div></div>`;
      }
      h += `<h2 class="set-label">${r.done ? 'Test again' : 'Before you start'}</h2><div class="sheet set-card">
        <div class="set-row check-row">${lamp(ign ? 'ok' : 'warning')}<span class="nr-text"><b>Ignition on, engine off</b><span>${ign ? 'Ready.' : run ? 'Switch the engine off and leave the ignition on.' : 'Switch the ignition on without starting the engine.'}</span></span></div>
        <div class="set-row check-row">${lamp(v == null ? 'nodata' : v >= 12.2 ? 'ok' : 'advisory')}<span class="nr-text"><b>Battery${v != null ? ` ${num(v, 1)} V` : ''}</b><span>${v == null || v >= 12.2 ? 'The longer tests take a while with the ignition on; a charger keeps the battery up.' : 'Getting low. Connect a battery charger, or keep to the quick test.'}</span></span></div>
        <div class="set-row check-row">${lamp('ok')}<span class="nr-text"><b>Only reads</b><span>It cannot change anything in the car. Leave the doors shut so the car stays awake.</span></span></div></div>
        <h2 class="set-label">How thorough</h2><div class="sheet set-card plans">${plans.map(p => `<label class="set-row plan"><input type="radio" name="tsPlan" value="${p[0]}"${this.plan === p[0] ? ' checked' : ''}><span class="nr-text"><b>${p[1]} <small>${p[2]}</small></b><span>${p[3]}</span></span></label>`).join('')}</div>
        <div class="actions" style="margin-top:14px"><button class="btn primary" type="button" data-act="test-start"${r.can_start ? '' : ' disabled'}>Start the test</button>${r.can_start ? '' : `<span class="muted">${esc(r.why_not)}</span>`}</div>`;
      return h;
    },
    running(r) {
      const left = r.left_s != null ? `about ${dur(r.left_s)} left` : 'working out how long';
      return `<div class="sheet set-card"><div class="set-row block"><b>Testing, ${r.progress}%</b><div class="meter"><i style="width:${Math.max(2, r.progress)}%"></i></div>
        <span class="muted">${esc(r.doing || '')}</span><span class="muted">${dur(r.elapsed_s)} so far, ${left}. Keep the ignition on and the engine off; this page can be closed.</span></div>
        <div class="set-row facts"><div><b>${r.units}</b>control units</div><div><b>${r.identifiers}</b>identifiers answered</div><div><b>${r.readings}</b>standard readings</div></div>
        ${this.units(r)}
        <div class="set-row actions"><button class="btn" type="button" data-act="test-stop">Stop and keep what it found</button></div></div>`;
    },
    units(r) {
      if (!r.found || !r.found.length) return '';
      return `<details class="set-row block units-list"><summary>${r.found.length} control ${plural(r.found.length, 'unit')} found</summary><table class="grid"><thead><tr><th>Unit</th><th>Address</th><th>Replies from</th><th>Answered</th></tr></thead><tbody>
        ${r.found.map(u => `<tr><td>${esc(u.name)}${u.quiet ? ' <span class="muted">(went quiet)</span>' : ''}</td><td class="mono-cell">${esc(u.address)}</td><td class="mono-cell">${esc(u.reply)}</td><td>${u.answered}</td></tr>`).join('')}</tbody></table></details>`;
    },
  },

  /* ── Tools for profile makers ── */
  tools: {
    units: null,
    html() {
      return `${subHead('Tools for profile makers', 'For working out what a car can report, by hand. <a href="#/device/test">Test this car</a> does all of this by itself; these are for checking one thing.')}
        <h2 class="set-label">What this car answers ${infoBtn('tans')}</h2>${tech('tans', 'CANary tries every request of the vehicle profile once and remembers, per VIN and profile version, which ones the car answers. The table lists each request: control unit, service (OBD 01 or UDS 22), identifier, whether it answered, good and failed replies, and the readings that use it.')}
        <div class="sheet set-card"><div class="set-row"><span class="nr-text"><span>Which of the profile’s readings this car gives.</span></span><span class="btn-pair"><button class="btn small" type="button" data-act="support">Show</button><button class="btn small" type="button" data-dl="/api/support" data-name="canary-answers-{model}.json">${icon('down')}Download</button></span></div><div id="dvSupport" class="scroll-x"></div></div>

        <h2 class="set-label">Ask a control unit ${infoBtn('tdiag')}</h2>${tech('tdiag', 'Sends one request of up to 7 bytes (6 with extended addressing) and shows the reply in hex and as text. Only read services are sent: 01, 02, 03, 06, 07, 09, 0A, 19 and 22; anything else is refused before it reaches the car. With an address but no reply address, the first answer from any diagnostic address (600–7FF) is taken and says where the unit answers from. Common requests: <code>22 F1 90</code> VIN, <code>22 F1 87</code> part number, <code>22 F1 89</code> software version, <code>22 F1 9E</code> ODX file name, <code>09 02</code> VIN (standard), <code>01 0C</code> engine speed.')}
        <div class="sheet set-card"><form class="form pad" data-form="diag">
          <div class="row"><label>Control unit<select class="field" name="unit" data-units></select></label>
          <label>Or an address<input class="field" name="tx" placeholder="7E0, or 714/77E" spellcheck="false" autocapitalize="characters"><small>In hex. Replies come from tx + 8 for 7E0–7E7; elsewhere CANary finds out.</small></label></div>
          <label>Request<input class="field" name="data" value="22 F1 90" required spellcheck="false" autocapitalize="characters"><small>Hex bytes. 22 F1 90 asks a unit for the VIN.</small></label>
          <div class="actions"><button class="btn primary">Send</button></div><div id="dvDiag"></div></form></div>

        <h2 class="set-label">Search a unit’s identifiers ${infoBtn('tdisc')}</h2>${tech('tdisc', 'Asks one unit for every identifier in a range (service 22, up to 4,096 at a time, about 20 to 120 ms each) and lists the ones that answer with their first 24 bytes. Needs the ignition on and the engine off; every eighth request is still a normal poll, so an engine start stops it. Results stay until the next search and download as JSON.')}
        <div class="sheet set-card"><form class="form pad" data-form="discover">
          <div class="row"><label>Control unit<select class="field" name="unit" data-units></select></label>
          <label>Or an address<input class="field" name="tx" placeholder="7E0, or 714/77E" spellcheck="false" autocapitalize="characters"></label></div>
          <div class="row"><label>From<input class="field" name="from" value="1000" required spellcheck="false" autocapitalize="characters"></label>
          <label>To<input class="field" name="to" value="10FF" required spellcheck="false" autocapitalize="characters"><small>Identifiers in hex, at most 4,096 apart.</small></label></div>
          <div class="actions"><button class="btn primary">Start</button><button class="btn small" type="button" data-dl="/api/discover" data-name="canary-search-{date}.json">${icon('down')}Download results</button></div>
          <div id="dvDiscover"></div></form></div>

        <h2 class="set-label">The profile in use ${infoBtn('tprof')}</h2>${tech('tprof', 'The vehicle profile CANary uses now, with everything it extends merged in: control units, readings with their identifiers and scalings, and the checks. This is what Glovebox receives with each drive, and a starting point when writing a profile for a similar car. See <a href="https://github.com/au12/CANary/blob/main/docs/profiles.md" data-outside>docs/profiles.md</a>.')}
        <div class="sheet set-card"><div class="set-row"><span class="nr-text"><span>${esc(S.st ? S.st.vehicle.profile.name : '')}</span></span><button class="btn small" type="button" data-dl="/api/profile" data-name="canary-profile-{profile}.json">${icon('down')}Download</button></div></div>`;
    },
    after() {
      showDiscovery();
      api('/api/units').then(d => {
        Pages.tools.units = d.units;
        const opts = '<option value="">Choose…</option>' + d.units.map(u => `<option value="${esc(u.id)}">${esc(u.name)} (${esc(u.address)})</option>`).join('');
        $$('select[data-units]').forEach(sel => {
          sel.innerHTML = opts;
          if (d.units.some(u => u.id === 'engine')) sel.value = 'engine';
          else if (d.units.length) sel.value = d.units[0].id;
        });
      }).catch(() => {});
    },
  },

  activity: {
    html() {
      return `${subHead('Activity', 'What CANary has been doing, newest first.')}
        <div class="sheet set-card"><div class="log flat" id="dvLog"></div><div class="set-row actions"><button class="btn small" type="button" data-dl="/api/support/log" data-name="canary-log-{date}.txt">${icon('down')}Download the whole log</button></div></div>`;
    },
    after() { Pages.activity.tick(); },
    async tick() {
      try {
        const d = await api('/api/events');
        setHTML($('#dvLog'), d.events.length ? d.events.slice(0, 80).map(ev => `<div><time>${known(ev.t) ? esc(when(ev.t).replace('Today, ', '')) : '+' + stopwatch(ev.up)}</time><span class="${ev.level === 'w' ? 'w' : ev.level === 'e' ? 'e' : ''}">${esc(ev.text)}</span></div>`).join('') : '<div><time></time><span>Nothing has happened yet.</span></div>');
      } catch (e) { /* shown by the banner */ }
    },
  },

  about: {
    html() {
      return `${subHead('About this CANary')}<div class="sheet set-card" id="pgAbout"><div class="set-row"><span class="muted">Loading</span></div></div>
        ${ON_PHONE ? '' : `<div class="sheet set-card"><div class="set-row"><span class="nr-text"><b>Restart CANary</b><span>Takes about ten seconds; a drive being recorded is closed first.</span></span><button class="btn small" type="button" data-act="reboot">Restart</button></div></div>`}
        <p class="set-foot">CANary is free software (GPL-3.0). <a href="https://github.com/au12/CANary" data-outside>Source, documentation and issues on GitHub</a>.</p>`;
    },
    after() { Pages.about.tick(); },
    async tick() {
      const st = S.st;
      let d = {};
      try { d = await api('/api/system'); } catch (e) { /* older firmware over Bluetooth */ }
      setHTML($('#pgAbout'), [
        infoRow(ON_PHONE ? 'Engine' : 'Firmware', st ? st.device.fw : ''), infoRow('Hardware', st ? st.device.board : ''), infoRow('Device', st ? st.device.id : ''),
        infoRow('Running for', st ? dur(st.device.uptime_s) : ''),
        infoRow('Clock', st && st.device.time_set ? new Date(st.device.time * 1000).toLocaleString(undefined, { dateStyle: 'medium', timeStyle: 'short' }) : 'Not set yet; Glovebox, the phone or this browser sets it'),
        d.reset_reason ? infoRow('Started by', d.reset_reason) : '', d.partition ? infoRow('Running from', d.partition) : '',
        d.heap_free != null ? infoRow('Free memory', `${bytes(d.heap_free)} (lowest ${bytes(d.heap_min)})`) : '',
        d.psram_free != null ? infoRow('Free extended memory', bytes(d.psram_free)) : '',
        d.obd_chip != null ? infoRow('Interpreter chip', d.obd_chip || 'not detected') : '', d.sd_card != null ? infoRow('SD card', d.sd_card || 'none') : '',
        st && st.dongle ? infoRow('OBD dongle', st.dongle.id || 'not connected yet') : '',
        st && st.dongle && st.dongle.protocol ? infoRow('The car’s network', st.dongle.protocol_name) : '',
        st && st.dongle && st.dongle.ms ? infoRow('One request takes', `${st.dongle.ms} ms${st.dongle.combined ? ', several readings in each' : ''}`) : '',
        st ? infoRow('Traffic on the car’s network', `${st.vehicle.bus_tx} sent, ${st.vehicle.bus_rx} received, ${st.vehicle.bus_err} errors`) : '',
        d.build ? infoRow('Build', d.build) : '',
      ].join(''));
    },
  },
};

/* A few marks of markdown in release notes: headings, lists, paragraphs, bold and code. Escaped first. */
function mdLite(md) {
  const out = [];
  let list = null, para = [];
  const flush = () => {
    if (para.length) out.push(`<p>${para.join(' ')}</p>`);
    if (list) out.push(`<ul>${list.map(x => `<li>${x}</li>`).join('')}</ul>`);
    para = [];
    list = null;
  };
  esc(md).split(/\r?\n/).forEach(line => {
    const h = /^#{1,4}\s+(.*)$/.exec(line), li = /^\s*[-*]\s+(.*)$/.exec(line);
    if (!line.trim()) flush();
    else if (h) { flush(); out.push(`<h4>${h[1]}</h4>`); }
    else if (li) { if (para.length) { out.push(`<p>${para.join(' ')}</p>`); para = []; } (list = list || []).push(li[1]); }
    else if (list) list[list.length - 1] += ' ' + line.trim();
    else para.push(line.trim());
  });
  flush();
  return out.join('').replace(/\*\*(.+?)\*\*/g, '<b>$1</b>').replace(/`([^`]+)`/g, '<code>$1</code>');
}

const cmpVer = (a, b) => {
  const pa = String(a).replace(/^v/i, '').split(/[.-]/), pb = String(b).replace(/^v/i, '').split(/[.-]/);
  for (let i = 0; i < 3; i++) { const d = (+pa[i] || 0) - (+pb[i] || 0); if (d) return d; }
  return (pa.length > 3 ? -1 : 0) - (pb.length > 3 ? -1 : 0);
};

/* GitHub through the phone: the app fetches (CANary's page itself cannot reach the internet here). */
async function phoneDownload(url, onProgress) {
  const start = await Phone.call('fetchStart', { url });
  if (!start || !start.id) throw new Error((start && start.error) || 'The phone could not start the download.');
  for (;;) {
    await new Promise(r => setTimeout(r, 400));
    const s = await Phone.call('fetchStatus', { id: start.id });
    if (s.error) throw new Error(s.error);
    if (onProgress) onProgress(s.got || 0, s.size || 0);
    if (s.done) return { id: start.id, size: s.size };
  }
}

async function phoneText(url) {
  const job = await phoneDownload(url);
  const piece = await Phone.call('fetchChunk', { id: job.id, offset: 0, length: job.size });
  Phone.call('fetchDone', { id: job.id }).catch(() => {});
  return utf8(Uint8Array.from(atob(piece.data || ''), c => c.charCodeAt(0)));
}

/* Discovery progress, polled while a search runs. */
async function showDiscovery() {
  const out = $('#dvDiscover');
  if (!out) return;
  let d;
  try { d = await api('/api/discover'); } catch (e) { return; }
  if (!d.running && !d.done) return;
  const list = (d.found || []).map(x => `<tr><td class="mono-cell">${esc(x.did)}</td><td>${x.len}</td><td class="mono-cell">${esc(x.data)}</td></tr>`).join('');
  setHTML(out, `<div class="out">${d.running ? `Asking ${esc(d.unit)}: ${esc(d.at)} (${d.progress}%)` : d.stopped ? `Stopped at ${esc(d.at)}: ${esc(d.stopped)}` : `Finished ${esc(d.unit)}, ${esc(d.from)} to ${esc(d.to)}`}. ${(d.found || []).length} answered${d.refused != null ? `, ${d.refused} refused, ${d.no_answer} not answered` : ''}.</div>
    ${list ? `<div class="scroll-x"><table class="grid"><thead><tr><th>Identifier</th><th>Bytes</th><th>Reply</th></tr></thead><tbody>${list}</tbody></table></div>` : ''}`);
  if (d.running && page === Device) setTimeout(showDiscovery, 1500);
}

/* The settings that save the moment they change: toggles, choices, numbers. */
view.addEventListener('change', async e => {
  const el = e.target.closest('[data-set]');
  if (!el || page !== Device) return;
  const k = el.dataset.set, on = el.checked, v = el.value;
  const patches = {
    units: () => ({ units_imperial: v === '1' }),
    ap_mode: () => ({ wifi: { ap_mode: +v } }),
    upload_logs: () => ({ glovebox: { upload_logs: on } }),
    profile: () => ({ vehicle: { profile: v } }),
    tuned: () => ({ tuned: on }),
    sleep_enabled: () => ({ power: { sleep_enabled: on } }),
    sleep_delay_min: () => ({ power: { sleep_delay_s: Math.round(Math.min(60, Math.max(1, +v || 5)) * 60) } }),
    wake_voltage: () => ({ power: { wake_voltage: Math.min(14.4, Math.max(12.8, +v || 13.3)) } }),
    log_enabled: () => ({ log: { enabled: on } }),
    retention_days: () => ({ log: { retention_days: Math.min(365, Math.max(1, Math.round(+v) || 7)) } }),
    device_name: () => ({ device_name: v.trim() || 'CANary' }),
    update_check: () => ({ update_check: on }),
    debug: () => ({ debug: { on, until: on ? Math.floor(Date.now() / 1000) + 7 * 86400 : 0 } }),
  };
  if (!patches[k]) return;
  if (await saveConfig(patches[k]())) {
    if (k === 'units') S.imperial = v === '1';
    if (k === 'profile' || k === 'tuned') S.meta = null;
    if (k === 'device_name') pollStatus();
    if (k === 'debug') { if (S.st) S.st.debug = S.cfg.debug; Device.draw(); }
    if (!Device.sub) setHTML($('#setHome'), Device.homeBody());
  } else if (el.type === 'checkbox') {
    el.checked = !on;
  }
});

/* Settings: forms */
view.addEventListener('submit', async e => {
  const form = e.target.closest('form[data-form]');
  if (!form) return;
  e.preventDefault();
  const f = new FormData(form), kind = form.dataset.form, btn = $('button.primary', form);
  const get = k => String(f.get(k) == null ? '' : f.get(k)).trim();
  if (btn) btn.disabled = true;
  try {
    if (kind === 'wifi-add') {
      const nets = S.cfg.wifi.networks.filter(nw => nw.ssid !== get('ssid')).map(nw => ({ ssid: nw.ssid }));
      nets.push({ ssid: get('ssid'), pass: String(f.get('pass') || '') });
      if (await saveConfig({ wifi: { networks: nets } }, 'Network added')) Device.draw();
    } else if (kind === 'ap') {
      if (!get('ap_pass')) toast('Type the new password first', true);
      else if (await saveConfig({ wifi: { ap_pass: get('ap_pass') } }, 'Password changed')) Device.draw();
    } else if (kind === 'glovebox') {
      const patch = { glovebox: { url: get('url'), vehicle_id: +get('vehicle_id') || 0, odometer_unit: get('odometer_unit'), odometer_offset: +get('odometer_offset') || 0 } };
      if (get('api_key')) patch.glovebox.api_key = get('api_key');
      if (await saveConfig(patch, 'Saved. Syncing now')) Device.draw();
    } else if (kind === 'password') {
      if (!get('ui_password')) toast('Type a password first', true);
      else if (await saveConfig({ ui_password: get('ui_password') }, 'Password set')) Device.draw();
    } else if (kind === 'discover') {
      const out = $('#dvDiscover');
      try {
        await api('/api/discover', { body: { unit: get('tx') || get('unit'), from: get('from'), to: get('to') } });
        showDiscovery();
      } catch (err) {
        out.innerHTML = `<div class="out err">${esc(err.message)}</div>`;
      }
    } else if (kind === 'diag') {
      const out = $('#dvDiag');
      out.innerHTML = '<div class="out">Asking</div>';
      try {
        const r = await api('/api/diag/request', { body: { unit: get('tx') || get('unit'), data: get('data').replace(/\s/g, '') }, timeout: 8000 });
        const hex = r.data.replace(/(..)/g, '$1 ').trim();
        const skip = /^(62|59)/.test(r.data) ? 3 : /^(41|42|46|49)/.test(r.data) ? 2 : 1;
        const txt = hex.split(' ').slice(skip).map(h => { const c = parseInt(h, 16); return c >= 32 && c < 127 ? String.fromCharCode(c) : '.'; }).join('');
        out.innerHTML = `<div class="out"><b>${esc(hex)}</b><br>From ${esc(r.unit || '')} at ${esc(r.from)} in ${r.ms} ms${/[A-Za-z0-9]{4}/.test(txt) ? `. As text: ${esc(txt)}` : ''}</div>`;
      } catch (err) {
        out.innerHTML = `<div class="out err">${esc(err.message)}</div>`;
      }
    } else if (kind === 'ota') {
      installUpdate(form);
    }
  } finally {
    if (btn && kind !== 'ota') btn.disabled = false;
  }
});

function installUpdate(form) {
  const file = form.elements.file.files[0], out = $('#dvOta'), btn = $('button.primary', form);
  if (!file) return;
  const xhr = new XMLHttpRequest();
  out.innerHTML = '<div class="out" id="dvOtaText">Uploading</div><div class="meter"><i id="dvOtaBar" style="width:0"></i></div>';
  xhr.upload.onprogress = ev => {
    if (!ev.lengthComputable) return;
    const pct = Math.round(100 * ev.loaded / ev.total);
    $('#dvOtaBar').style.width = pct + '%';
    $('#dvOtaText').textContent = pct < 100 ? `Uploading, ${pct}%` : 'Checking the new firmware';
  };
  const fail = msg => {
    out.innerHTML = `<div class="out err">The update was not installed: ${esc(msg)}. The current firmware is untouched.</div>`;
    btn.disabled = false;
  };
  xhr.onload = () => {
    let r = null;
    try { r = JSON.parse(xhr.responseText); } catch (e) { /* not JSON */ }
    if (xhr.status === 200 && r && r.ok) {
      out.innerHTML = '<div class="out">Installed. CANary is restarting with the new firmware.</div>';
      waitForRestart('Installing the update. CANary restarts and this page reloads by itself.');
    } else {
      fail((r && r.error) || `error ${xhr.status}`);
    }
  };
  xhr.onerror = () => fail('the connection dropped');
  xhr.open('POST', '/api/ota');
  xhr.setRequestHeader('Content-Type', 'application/octet-stream');
  xhr.send(file);
}

/* Buttons on the pages */
view.addEventListener('click', async e => {
  const t = e.target.closest('[data-tech]');
  if (t) {
    const box = $(`#tech-${t.dataset.tech}`);
    if (box) {
      box.hidden = !box.hidden;
      t.setAttribute('aria-expanded', String(!box.hidden));
      t.classList.toggle('on', !box.hidden);
    }
    e.preventDefault();
    return;
  }
  const dl = e.target.closest('[data-dl]');
  if (dl) {
    e.preventDefault();
    downloadButton(dl);
    return;
  }
  const b = e.target.closest('[data-act]');
  if (!b) return;
  const act = b.dataset.act;
  try {
    if (act === 'wifi-remove') {
      const nets = S.cfg.wifi.networks.filter((_, i) => i !== +b.dataset.i).map(nw => ({ ssid: nw.ssid }));
      if (await saveConfig({ wifi: { networks: nets } }, 'Network removed')) Device.draw();
    } else if (act === 'wifi-scan') {
      const out = $('#dvScan');
      out.innerHTML = '<p class="muted">Looking for networks</p>';
      b.disabled = true;
      try {
        const d = await api('/api/wifi/scan', { timeout: 15000 });
        out.innerHTML = d.networks.length
          ? `<div class="netlist">${d.networks.map(nw => `<button type="button" data-act="wifi-pick" data-ssid="${esc(nw.ssid)}">${icon('wifi')}<span class="grow">${esc(nw.ssid)}</span><span class="muted">${signalWord(nw.rssi)}${nw.secure ? '' : ', open'}</span></button>`).join('')}</div>`
          : '<p class="muted">No networks found. Try again in a moment.</p>';
      } finally {
        b.disabled = false;
      }
    } else if (act === 'wifi-pick') {
      const form = b.closest('form');
      form.elements.ssid.value = b.dataset.ssid;
      form.elements.pass.focus();
    } else if (act === 'ap-on') {
      await api('/api/ap', { method: 'POST' });
      toast('CANary’s own network is on for 15 minutes');
    } else if (act === 'sync') {
      await api('/api/sync', { method: 'POST' });
      toast('Syncing now');
      setTimeout(pollStatus, 800);
    } else if (act === 'wake') {
      await api('/api/wake', { method: 'POST' });
      toast('Looking for the car');
    } else if (act === 'reboot') {
      await api('/api/reboot', { method: 'POST' });
      waitForRestart('CANary is restarting. This page reloads by itself.');
    } else if (act === 'key-clear') {
      if (await saveConfig({ glovebox: { api_key: '' } }, 'API key removed')) Device.draw();
    } else if (act === 'password-clear') {
      if (await saveConfig({ ui_password: '' }, 'Password removed')) Device.draw();
    } else if (act === 'format') {
      $('#dvFormat').innerHTML = `<div class="set-row"><span class="nr-text"><b>Erase every recorded drive on CANary, uploaded or not?</b></span><span class="btn-pair"><button class="btn small danger" type="button" data-act="format-yes">Erase</button><button class="btn small" type="button" data-act="format-no">Keep</button></span></div>`;
    } else if (act === 'format-no') {
      $('#dvFormat').innerHTML = '';
    } else if (act === 'format-yes') {
      await api('/api/storage/format', { method: 'POST' });
      $('#dvFormat').innerHTML = '<div class="set-row"><span class="muted">Erasing. This takes up to a minute.</span></div>';
      setTimeout(() => { const el = $('#dvFormat'); if (el) el.innerHTML = ''; }, 20000);
    } else if (act === 'support') {
      const box = $('#dvSupport');
      box.innerHTML = '<p class="muted pad">Loading</p>';
      const d = await getJSON('/api/support', (got, total) => { box.innerHTML = `<p class="muted pad">Loading ${total ? Math.round(100 * got / total) + '%' : bytes(got)}</p>`; });
      const word = { yes: 'Yes', no: 'No', unknown: 'Not tried yet' };
      box.innerHTML = `<table class="grid pad-x"><thead><tr><th>Control unit</th><th>Request</th><th>Answered</th><th>Used for</th><th>Good</th><th>Failed</th></tr></thead><tbody>${d.requests.map(r => `<tr><td>${esc(r.ecu)}</td><td class="mono-cell">${esc(r.service)} ${esc(r.code)}</td><td>${word[r.supported] || esc(r.supported)}</td><td>${r.signals.map(esc).join(', ')}</td><td>${r.ok}</td><td>${r.errors}</td></tr>`).join('')}</tbody></table>`;
      b.textContent = 'Refresh';
    } else if (act === 'mark') {
      /* something happened: the drive's charts in Glovebox show where */
      try {
        const r = await api('/api/mark', { body: {} });
        $('#lvMarkSaid').textContent = ` Marked, ${dur(r.at_s)} into the drive.`;
      } catch (err) {
        $('#lvMarkSaid').textContent = ` ${err.message}`;
      }
    } else if (act === 'codes-clear') {
      Codes.clear('ask');
    } else if (act === 'codes-clear-yes') {
      Codes.clear('go');
    } else if (act === 'codes-clear-no') {
      Codes.hold = 0;
      Codes.tick();
    } else if (act === 'link-new') {
      if (!confirm('Make a new pairing code? Every paired phone has to pair again.')) return;
      await api('/api/link/new-code', { method: 'POST' });
      Pages.phone.load();
      toast('New code made');
    } else if (act === 'upd-check') {
      Pages.update.autoChecked = true;
      await api('/api/update/check', { method: 'POST' });
      Pages.update.refresh();
    } else if (act === 'upd-install') {
      await api('/api/update/install', { method: 'POST', body: { version: S.upd && S.upd.latest ? S.upd.latest.version : '' } });
      Pages.update.refresh();
      Pages.update.watchRestart();
    } else if (act === 'upd-phone' || act === 'upd-phone-check') {
      Pages.update.viaPhone(act === 'upd-phone-check');
    } else if (act === 'upd-back') {
      Pages.update.refresh();
    } else if (act === 'test-start') {
      const plan = ($('input[name=tsPlan]:checked') || {}).value || 'standard';
      Pages.test.plan = plan;
      await api('/api/report/start', { body: { plan } });
      Pages.test.tick();
    } else if (act === 'test-stop') {
      await api('/api/report/stop', { method: 'POST' });
      Pages.test.tick();
    }
  } catch (err) {
    toast(err.message, true);
  }
});
view.addEventListener('change', e => {
  if (e.target.name === 'tsPlan') Pages.test.plan = e.target.value;
});

/* After "Install": the device restarts on its own once the new firmware is in place. */
Pages.update.watchRestart = function () {
  const check = async () => {
    if (page !== Device || Device.sub !== 'update') return;
    try {
      const u = await api('/api/update');
      if (u.state === 'restarting') {
        waitForRestart(`Installing CANary ${u.latest ? u.latest.version : ''}. It restarts, and this page reloads by itself.`);
        return;
      }
      if (u.state === 'downloading' || u.state === 'checking') setTimeout(check, 1500);
    } catch (e) {
      setTimeout(check, 2000);
    }
  };
  setTimeout(check, 1500);
};

/* ───────── router ───────── */

const PAGES = { health: Health, live: Live, codes: Codes, trips: Trips, device: Device, settings: Device, usedcar: UsedCar };
let page = null, pageTimer = null;

function route() {
  const explain = document.getElementById('explain');
  if (explain && explain.open) explain.close();
  const parts = location.hash.replace(/^#\/?/, '').split('/').filter(Boolean);
  const name = PAGES[parts[0]] ? parts[0] : 'health';
  const next = name === 'trips' && parts[1] ? Trip : PAGES[name];
  if (page && page.leave) page.leave();
  clearInterval(pageTimer);
  page = next;
  const navName = name === 'settings' ? 'device' : name;
  $$('[data-nav]').forEach(a => {
    const on = a.dataset.nav === navName;
    a.classList.toggle('on', on);
    if (on) a.setAttribute('aria-current', 'page');
    else a.removeAttribute('aria-current');
  });
  window.scrollTo(0, 0);
  page.enter(parts[1] ? decodeURIComponent(parts[1]) : null);
  pageTimer = setInterval(() => {
    if (document.visibilityState === 'visible' && page.every && page.tick && !S.away) page.tick();
  }, page.every || 4000);
}

window.addEventListener('hashchange', route);
document.addEventListener('visibilitychange', () => { if (document.visibilityState === 'visible') pollStatus(); });
setInterval(() => { if (document.visibilityState === 'visible') pollStatus(); }, 2000);
route();
pollStatus();
})();
