const G = require(__dirname+'/../knowledge/guide.js');
G.load(require(__dirname+'/../knowledge/guide.json'));
const fmt = (v,u)=> (Math.round(v*10)/10)+(u?' '+u:'');
let fails=0; const ok=(c,m)=>{ if(!c){fails++;console.log('FAIL',m);} };
let x=G.reading('coolant_temp',{name:'Coolant temperature',unit:'°C'},{min:20,avg:88,max:119},fmt);
ok(x.verdict==='high' && x.causes.length>3 && x.urgency, 'coolant high'); console.log(x.verdictText);
x=G.reading('coolant_temp',{unit:'°C'},{min:20,avg:80,max:96},fmt); ok(x.verdict==='normal' && x.watch.length===2,'coolant normal');
x=G.reading('timing_c3',{name:'Ignition timing, cylinder 3',unit:'°'},{min:-2,avg:10,max:20},fmt); ok(x.what.includes('BMW'),'per-cylinder ref');
x=G.reading('fuel_trim_b1',{unit:'%'},{min:-3,avg:12,max:20},fmt); ok(x.verdict==='high' && x.check[0].includes('idle'),'trim high');
x=G.reading('some_obdb_reading',{name:'Brake vacuum voltage',about:''},{min:1,avg:2,max:3},fmt); ok(x.verdict==='none' && x.what.length>20,'fallback');
x=G.reading('lp_fuel_pressure',{unit:'kPa'},{min:280,avg:500,max:560},fmt); ok(x.verdict==='low','lp low');
ok(G.check('boost_under_target').first.length===3 && G.check('boost_under_target').urgencyText,'check');
ok(G.code('p0302').causes[0].includes('coil') && G.code('P0302').urgency==='soon','code');
ok(G.code('P1234').fallback.length>10,'maker code');
ok(G.html(G.reading('coolant_temp',{unit:'°C'},{min:20,avg:88,max:119},fmt)).includes('<ol>'),'html');
ok(!G.html(G.reading('x',{name:'<script>',about:'<b>'},null,fmt)).includes('<b>'),'escaped');
// every reading in every profile resolves (refs) and every check has first steps
const fs=require('fs'); const guide=require(__dirname+'/../knowledge/guide.json');
for (const k of Object.keys(guide.signals)) { let e=guide.signals[k], d=0; while(e&&e.ref&&d<4){e=guide.signals[e.ref];d++;} ok(e && e.what, 'resolves '+k); }
const ids=new Set(); for (const f of fs.readdirSync(__dirname+'/../profiles')) { if(!f.endsWith('.json'))continue; const p=JSON.parse(fs.readFileSync(__dirname+'/../profiles/'+f)); for(const m of p.monitors||[]) if(!m.watch) ids.add(m.id); /* a watched figure is never a finding, so it has no first steps */ for (const s of p.signals||[]) if(!s.tier && !guide.signals[s.id]) console.log('  no guide entry for reading', s.id); }
for (const id of ids) ok(guide.checks[id], 'check guidance for '+id);
x=G.reading('coolant_temp',{unit:'°C'},{min:20,avg:40,max:55},fmt,{warm:false}); ok(x.verdict==='none' && /warm/.test(x.verdictText),'not judged while cold');
x=G.reading('coolant_temp',{unit:'°C'},{min:20,avg:40,max:55},(v,u)=>u==='°C'?Math.round(v*9/5+32)+' °F':v+' '+u,{}); ok(/221 °F to 230 °F/.test(x.note),'figures in sentences follow the reader\'s units: '+x.note);
ok(!/\{[0-9]/.test(JSON.stringify(G.check('coolant_overheat',fmt))),'check text has no raw tokens');
console.log(fails? fails+' failed':'guide tests passed');
process.exit(fails?1:0);
