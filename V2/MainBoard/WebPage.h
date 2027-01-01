// WebPage.h - the one page the printer serves. Plain HTML and script, nothing loaded from elsewhere.
#pragma once
#include <pgmspace.h>

static const char WEB_PAGE[] PROGMEM = R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>UV printer</title><style>
body{font:16px system-ui,sans-serif;margin:0 auto;max-width:44rem;padding:1rem;color:#14233b;background:#f4f7fb}
h1{font-size:1.4rem;margin:.2rem 0 1rem}h2{font-size:1.05rem;margin:0 0 .6rem}section{background:#fff;border:1px solid #d5deea;border-radius:8px;padding:1rem;margin-bottom:1rem}
button{font:inherit;padding:.4rem .8rem;border:1px solid #1d4f91;border-radius:6px;background:#fff;color:#1d4f91;cursor:pointer}
button.stop{background:#b3261e;border-color:#b3261e;color:#fff}button:disabled{opacity:.45}
li{display:flex;gap:.5rem;align-items:center;padding:.3rem 0;border-top:1px solid #e6ecf4}li span{flex:1;overflow-wrap:anywhere}ul{list-style:none;padding:0;margin:0}
progress{width:100%;height:1rem}textarea{width:100%;height:18rem;box-sizing:border-box;font:13px ui-monospace,monospace}
.bad{color:#b3261e}#msg{position:sticky;bottom:0;background:#f4f7fb;padding:.4rem 0;min-height:1.3em}</style></head><body><h1>UV printer</h1>
<section><h2 id="what">Connecting...</h2><progress id="bar" max="100" value="0" hidden></progress><p id="more"></p><p id="warn" class="bad"></p>
<button class="stop" id="stop" hidden>Stop the print</button></section>
<section><h2>Pictures</h2><p>Offering a picture makes the printer ask for confirmation on its own panel.</p><ul id="prints"></ul></section>
<section><h2>Exposure tables</h2><ul id="luts"></ul></section>
<section><h2>Add a file</h2><p>A .bmp picture (8 or 24 bit, one pixel per dot) or a .txt exposure table (16 values in seconds).</p>
<input type="file" id="file" accept=".bmp,.txt"> <button id="send">Upload</button></section>
<section><h2>Settings</h2><textarea id="cfg" spellcheck="false" aria-label="Settings"></textarea><button id="save">Save settings</button> <span>Wi-Fi changes need a restart.</span><p><a href="/light.csv">Last LED measurement</a> (table of light at each point of each square)</p></section>
<p id="msg" role="status"></p><script>
const $=i=>document.getElementById(i);let lut='',was;
const say=(t,bad)=>{$('msg').textContent=t;$('msg').className=bad?'bad':''};
async function post(u,d,f){try{const r=await fetch(u,{method:'POST',headers:{'X-Printer':'1'},body:f||new URLSearchParams(d||{})});const t=await r.text();say(t=='ok'?'Done.':t,!r.ok);return r.ok}catch(e){say('The printer does not answer.',1)}}
function row(n,bs){const l=document.createElement('li'),s=document.createElement('span');s.textContent=n;l.append(s);for(const[t,f]of bs){const b=document.createElement('button');b.textContent=t;b.onclick=f;l.append(b)}return l}
async function files(){const j=await(await fetch('/files')).json();const del=n=>['Delete',async()=>{if(confirm('Delete '+n+'?')&&await post('/delete',{name:n}))files()}];
$('prints').replaceChildren(...j.prints.map(n=>row(n,[['Offer to print',()=>post('/offer',{name:n})],del(n)])));
$('luts').replaceChildren(...j.luts.map(n=>row(n+(n==lut?' (in use)':''),[['Use',async()=>{if(await post('/lut',{name:n})){lut=n;files()}}],del(n)])))}
const time=s=>s>=3600?Math.floor(s/3600)+' h '+Math.floor(s/60%60)+' min':Math.floor(s/60)+' min '+s%60+' s';
async function tick(){try{const s=await(await fetch('/status')).json();
$('what').textContent=s.estop?'Emergency stop':s.busy?(s.file?s.file+': ':'')+s.doing:s.error?'Stopped: '+s.error:s.staged?'Waiting at the panel: '+s.staged:s.note||'Ready';
$('bar').hidden=!s.lines||!s.busy;$('bar').value=s.pct;$('stop').hidden=!s.busy;
$('more').textContent=(s.busy&&s.lines?`Line ${s.line} of ${s.lines}, about ${time(s.left)} left. `:'')+`Table: ${s.lut||'none'}. X ${s.x} mm, Y ${s.y} mm, LEDs ${s.ledC} °C.`;
$('warn').textContent=[s.head,s.warn].filter(Boolean).join('. ');
if(was===undefined||lut!=s.lut){lut=s.lut;was=1;files()}}catch(e){$('what').textContent='The printer does not answer'}setTimeout(tick,1500)}
$('stop').onclick=()=>post('/cancel');
$('send').onclick=async()=>{const f=$('file').files[0];if(!f)return say('Choose a file first.',1);const d=new FormData();d.append('file',f,f.name);say('Uploading...');if(await post('/upload',0,d))files()};
$('save').onclick=()=>post('/config',{text:$('cfg').value});
fetch('/config').then(r=>r.text()).then(t=>$('cfg').value=t);tick();
</script></body></html>)HTML";
