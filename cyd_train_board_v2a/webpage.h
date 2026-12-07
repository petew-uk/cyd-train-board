#pragma once
// Settings page served by the board (plain HTTP, home network use).

static const char PAGE[] PROGMEM = R"rawliteral(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>Train Board</title>
<style>
:root{--bg:#10151b;--card:#18202a;--line:#2a3643;--fg:#e8edf2;--dim:#8fa0b3;--acc:#ffb000;--ok:#3ddc84;--bad:#ff5a5a}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:16px/1.4 system-ui,Segoe UI,Roboto,sans-serif}
main{max-width:680px;margin:0 auto;padding:16px}
h1{font-size:1.3rem;margin:.2em 0 .8em}
h2{font-size:.8rem;letter-spacing:.08em;text-transform:uppercase;color:var(--dim);margin:0 0 .6em}
section{background:var(--card);border:1px solid var(--line);border-radius:10px;padding:14px;margin-bottom:14px}
label{display:block;margin:.7em 0 .25em;color:var(--dim);font-size:.9rem}
input[type=text],select{width:100%;padding:10px;border-radius:8px;border:1px solid var(--line);background:#0e141a;color:var(--fg);font-size:1rem}
input[type=text]{text-transform:uppercase}
input[type=range]{width:100%}
.row{display:flex;gap:10px}.row>*{flex:1}
.chk{display:flex;align-items:center;gap:8px;margin:.6em 0;color:var(--fg)}
button{padding:11px 16px;border-radius:8px;border:0;font-size:1rem;cursor:pointer;background:var(--acc);color:#111;font-weight:600}
button.alt{background:#2a3643;color:var(--fg)}
#msg{margin-left:10px;font-size:.95rem}
.ok{color:var(--ok)}.bad{color:var(--bad)}
table{width:100%;border-collapse:collapse;font-size:.92rem;margin-top:.6em}
td,th{padding:5px 4px;border-bottom:1px solid var(--line);text-align:left}
th{color:var(--dim);font-weight:500;font-size:.8rem}
td.calls{color:var(--dim);font-size:.82rem;padding-top:0}
.dim{color:var(--dim);font-size:.85rem}
.hint{color:var(--dim);font-size:.82rem;margin-top:.3em}
</style></head><body><main>
<h1>Train departure board</h1>

<section>
<h2>Now showing</h2>
<div id="now">Loading...</div>
<div id="meta" class="dim"></div>
<table id="svc"></table>
</section>

<form id="f" autocomplete="off">
<section>
<h2>Board</h2>
<div class="row">
 <div><label for="crs">Station code</label>
  <input type="text" id="crs" name="crs" maxlength="3" placeholder="PRE" required></div>
 <div><label for="board">Show</label>
  <select id="board" name="board"><option value="dep">Departures</option><option value="arr">Arrivals</option></select></div>
</div>
<div class="row">
 <div><label for="scope">View</label>
  <select id="scope" name="scope"><option value="all">Whole station</option><option value="plat">Single platform</option></select></div>
 <div><label for="plat">Platform</label>
  <input type="text" id="plat" name="plat" maxlength="4" placeholder="3"></div>
</div>
<div id="aheadRow">
 <label for="ahead">Whole station look-ahead</label>
 <select id="ahead" name="ahead">
  <option value="0">Next 8 trains (one page)</option>
  <option value="1">Next hour - pages of 7, each held 30 s</option>
  <option value="2">Next 2 hours - pages of 7, each held 30 s</option>
 </select>
</div>
<div id="platHint" class="hint">Single platform shows the 1st, 2nd and 3rd train in turn, with a scrolling list of every stop.</div>
<label for="refresh">Update from National Rail every <b id="rv"></b></label>
<input type="range" id="refresh" name="refresh" min="30" max="60" step="5">
</section>

<section>
<h2>Screen and lights</h2>
<label for="bright">Brightness <b id="bv"></b></label>
<input type="range" id="bright" name="bright" min="5" max="100" step="5">
<label class="chk"><input type="checkbox" id="invert" name="invert" value="1"> Invert colours (leave ticked unless the screen is hard to read)</label>
<label class="chk"><input type="checkbox" id="flip" name="flip" value="1"> Rotate screen 180&deg;</label>
<label class="chk"><input type="checkbox" id="ledflash" name="ledflash" value="1"> Flash the green LED for half a second when new data arrives</label>
</section>

<button type="submit">Save</button>
<button type="button" class="alt" id="now_btn">Refresh now</button>
<span id="msg"></span>
</form>

<p class="hint">Station codes are the three-letter National Rail codes, e.g. PRE Preston, LOH Lostock Hall, MAN Manchester Piccadilly.</p>
</main>
<script>
const $=s=>document.querySelector(s),f=$('#f');
function sync(){
 const p=f.scope.value==='plat';
 f.plat.disabled=!p;
 $('#aheadRow').style.display=p?'none':'';
 $('#platHint').style.display=p?'':'none';
 $('#rv').textContent=f.refresh.value+' s';
 $('#bv').textContent=f.bright.value+'%';
}
function say(t,ok){const m=$('#msg');m.textContent=t;m.className=ok?'ok':'bad';setTimeout(()=>{m.textContent=''},4000)}
async function loadCfg(){
 const c=await(await fetch('/api/config')).json();
 f.crs.value=c.crs;f.board.value=c.board;f.scope.value=c.scope;f.plat.value=c.plat;
 f.ahead.value=c.ahead;f.refresh.value=c.refresh;f.bright.value=c.bright;
 f.flip.checked=c.flip;f.invert.checked=c.invert;f.ledflash.checked=c.ledflash;sync();
}
function cell(tr,t,tag,span){const e=document.createElement(tag||'td');e.textContent=t;if(span)e.colSpan=span;tr.appendChild(e);return e}
async function status(){
 try{
  const s=await(await fetch('/api/status')).json();
  $('#now').textContent=s.station+' - '+s.title;
  let m='Updated '+(s.updated||'never')+' · every '+s.refresh+' s · '+s.ip+' · WiFi '+s.rssi+' dBm';
  if(s.error)m+=' · Last error: '+s.error;
  $('#meta').textContent=m;
  const t=$('#svc');t.textContent='';
  if(s.services.length){
   const h=document.createElement('tr');
   ['Time',s.arr?'From':'To','Plat','Status','Coaches'].forEach(x=>cell(h,x,'th'));t.appendChild(h);
   s.services.forEach(v=>{
    const r=document.createElement('tr');
    [v.t,v.p,v.pl||'-',v.s,v.c||'-'].forEach(x=>cell(r,x));t.appendChild(r);
    if(v.calls){const r2=document.createElement('tr');const c=cell(r2,(s.arr?'From: ':'Calling at: ')+v.calls,'td',5);c.className='calls';t.appendChild(r2)}
   });
  }
 }catch(e){$('#now').textContent='Board not reachable'}
}
f.addEventListener('change',sync);f.addEventListener('input',sync);
let bt=null;
f.bright.addEventListener('input',()=>{
 clearTimeout(bt);
 bt=setTimeout(()=>{fetch('/api/brightness',{method:'POST',body:new URLSearchParams({b:f.bright.value})}).catch(()=>{})},120);
});
f.addEventListener('submit',async ev=>{
 ev.preventDefault();
 try{
  const r=await fetch('/api/config',{method:'POST',body:new URLSearchParams(new FormData(f))});
  const j=await r.json();
  if(j.ok){say('Saved',true);setTimeout(status,1500)}else say(j.error,false);
 }catch(e){say('Could not reach the board',false)}
});
$('#now_btn').addEventListener('click',async()=>{
 try{await fetch('/api/refresh',{method:'POST'});say('Refreshing...',true);setTimeout(status,2500)}catch(e){say('Could not reach the board',false)}
});
loadCfg();status();setInterval(status,5000);
</script></body></html>)rawliteral";
