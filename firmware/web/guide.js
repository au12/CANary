/* CANary's "What does this mean?" guide, shared word for word by the device's page and Glovebox.
 * SPDX-License-Identifier: GPL-3.0-or-later
 *
 *   CanaryGuide.load(json)                        the contents of guide.json
 *   CanaryGuide.reading(id, info, stats, fmt)     explain one reading
 *   CanaryGuide.check(id)                         what to check first for a check, and how soon
 *   CanaryGuide.code(code)                        causes and first steps for a trouble code
 *   CanaryGuide.html(explanation)                 the explanation as HTML, ready to show
 *
 * info:  { name, unit, about } of the reading, from the profile
 * stats: { min, avg, max } of one drive, in the profile's (metric) unit; leave out for no verdict
 * fmt:   function(value, unit) returning text in the reader's units, for example "104 °C" or "219 °F"
 * ctx:   optional { warm: true/false }: whether the engine was warm, for ranges that only apply then
 *
 * Figures inside the guide's sentences are written {113|°C}, so they too appear in the reader's units.
 *
 * Nothing here talks to a server: the guide works offline, and the same values always give the same
 * explanation. */
(function (root) {
    'use strict';
    var G = null;

    function esc(s) {
        return String(s == null ? '' : s).replace(/[&<>"']/g, function (c) {
            return { '&': '&amp;', '<': '&lt;', '>': '&gt;', '"': '&quot;', "'": '&#39;' }[c];
        });
    }

    function entry(id) {
        if (!G || !G.signals) return null;
        var e = G.signals[id];
        for (var depth = 0; e && e.ref && depth < 4; depth++) e = G.signals[e.ref];
        return e || null;
    }

    function figure(stats, basis) {
        if (!stats) return null;
        var pick = { max: stats.max, min: stats.min, avg: stats.avg }[basis];
        if (basis === 'absmax') pick = Math.max(Math.abs(stats.min), Math.abs(stats.max));
        return typeof pick === 'number' && isFinite(pick) ? pick : null;
    }

    var WORD = { max: 'highest', min: 'lowest', avg: 'average', absmax: 'largest' };

    /* {113|°C} in a sentence becomes 113 °C, or 235 °F, in the reader's units. */
    function figures(text, fmt) {
        return String(text || '').replace(/\{(-?[0-9.]+)\|([^}]*)\}/g, function (_, n, u) { return fmt(parseFloat(n), u); });
    }
    function figuresAll(x, fmt) {
        ['what', 'note', 'means', 'urgency', 'extra'].forEach(function (k) { if (x[k]) x[k] = figures(x[k], fmt); });
        ['causes', 'check', 'watch'].forEach(function (k) { if (x[k]) x[k] = x[k].map(function (t) { return figures(t, fmt); }); });
        return x;
    }

    function reading(id, info, stats, fmt, ctx) {
        info = info || {};
        ctx = ctx || {};
        fmt = fmt || function (v, u) { return (Math.round(v * 10) / 10) + (u ? ' ' + u : ''); };
        var e = entry(id);
        var out = { title: info.name || id, what: '', verdict: 'none', verdictText: '', means: '', causes: [], check: [], urgency: '', note: '', extra: '' };
        if (!e) {
            out.what = info.about || (G && G.fallback ? G.fallback.signal : '');
            return figuresAll(out, fmt);
        }
        out.what = e.what || info.about || '';
        out.extra = e.extra || '';
        var n = e.normal;
        if (n) {
            out.note = n.note || '';
            out.normalText = 'Usually ' + fmt(n.lo, info.unit) + ' to ' + fmt(n.hi, info.unit) + (n.when ? ' ' + n.when : '') + '.';
            var v = figure(stats, n.basis || 'avg');
            if (v !== null && n.gate === 'warm' && ctx.warm === false) {
                out.verdict = 'none';
                out.verdictText = 'The usual range applies once the engine is warm, and it was not warm yet.';
                v = null;
            }
            if (v !== null) {
                var said = 'On this drive the ' + (WORD[n.basis] || 'typical') + ' figure was ' + fmt(v, info.unit) + '.';
                var side = v > n.hi ? 'high' : v < n.lo ? 'low' : 'normal';
                // A drive's figure covers the whole drive, while the range assumes a condition
                // ("once warm", "at idle"). Only call it out when there is guidance for that side.
                if (side !== 'normal' && !e[side]) side = 'normal';
                out.verdict = side;
                out.verdictText = said + (side === 'normal' ? ' That is within the usual range.' : side === 'high' ? ' That is above the usual range.' : ' That is below the usual range.');
                if (side !== 'normal') {
                    var s = e[side];
                    out.means = s.means || '';
                    out.causes = s.causes || [];
                    out.check = s.check || [];
                    out.urgency = s.urgency || '';
                }
            }
        }
        if (out.verdict === 'none' || out.verdict === 'normal') {
            // Still say what a problem would look like, so the reader knows what to watch for.
            out.watch = [];
            ['high', 'low'].forEach(function (side) {
                if (e[side] && e[side].means) out.watch.push(e[side].means);
            });
        }
        return figuresAll(out, fmt);
    }

    function check(id, fmt) {
        var c = G && G.checks ? G.checks[id] : null;
        if (!c) return null;
        fmt = fmt || plain;
        return { first: (c.first || []).map(function (t) { return figures(t, fmt); }), urgency: c.urgency || '', urgencyText: G.urgency ? G.urgency[c.urgency] || '' : '' };
    }

    function plain(v, u) { return v + (u ? ' ' + u : ''); }

    function code(c) {
        var d = G && G.codes ? G.codes[String(c || '').toUpperCase()] : null;
        if (!d) return { causes: [], check: [], urgency: '', urgencyText: '', fallback: G && G.fallback ? G.fallback.code : '' };
        return { causes: d.causes || [], check: d.check || [], urgency: d.urgency || '', urgencyText: G.urgency ? G.urgency[d.urgency] || '' : '', fallback: '' };
    }

    function list(title, items, ordered) {
        if (!items || !items.length) return '';
        var tag = ordered ? 'ol' : 'ul';
        return '<div class="cg-list"><div class="cg-h">' + esc(title) + '</div><' + tag + '>' +
            items.map(function (x) { return '<li>' + esc(x) + '</li>'; }).join('') + '</' + tag + '></div>';
    }

    function html(x) {
        if (!x) return '';
        var parts = [];
        if (x.what) parts.push('<p class="cg-what">' + esc(x.what) + '</p>');
        if (x.normalText) parts.push('<p class="cg-normal">' + esc(x.normalText) + (x.note ? ' ' + esc(x.note) : '') + '</p>');
        if (x.verdictText) parts.push('<p class="cg-verdict cg-' + esc(x.verdict) + '">' + esc(x.verdictText) + '</p>');
        if (x.urgency) parts.push('<p class="cg-urgent">' + esc(x.urgency) + '</p>');
        if (x.means) parts.push('<p>' + esc(x.means) + '</p>');
        parts.push(list('Likely causes, most common first', x.causes, false));
        parts.push(list('What to check first', x.check, true));
        if (x.watch && x.watch.length) parts.push(list('What a problem would look like', x.watch, false));
        if (x.extra) parts.push('<p class="cg-extra">' + esc(x.extra) + '</p>');
        return parts.join('');
    }

    var api = {
        load: function (json) { G = json; return api; },
        loaded: function () { return !!G; },
        reading: reading, check: check, code: code, html: html
    };
    if (typeof module !== 'undefined' && module.exports) module.exports = api;
    root.CanaryGuide = api;
})(typeof window !== 'undefined' ? window : globalThis);
