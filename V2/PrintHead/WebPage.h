// WebPage.h - the status / console page served at /. Plain HTML + JS, no external files (works on the AP with no internet).
#pragma once
#include <pgmspace.h>

static const char WEB_PAGE[] PROGMEM = R"HTML(<!DOCTYPE html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Cyanotype head</title>
<style>
:root{--bg:#f6f7f9;--card:#fff;--ink:#1d2330;--mute:#6b7280;--line:#e3e6eb;--ok:#1f8a4c;--warn:#b7791f;--bad:#c0392b;--acc:#2456c9}
@media (prefers-color-scheme:dark){:root{--bg:#12151b;--card:#1b2029;--ink:#e6e9ef;--mute:#9aa3b2;--line:#2b313d;--acc:#7aa2ff}}
*{box-sizing:border-box}body{margin:0;font:14px/1.45 system-ui,sans-serif;background:var(--bg);color:var(--ink)}
header{display:flex;gap:12px;align-items:center;padding:10px 16px;border-bottom:1px solid var(--line);background:var(--card);position:sticky;top:0;z-index:2}
header h1{font-size:16px;margin:0;font-weight:600}.pill{padding:2px 9px;border-radius:999px;font-size:12px;border:1px solid var(--line)}
.ok{color:var(--ok)}.warn{color:var(--warn)}.bad{color:var(--bad)}.mute{color:var(--mute)}
main{display:grid;grid-template-columns:repeat(auto-fit,minmax(300px,1fr));gap:12px;padding:12px 16px}
.card{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:12px 14px}
.card h2{font-size:13px;text-transform:uppercase;letter-spacing:.04em;color:var(--mute);margin:0 0 8px}
.kv{display:grid;grid-template-columns:auto 1fr;gap:3px 12px}.kv b{font-weight:500;color:var(--mute)}
table{width:100%;border-collapse:collapse;margin-top:8px}td,th{padding:3px 4px;text-align:right;border-bottom:1px solid var(--line)}th:first-child,td:first-child{text-align:left}
th{font-weight:500;color:var(--mute)}
#console{grid-column:1/-1}.btns{display:flex;flex-wrap:wrap;gap:6px;margin-bottom:8px}
button{font:inherit;padding:5px 10px;border-radius:7px;border:1px solid var(--line);background:var(--bg);color:var(--ink);cursor:pointer}
button:hover{border-color:var(--acc)}button.danger{color:var(--bad)}
form{display:flex;gap:6px}input{flex:1;font:13px ui-monospace,monospace;padding:7px 9px;border-radius:7px;border:1px solid var(--line);background:var(--bg);color:var(--ink)}
pre{margin:8px 0 0;height:420px;overflow:auto;background:var(--bg);border:1px solid var(--line);border-radius:8px;padding:8px;font:12px/1.4 ui-monospace,monospace;white-space:pre-wrap}
.flags span{display:inline-block;margin:2px 4px 0 0;padding:1px 7px;border-radius:6px;font-size:12px;border:1px solid var(--line)}
</style></head><body>
<header><h1>Cyanotype head</h1><span id="conn" class="pill">connecting</span><span id="busy" class="pill mute">idle</span><span id="ip" class="mute"></span></header>
<main>
<section class="card"><h2>LED driver</h2><div class="kv">
<b>Driver board</b><span id="pot"></span><b>LED_EN</b><span id="en"></span><b>Over-temp line</b><span id="alert"></span>
<b>LED board</b><span id="tLed"></span><b>Head board</b><span id="tHead"></span></div>
<table><thead><tr><th>Ch</th><th>Gate</th><th>Code</th><th>Set A</th><th>Sense A</th></tr></thead><tbody id="ch"></tbody></table></section>
<section class="card"><h2>Z axis</h2><div class="kv">
<b>Driver</b><span id="zfound"></span><b>Enabled</b><span id="zen"></span><b>Position</b><span id="zpos"></span>
<b>Z-max</b><span id="zmax"></span><b>Move +</b><span id="up"></span><b>Move &minus;</b><span id="down"></span></div>
<div class="flags" id="zflags"></div></section>
<section class="card"><h2>CR Touch</h2><div class="kv"><b>State</b><span id="plast"></span><b>Output</b><span id="pout"></span></div>
<h2 style="margin-top:14px">Last self-check</h2><div class="kv"><b>Result</b><span id="cres"></span><b>Counts</b><span id="ccnt"></span></div></section>
<section class="card"><h2>Wi-Fi</h2><div class="kv"><b>Network</b><span id="wnet"></span><b>Signal</b><span id="wsig"></span>
<b>Min / avg / max</b><span id="wstat"></span><b>Disconnects</b><span id="wdrop"></span></div>
<svg id="wspark" viewBox="0 0 300 70" preserveAspectRatio="none" style="width:100%;height:70px;margin-top:8px"></svg>
<div class="mute" style="font-size:12px">last 5 minutes, -40 dBm top to -90 dBm bottom; dashed line = -67 dBm</div></section>
<section class="card" id="txcard" style="grid-column:1/-1"><h2>Head commands</h2>
<div class="kv" style="grid-template-columns:auto 1fr auto 1fr auto 1fr;margin-bottom:6px"><b>State</b><span id="hstate"></span><b>Z</b><span id="hz"></span><b>Link</b><span id="hlink"></span><b>Faults</b><span id="hfault"></span><b>Frames</b><span id="hframes"></span></div>
<div class="btns"><button data-c="HOME">Home + reference</button><button data-c="PROBE">Probe here</button><button data-c="PARK">Park</button>
<button data-c="STATUS">Status</button><button data-c="CALINFO">Currents</button><button data-c="CONFIG">Config</button><button data-c="CLEAR">Clear faults</button><button data-c="HELP">Help</button>
<button id="abort" class="danger">ABORT</button></div>
<div style="max-height:260px;overflow:auto"><table><thead><tr><th>Time</th><th style="text-align:left">From</th><th style="text-align:left">Command</th><th style="text-align:left">Result</th><th>Took</th></tr></thead><tbody id="tx"></tbody></table></div></section>
<section class="card" id="console"><h2>Console</h2>
<div class="btns">
<button data-c="q">Quick check</button><button data-c="a">Full check</button><button data-c="F">Flags</button><button data-c="R">Reset flags</button>
<button data-c="m">Read currents</button><button data-c="A 300 64">Fire all 0.25 A</button><button data-c="z 800">Z +800</button><button data-c="z -800">Z &minus;800</button>
<button data-c="C p">Probe trigger test</button><button data-c="e">Watch switches</button><button data-c="N">Wi-Fi test</button><button data-c="l">List checks</button>
<button data-c="x" class="danger">All off</button></div>
<form id="f"><input id="cmd" placeholder="command, e.g. r accuracy   z -1600 800   w 1 128   C d" autocomplete="off"><button>Run</button></form>
<pre id="log"></pre></section>
</main>
<script>
const $=id=>document.getElementById(id);let next=0,hist=[],hi=0;
const yes=(b,t,f,cls)=>`<span class="${b?(cls||'ok'):'mute'}">${b?t:f}</span>`;
async function send(c){hist.unshift(c);hi=-1;try{const r=await fetch('/cmd',{method:'POST',headers:{'Content-Type':'application/x-www-form-urlencoded'},body:'c='+encodeURIComponent(c)});if(!r.ok)append('[web] '+await r.text()+'\n');}catch(e){append('[web] not sent\n');}}
function append(t){const l=$('log'),end=l.scrollTop+l.clientHeight>=l.scrollHeight-8;l.textContent+=t;if(l.textContent.length>200000)l.textContent=l.textContent.slice(-150000);if(end)l.scrollTop=l.scrollHeight;}
document.querySelectorAll('button[data-c]').forEach(b=>b.onclick=()=>send(b.dataset.c));
$('abort').onclick=()=>fetch('/abort',{method:'POST'});
let txNext=0;const SRC={L:'link',U:'USB',W:'web'};
async function pollTx(){try{const r=await(await fetch('/txlog?since='+txNext)).json();txNext=r.next;
$('hstate').textContent=r.state;$('hz').textContent=r.homed?r.z+' um':'not homed';$('hlink').innerHTML=r.link?'<span class="ok">active</span>':'<span class="mute">idle</span>';
$('hfault').innerHTML=r.faults?`<span class="bad">0x${r.faults.toString(16)}</span>`:'<span class="ok">none</span>';$('hframes').textContent=`${r.rxGood} good / ${r.rxBad} bad`;
const tb=$('tx');r.entries.forEach(e=>{const tr=document.createElement('tr');const ok=e.res.startsWith('OK');
tr.innerHTML=`<td>${(e.t/1000).toFixed(1)} s</td><td style="text-align:left">${SRC[e.src]||e.src}</td><td style="text-align:left;font-family:ui-monospace,monospace">${e.cmd}</td><td style="text-align:left" class="${ok?'':'bad'}">${e.res}</td><td>${e.ms} ms</td>`;tb.prepend(tr);});
while(tb.rows.length>200)tb.deleteRow(-1);}catch(e){}setTimeout(pollTx,1000);}
$('f').onsubmit=e=>{e.preventDefault();const c=$('cmd').value.trim();if(c){send(c);$('cmd').value='';}};
$('cmd').onkeydown=e=>{if(e.key==='ArrowUp'&&hi<hist.length-1){$('cmd').value=hist[++hi];e.preventDefault();}if(e.key==='ArrowDown'){$('cmd').value=hi>0?hist[--hi]:'';hi=Math.max(hi-1,-1);e.preventDefault();}};
async function pollLog(){try{const r=await(await fetch('/log?from='+next)).json();if(r.text)append(r.text);next=r.next;$('conn').textContent='connected';$('conn').className='pill ok';}catch(e){$('conn').textContent='offline';$('conn').className='pill bad';}setTimeout(pollLog,400);}
function zflags(g,d){const f=[];if(g&4)f.push(['no 24 V','bad']);if(g&2)f.push(['driver error','bad']);if(g&1)f.push(['reset seen','mute']);
if(d&2)f.push(['OVER-TEMP','bad']);else if(d&1)f.push(['temp warning','warn']);if(d&0x14)f.push(['coil A short','bad']);if(d&0x28)f.push(['coil B short','bad']);
if(d&0x40)f.push(['coil A open','warn']);if(d&0x80)f.push(['coil B open','warn']);f.push([(d>>>31)&1?'standstill':'moving','mute']);f.push([(d>>>30)&1?'StealthChop':'SpreadCycle','mute']);f.push(['current '+((d>>>16)&31)+'/31','mute']);
return f.map(x=>`<span class="${x[1]}">${x[0]}</span>`).join('');}
async function pollStatus(){try{const s=await(await fetch('/status')).json();
$('busy').textContent=s.busy?'running: '+s.running+(s.queued?' (+'+s.queued+' queued)':''):'idle';$('busy').className='pill '+(s.busy?'warn':'mute');$('ip').textContent=s.ip||'';
if(s.led){const L=s.led;$('pot').innerHTML=yes(L.pot,'answering','NOT answering','ok');$('en').innerHTML=yes(L.en,'ON','off','warn');
$('alert').innerHTML=L.alert?'<span class="ok">normal</span>':'<span class="bad">LOW: LEDs held off</span>';
$('tLed').textContent=L.tLed==null?'no sensor':L.tLed.toFixed(1)+' °C';$('tHead').textContent=L.tHead==null?'no sensor':L.tHead+' °C';
$('ch').innerHTML=L.ch.map((c,i)=>`<tr><td>${i+1}</td><td>${yes(c.gate,'on','off','warn')}</td><td>${c.code}</td><td>${c.model.toFixed(3)}</td><td>${c.amps.toFixed(3)}</td></tr>`).join('');}
if(s.z){const Z=s.z;$('zfound').innerHTML=yes(Z.found,'TMC2209 answering','not answering (24 V?)');$('zen').innerHTML=yes(Z.en,'ON (holding)','off','warn');
$('zpos').textContent=Z.pos+' microsteps';$('zmax').innerHTML=Z.zmax?'<span class="warn">TRIGGERED</span>':'<span class="ok">open</span>';
$('up').innerHTML=Z.up?`<span class="bad">${Z.up}</span>`:'<span class="ok">free</span>';$('down').innerHTML=Z.down?`<span class="bad">${Z.down}</span>`:'<span class="ok">free</span>';
$('zflags').innerHTML=Z.found?zflags(Z.gstat,Z.ds)+(Z.toff==0?'<span class="bad">power stage off</span>':''):'';}
if(s.probe){$('plast').textContent=s.probe.last;$('pout').innerHTML=s.probe.out?`<span class="warn">high (${s.probe.deployed?'triggered or alarm':'unplugged or alarm'})</span>`:'<span class="ok">low (idle)</span>';}
if(s.wifi){const W=s.wifi;
if(W.mode==='sta'){const c=W.rssi>=-67?'ok':W.rssi>=-80?'warn':'bad';$('wnet').textContent=`${W.ssid} (channel ${W.ch})`;
$('wsig').innerHTML=`<span class="${c}">${W.rssi} dBm, ${W.q}</span>`;$('wstat').textContent=`${W.min} / ${W.avg.toFixed(1)} / ${W.max} dBm`;
$('wdrop').innerHTML=W.drops?`<span class="warn">${W.drops}</span>`:'<span class="ok">0</span>';
const h=W.hist||[],y=v=>Math.min(70,Math.max(0,(-40-v)*70/50));let d='';h.forEach((v,i)=>d+=(i?'L':'M')+(i*300/149).toFixed(1)+' '+y(v).toFixed(1));
$('wspark').innerHTML=`<line x1="0" x2="300" y1="${y(-67)}" y2="${y(-67)}" stroke="currentColor" stroke-dasharray="4 4" opacity=".35"/>`+(d?`<path d="${d}" fill="none" stroke="var(--acc)" stroke-width="1.5" vector-effect="non-scaling-stroke"/>`:'');}
else{$('wnet').textContent='own access point "CyanoHead"';$('wsig').innerHTML='<span class="mute">not measured on the access point</span>';$('wstat').textContent=`${W.clients} device${W.clients==1?'':'s'} connected`;$('wdrop').textContent='-';$('wspark').innerHTML='';}}
if(s.check){const C=s.check;$('cres').innerHTML=`<span class="${C.worst=='FAIL'?'bad':C.worst=='WARN'?'warn':C.worst=='PASS'?'ok':'mute'}">${C.worst}</span> <span class="mute">${C.when}</span>`;$('ccnt').textContent=`${C.pass} pass, ${C.warn} warn, ${C.fail} fail, ${C.skip} skip`;}
}catch(e){}setTimeout(pollStatus,1500);}
pollLog();pollStatus();pollTx();
</script></body></html>)HTML";
