// Self-contained dashboard (no CDN — works on the ESP32's own access point)
#pragma once
static const char DASHBOARD_HTML[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>CondLogger</title>
<style>
:root{--bg:#f6f7f9;--card:#fff;--ink:#1d2330;--mute:#6b7383;--line:#e3e6eb;--a:#1f6feb;--b:#d9480f;--ok:#2b8a3e;--bad:#c92a2a}
@media(prefers-color-scheme:dark){:root{--bg:#12151b;--card:#1b2029;--ink:#e6e9ef;--mute:#9099a8;--line:#2c333f;--a:#5a9cff;--b:#ff8a50}}
*{box-sizing:border-box}body{margin:0;font:15px/1.4 system-ui,sans-serif;background:var(--bg);color:var(--ink)}
header{display:flex;align-items:center;gap:12px;padding:14px 20px;border-bottom:1px solid var(--line)}
h1{font-size:17px;margin:0;font-weight:600}.pill{font-size:12px;padding:2px 9px;border-radius:99px;color:#fff}
main{max-width:1100px;margin:0 auto;padding:18px;display:grid;gap:14px}
.row{display:grid;grid-template-columns:repeat(auto-fit,minmax(170px,1fr));gap:14px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px 16px}
.k{font-size:12px;color:var(--mute);text-transform:uppercase;letter-spacing:.04em}
.v{font-size:32px;font-weight:600;font-variant-numeric:tabular-nums}.v small{font-size:15px;color:var(--mute);font-weight:400}
canvas{width:100%;height:340px;display:block}
.legend{display:flex;gap:16px;font-size:13px;color:var(--mute)}.sw{display:inline-block;width:12px;height:3px;margin-right:6px;vertical-align:middle}
button,select{font:inherit;padding:6px 12px;border-radius:7px;border:1px solid var(--line);background:var(--card);color:var(--ink);cursor:pointer}
button.p{background:var(--a);border-color:var(--a);color:#fff}
table{width:100%;border-collapse:collapse;font-size:14px}td,th{padding:6px 4px;border-bottom:1px solid var(--line);text-align:left}
.mute{color:var(--mute);font-size:13px}
</style></head><body>
<header><h1>EX2000RS · TCS3020 Conductivity Logger</h1><span id="link" class="pill">…</span><span class="mute" id="clock"></span></header>
<main>
 <div class="row">
  <div class="card"><div class="k">Main value</div><div class="v"><span id="val">–</span> <small id="unit"></small></div></div>
  <div class="card"><div class="k">Temperature</div><div class="v"><span id="tmp">–</span> <small>°C</small></div></div>
  <div class="card"><div class="k">Transmitter</div><div class="v" style="font-size:20px" id="st">–</div><div class="mute" id="al"></div></div>
  <div class="card"><div class="k">Window stats (value)</div><div class="mute" id="stats" style="font-size:14px;color:var(--ink)">–</div></div>
 </div>
 <div class="card">
  <div style="display:flex;justify-content:space-between;align-items:center;margin-bottom:8px">
   <div class="legend"><span><i class="sw" style="background:var(--a)"></i>Value</span><span><i class="sw" style="background:var(--b)"></i>Temperature</span></div>
   <select id="win"><option value="60">1 min</option><option value="300" selected>5 min</option><option value="900">15 min</option></select>
  </div>
  <canvas id="c"></canvas>
 </div>
 <div class="row">
  <div class="card">
   <div class="k">Device log (flash)</div>
   <p class="mute" id="fsinfo"></p>
   <button class="p" onclick="location='/download'">Download current CSV</button>
   <button onclick="newSession()">Start new file</button>
   <table id="files" style="margin-top:10px"></table>
  </div>
  <div class="card">
   <div class="k">Browser recording (unlimited length)</div>
   <p class="mute">Records every sample to this browser tab while it stays open, then saves a CSV with the same columns. Use it for runs longer than the device's flash can hold.</p>
   <button id="rec" onclick="toggleRec()">● Start recording</button> <span class="mute" id="recn"></span>
  </div>
 </div>
 <p class="mute" id="diag"></p>
</main>
<script>
const $=id=>document.getElementById(id);
const STATUS={0:'Hold',1:'Measuring',65535:'No comms'};
const AL=['Lo alarm','Hi alarm','mA high','mA low','Temp range','Meas range','RLY1','RLY2','Wash'];
let hist=[],unit='',lastU=-1,rec=null;
const css=n=>getComputedStyle(document.documentElement).getPropertyValue(n).trim();

async function j(u,o){const r=await fetch(u,o);return r.json()}
async function init(){
  fetch('/api/settime?ms='+Date.now(),{method:'POST'}).catch(()=>{});
  try{hist=await j('/api/history')}catch(e){}
  if(hist.length) lastU=hist[hist.length-1].u;
  files(); setInterval(tick,1000); setInterval(files,15000); tick();
}
async function tick(){
  let d; try{d=await j('/api/latest')}catch(e){$('link').textContent='offline';$('link').style.background=css('--bad');return}
  const s=d.sample; unit=d.unit;
  if(s.u!==lastU){hist.push(s);lastU=s.u;if(hist.length>2000)hist.shift();if(rec)recAdd(s)}
  const ok=s.ok;
  $('link').textContent=ok?'Modbus OK':'No response';$('link').style.background=ok?css('--ok'):css('--bad');
  $('val').textContent=ok?fmt(s.v):'–';$('unit').textContent=unit;$('tmp').textContent=ok?s.T.toFixed(2):'–';
  $('st').textContent=STATUS[s.st]??s.st;
  $('al').textContent=AL.filter((_,i)=>s.al>>i&1).join(' · ')||'No alarms';
  $('clock').textContent=d.clock?new Date(s.t).toISOString().replace('T',' ').slice(0,19)+' UTC':'clock not set';
  $('fsinfo').textContent=`Writing ${d.file} · flash ${(d.fsUsed/1024).toFixed(0)} / ${(d.fsTotal/1024).toFixed(0)} kB`+(d.logFull?' · FULL':'');
  $('diag').textContent=`samples ${d.n} · comm errors ${d.errors} · cell constant ${d.cellK??'?'}`;
  draw();
}
const fmt=v=>Math.abs(v)>=100?v.toFixed(1):Math.abs(v)>=10?v.toFixed(2):v.toFixed(3);

function draw(){
  const c=$('c'),dpr=devicePixelRatio||1,W=c.clientWidth,H=c.clientHeight;
  c.width=W*dpr;c.height=H*dpr;const g=c.getContext('2d');g.scale(dpr,dpr);g.clearRect(0,0,W,H);
  const n=+$('win').value,pts=hist.filter(p=>p.ok).slice(-n);
  const L=56,R=50,T=10,B=24,pw=W-L-R,ph=H-T-B;
  g.font='12px system-ui';g.fillStyle=css('--mute');g.strokeStyle=css('--line');g.lineWidth=1;
  if(pts.length<2){g.fillText('waiting for data…',L+10,T+20);$('stats').textContent='–';return}
  const rng=a=>{let lo=Math.min(...a),hi=Math.max(...a);if(hi-lo<1e-9){lo-=0.5;hi+=0.5}const p=(hi-lo)*.08;return[lo-p,hi+p]};
  const vs=pts.map(p=>p.v),ts=pts.map(p=>p.T),[v0,v1]=rng(vs),[t0,t1]=rng(ts);
  const x=i=>L+pw*(i+n-pts.length)/(n-1);   // newest point at right edge
  for(let k=0;k<=4;k++){const y=T+ph*k/4;g.beginPath();g.moveTo(L,y);g.lineTo(L+pw,y);g.stroke();
    g.textAlign='right';g.fillText(fmt(v1-(v1-v0)*k/4),L-6,y+4);g.textAlign='left';g.fillText((t1-(t1-t0)*k/4).toFixed(1),L+pw+6,y+4)}
  g.textAlign='center';g.fillText(`last ${n>=120?n/60+' min':n+' s'} · ${unit} (left) · °C (right)`,L+pw/2,H-6);
  const line=(arr,lo,hi,col)=>{g.strokeStyle=col;g.lineWidth=2;g.beginPath();
    arr.forEach((v,i)=>{const X=x(i),Y=T+ph*(1-(v-lo)/(hi-lo));i?g.lineTo(X,Y):g.moveTo(X,Y)});g.stroke()};
  line(ts,t0,t1,css('--b'));line(vs,v0,v1,css('--a'));
  const mean=vs.reduce((a,b)=>a+b,0)/vs.length,sd=Math.sqrt(vs.reduce((a,b)=>a+(b-mean)**2,0)/vs.length);
  $('stats').innerHTML=`min ${fmt(Math.min(...vs))}<br>max ${fmt(Math.max(...vs))}<br>mean ${fmt(mean)}<br>σ ${sd.toPrecision(3)} ${unit}`;
}
async function files(){
  let f=[];try{f=await j('/api/files')}catch(e){return}
  $('files').innerHTML='<tr><th>File</th><th>Size</th><th></th></tr>'+f.map(x=>`<tr><td>${x.name}</td><td>${(x.size/1024).toFixed(1)} kB</td>
   <td><a href="/download?f=${x.name}">download</a> · <a href="#" onclick="del('${x.name}');return false">delete</a></td></tr>`).join('');
}
async function del(f){if(!confirm('Delete '+f+'?'))return;await fetch('/api/delete?f='+f,{method:'POST'});files()}
async function newSession(){await fetch('/api/newsession',{method:'POST'});files()}
const HDR='timestamp_utc,epoch_ms,uptime_ms,value,unit,temperature_C,status,alarms_hex,modbus_ok\n';
function recAdd(s){const iso=s.t?new Date(s.t).toISOString():'';
  rec.push(s.ok?`${iso},${s.t},${s.u},${s.v},${unit},${s.T},${s.st},${s.al.toString(16).toUpperCase().padStart(3,'0')},1\n`:`${iso},${s.t},${s.u},,,,,,0\n`);
  $('recn').textContent=rec.length+' rows'}
function toggleRec(){
  if(!rec){rec=[];$('rec').textContent='■ Stop & save CSV';return}
  const b=new Blob([HDR,...rec],{type:'text/csv'}),a=document.createElement('a');
  a.href=URL.createObjectURL(b);a.download='condlog_browser_'+new Date().toISOString().replace(/[:.]/g,'-')+'.csv';a.click();
  rec=null;$('rec').textContent='● Start recording';$('recn').textContent='';
}
$('win').onchange=draw;addEventListener('resize',draw);init();
</script></body></html>)HTML";
