// The web remote's page, served by the radio itself at http://<its address>/.
// One file, no outside links, so it works on a home network with no internet.
#pragma once
#include <pgmspace.h>

static const char WEB_PAGE[] PROGMEM = R"HTML(<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<meta name="theme-color" content="#08080a">
<title>Archy Radio</title>
<link rel="icon" href="data:,">
<style>
:root{--bg:#08080a;--card:#121417;--fg:#c8c8c8;--dim:#828282;--teal:#00aaa0;--btn:#005a60;--alert:#dc5046}
*{box-sizing:border-box}
body{margin:0;background:var(--bg);color:var(--fg);font:17px/1.45 system-ui,-apple-system,"Segoe UI",Roboto,sans-serif}
main{max-width:560px;margin:0 auto;padding:14px}
h1{font-size:20px;font-weight:400;color:var(--teal);margin:4px 0 12px;display:flex;justify-content:space-between;align-items:baseline}
h1 small{font-size:14px;color:var(--dim)}
nav{display:flex;gap:6px;margin-bottom:14px}
nav button{flex:1;padding:10px 4px;font-size:15px}
button,select,input{font:inherit;color:var(--fg);border-radius:10px;border:0;padding:10px 12px}
button{background:var(--btn);color:#ebebeb;cursor:pointer}
button,nav,li .t{-webkit-user-select:none;user-select:none;-webkit-touch-callout:none;-webkit-tap-highlight-color:transparent;touch-action:manipulation}
button.off{background:#1c2023;color:var(--dim)}
button.sm{padding:6px 11px;font-size:15px;flex:0 0 auto}
input,select{background:#1a1d20;width:100%}
input[type=range]{padding:0;accent-color:var(--teal);background:none;height:32px}
.card{background:var(--card);border-radius:14px;padding:14px;margin-bottom:12px}
.name{font-size:24px;color:#ebebeb;word-break:break-word}
.dim{color:var(--dim)}
.row{display:flex;gap:8px;align-items:center}
.row>*{flex:1}
.bar{height:6px;background:#282c30;border-radius:3px;overflow:hidden;margin-top:12px}
.bar i{display:block;height:100%;background:var(--teal);width:0}
ul{list-style:none;margin:0;padding:0}
li{display:flex;gap:6px;align-items:center;padding:5px 0}
li .t{flex:1;min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap;cursor:pointer}
li.on .t{color:var(--teal)}
.alert{color:var(--alert)}
.hide{display:none!important}
label{display:block;margin:10px 0 4px;color:var(--dim);font-size:15px}
.r{text-align:right}
</style></head><body><main>
<h1>Archy Radio <small id="ver"></small></h1>
<nav><button data-tab="now">Now</button><button data-tab="mine" class="off">Stations</button><button data-tab="browse" class="off">Browse</button><button data-tab="set" class="off">Settings</button></nav>
<div id="pinbar" class="card hide"><div class="dim" style="margin-bottom:10px">This radio has a PIN for its web remote.</div><button style="width:100%" onclick="signIn()">Enter the PIN</button></div>

<section id="now">
<div class="card">
<div class="name" id="name">Connecting…</div>
<div class="dim" id="title"></div>
<div class="row" style="margin-top:8px"><span id="status"></span><span class="dim r" id="where"></span></div>
<div class="bar"><i id="buf"></i></div>
</div>
<div class="card">
<div class="row"><button onclick="cmd('prev')">‹ Back</button><button onclick="cmd('next')">Next ›</button></div>
<label>Volume <span id="volv"></span></label>
<div class="row"><input type="range" id="vol" min="0" max="100"><button id="mute" class="sm off" onclick="cmd('mute')">Mute</button></div>
<button id="savenow" class="hide" style="width:100%;margin-top:12px" onclick="saveNow()">Save to My stations</button>
</div>
</section>

<section id="mine" class="hide">
<div class="card"><ul id="list"></ul>
<div id="dirty" class="row hide" style="margin-top:10px"><button onclick="saveList()">Save changes</button><button class="off" onclick="loadList()">Undo</button></div></div>
<div class="card"><label style="margin-top:0">Add a station</label>
<input id="an" placeholder="Name"><input id="au" placeholder="Stream link (http…)" style="margin-top:8px" inputmode="url" autocapitalize="off">
<button style="margin-top:8px;width:100%" onclick="addSt()">Add</button></div>
<div class="card row"><button class="off" onclick="dl()">Download list</button><button class="off" onclick="$('up').click()">Upload list</button>
<input type="file" id="up" accept=".txt,text/plain" class="hide"></div>
</section>

<section id="browse" class="hide">
<div class="card"><form class="row" onsubmit="search();return false"><input type="search" id="sq" placeholder="Search stations by name" maxlength="40" enterkeyhint="search" autocomplete="off"><button class="sm" style="padding:10px 16px">Search</button></form></div>
<div class="card"><div class="row"><select id="genre"></select><button class="sm" style="padding:10px 16px" onclick="loadChart()">Load</button></div>
<label style="display:flex;gap:8px;align-items:center"><input type="checkbox" id="us" style="width:auto"> USA only (genres)</label></div>
<div class="card"><div class="dim" id="ctitle">Search a name or pick a genre: the most played stations come up.</div><ul id="chart"></ul></div>
</section>

<section id="set" class="hide">
<div class="card">
<label style="margin-top:0">Brightness <span id="briv"></span></label><input type="range" id="bri" min="6" max="100">
<button id="scr" style="width:100%;margin-top:10px" onclick="cmd('screen',scrOff?1:0)">Screen off</button>
</div>
<div class="card">
<div class="row"><span>Battery</span><span class="r" id="bat"></span></div>
<div class="row"><span>Wi-Fi</span><span class="r" id="wifi"></span></div>
<label>Networks the radio remembers</label><ul id="nets"></ul></div>
<div class="card"><button class="off" style="width:100%" onclick="reboot()">Reboot the radio</button><div class="dim hide" id="rbt" style="margin-top:8px;font-size:15px">Restarting, back in about 20 seconds.</div></div>
<div class="card dim" style="font-size:15px">Add a network on the radio itself (w key), so passwords never travel over the web. A PIN for this page is set on the radio with the k key.</div>
</section>
</main>
<script>
const $=id=>document.getElementById(id);
let pin='',st={},mine=[],dirty=false,chart=[],chartTitle='',nets=[],scrOff=false,held=0,listRev=-1,listOk=false,listSeq=0,needPin=false;
try{pin=localStorage.arPin||''}catch(e){}
// Every call carries X-Radio (pages from elsewhere can't) and the PIN. A wrong or
// missing PIN asks once and retries once; cancel leaves a sign-in button.
function askPin(){const p=prompt('PIN for this radio (set with k on the radio)');if(p===null){setNeedPin(true);return false}
  pin=p.trim();try{localStorage.arPin=pin}catch(e){}return true}
function setNeedPin(on){needPin=on;$('pinbar').classList.toggle('hide',!on)}
function signIn(){if(askPin()){setNeedPin(false);start()}}
async function raw(u,opt={},again=true){
  const used=pin,r=await fetch(u,{...opt,headers:{...(opt.headers||{}),'X-Radio':'1','X-Pin':pin}});
  if(r.status==401){
    if(pin!=used)return raw(u,opt,again);
    if(again&&!needPin&&askPin())return raw(u,opt,false);
    setNeedPin(true);throw 'pin'}
  if(!r.ok)throw await r.text();
  return r}
const api=async(u,opt)=>(await raw(u,opt)).json();
const esc=s=>String(s).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]));
function tab(t){
  document.querySelectorAll('section').forEach(s=>s.classList.toggle('hide',s.id!=t));
  document.querySelectorAll('nav button').forEach(b=>b.classList.toggle('off',b.dataset.tab!=t));
  if(t=='mine'&&!dirty)loadList();
  if(t=='set')loadNets()}
document.querySelectorAll('nav button').forEach(b=>b.onclick=()=>tab(b.dataset.tab));
function show(s){
  st=s;$('ver').textContent='v'+s.v;
  $('name').textContent=s.name||'No station';$('title').textContent=s.title;
  $('status').textContent=s.status+(s.codec?'  '+s.codec:'');
  $('status').className=/Can't|Unsupported|memory/.test(s.status)?'alert':'';
  $('where').textContent=s.index>=0?(s.from==1?s.chart+' ':'')+(s.index+1)+'/'+s.count:'';
  $('buf').style.width=s.buf+'%';
  const busy=Date.now()-held<2000;
  if(!busy){$('vol').value=s.vol;$('bri').value=s.bri}
  $('volv').textContent=s.muted?'(muted)':s.vol+'%';$('mute').textContent=s.muted?'Unmute':'Mute';
  $('briv').textContent=s.bri+'%';
  scrOff=s.screenOff;$('scr').textContent=scrOff?'Screen on':'Screen off';
  $('bat').textContent=s.bat<0?'…':s.bat+'%';
  $('wifi').textContent=s.ssid+', '+(s.rssi>-60?'strong':s.rssi>-72?'good':'weak');
  $('savenow').classList.toggle('hide',s.from!=1||s.index<0);
  if(listOk&&!dirty&&s.rev!=listRev)loadList();
  if(!dirty)document.querySelectorAll('#list li').forEach((li,i)=>li.classList.toggle('on',s.from==0&&s.index==i))}
async function poll(){if(!document.hidden&&!needPin){try{show(await api('/api/state'))}catch(e){}}setTimeout(poll,1000)}
async function cmd(c,v,i,n,more){
  const p=new URLSearchParams({c,...more});
  if(v!==undefined)p.set('v',v);if(i!==undefined)p.set('i',i);if(n!==undefined)p.set('n',n);
  try{show(await api('/api/cmd?'+p,{method:'POST'}));return true}catch(e){if(e!='pin')alert(e);if(/list changed/.test(e)){dirty=false;loadList()}return false}}
for(const id of['vol','bri']){$(id).oninput=()=>held=Date.now();$(id).onchange=e=>{held=Date.now();cmd(id,e.target.value)}}
async function saveNow(){if(await cmd('savenow')){$('savenow').textContent='Saved';setTimeout(()=>$('savenow').textContent='Save to My stations',2000);if(!dirty)loadList()}}

function drawList(){
  $('list').innerHTML=mine.map((s,i)=>`<li${!dirty&&st.from==0&&st.index==i?' class="on"':''}><span class="t" onclick="playMine(${i})">${i+1}&nbsp;&nbsp;${esc(s[0])}</span><button class="sm off" onclick="mv(${i},-1)">↑</button><button class="sm off" onclick="mv(${i},1)">↓</button><button class="sm off" onclick="ed(${i})">✎</button><button class="sm off" onclick="del(${i})">✕</button></li>`).join('')||'<li class="dim">No stations yet</li>';
  $('dirty').classList.toggle('hide',!dirty)}
// Only the newest load counts, and an edit made while one is on its way wins.
async function loadList(){const n=++listSeq;
  try{const r=await api('/api/stations');if(n!=listSeq)return;mine=r.list;listRev=r.rev;listOk=true;dirty=false;drawList()}
  catch(e){if(n==listSeq&&!listOk)$('list').innerHTML=`<li class="dim">Couldn't load the list <button class="sm off" onclick="loadList()">Try again</button></li>`}}
function changed(){listSeq++;dirty=true;drawList()}
const ready=()=>listOk||(alert("The list hasn't loaded yet"),false);
const okUrl=u=>/^https?:\/\/./i.test(u)||(alert('The link has to start with http:// or https://'),false);
const clean=n=>n.replace(/[\r\n]+/g,' ').replace(/^[#\s]+/,'').trim();
function mv(i,d){if(!ready())return;const j=i+d;if(j<0||j>=mine.length)return;[mine[i],mine[j]]=[mine[j],mine[i]];changed()}
function ed(i){if(!ready())return;const n=prompt('Station name',mine[i][0]);if(n===null)return;const u=prompt('Stream link',mine[i][1]);if(u===null||!okUrl(u.trim()))return;mine[i]=[clean(n)||u.trim(),u.trim()];changed()}
function del(i){if(ready()&&confirm('Remove '+mine[i][0]+'?')){mine.splice(i,1);changed()}}
function addSt(){if(!ready())return;const n=clean($('an').value),u=$('au').value.trim();if(!okUrl(u))return;if(mine.length>=100){alert('The list holds up to 100 stations');return}mine.push([n||u,u]);$('an').value=$('au').value='';changed()}
function playMine(i){if(dirty){alert('Save your changes first');return}cmd('play',undefined,i,undefined,{rev:listRev})}
async function saveList(){
  if(!mine.length){alert('Keep at least one station');return}
  const body=mine.map(s=>clean(s[0])+','+s[1].trim().replace(/^https?:/i,m=>m.toLowerCase())).join('\n')+'\n';
  try{await api('/api/stations?rev='+listRev,{method:'POST',headers:{'Content-Type':'text/plain'},body});dirty=false;loadList()}
  catch(e){if(e!='pin')alert(e);if(/list changed/.test(e)){dirty=false;loadList()}}}
async function dl(){try{const b=await (await raw('/station_list.txt')).blob(),a=document.createElement('a');
  a.href=URL.createObjectURL(b);a.download='station_list.txt';a.click();setTimeout(()=>URL.revokeObjectURL(a.href),5000)}catch(e){if(e!='pin')alert(e)}}
$('up').onchange=async e=>{
  const f=e.target.files[0];if(!f||!ready())return;const l=[];
  (await f.text()).split(/\r?\n/).forEach(x=>{x=x.trim();if(!x||x[0]=='#')return;let a=x.toLowerCase().lastIndexOf(',http');if(a<0)a=x.indexOf(',');
    const s=a<0?[x,x]:[x.slice(0,a).trim(),x.slice(a+1).trim()];if(/^http/i.test(s[1]))l.push([s[0]||s[1],s[1]])});
  e.target.value='';
  if(!l.length){alert('No stations found in that file');return}
  if(l.length>100)alert('That file has '+l.length+' stations; the list holds 100, so the first 100 are kept');
  mine=l.slice(0,100);changed()}

function showChart(r){chart=r.stations;chartTitle=r.title;$('ctitle').textContent=r.title;
  $('chart').innerHTML=chart.map((s,i)=>`<li><span class="t" onclick="playChart(${i})">${i+1}&nbsp;&nbsp;${esc(s)}</span><button class="sm" onclick="saveChart(${i},this)">Save</button></li>`).join('')}
async function loadChart(){
  $('ctitle').textContent='Loading… (the radio shows it too)';$('chart').innerHTML='';
  try{showChart(await api('/api/chart?g='+$('genre').value+'&us='+($('us').checked?1:0)))}
  catch(e){$('ctitle').textContent="Couldn't load the chart, try again"}}
async function search(){
  const t=$('sq').value.trim();if(t.length<2)return;$('sq').blur();
  $('ctitle').textContent='Searching…';$('chart').innerHTML='';
  try{showChart(await api('/api/search?q='+encodeURIComponent(t)))}
  catch(e){$('ctitle').textContent=e=='pin'?'Search again':typeof e=='string'&&e.length<80?e:"Couldn't search, try again"}}
function playChart(i){cmd('playchart',undefined,i,chart[i])}
async function saveChart(i,b){if(await cmd('save',undefined,i,chart[i])){b.textContent='Saved';b.className='sm off';if(!dirty)loadList()}}

async function loadNets(){try{const r=await api('/api/wifi');nets=r.saved;
  $('nets').innerHTML=nets.map((n,i)=>`<li><span class="t">${esc(n)}${n==r.ssid?' <span class="dim">(connected)</span>':''}</span>${n==r.ssid?'':`<button class="sm off" onclick="forget(${i})">Forget</button>`}</li>`).join('')||'<li class="dim">None saved here (Launcher\'s open networks still work)</li>'}catch(e){}}
async function reboot(){if(!confirm('Reboot the radio?'))return;if(await cmd('reboot')){$('rbt').classList.remove('hide');setTimeout(()=>$('rbt').classList.add('hide'),25000)}}
async function forget(i){if(confirm('Forget '+nets[i]+'?')){const p=new URLSearchParams({c:'forget',s:nets[i]});try{await api('/api/cmd?'+p,{method:'POST'})}catch(e){}loadNets()}}

async function start(){
  for(let k=0;k<3&&!needPin;k++){try{show(await api('/api/state'));break}catch(e){}}
  if(needPin)return;
  try{$('genre').innerHTML=(await api('/api/genres')).map((n,i)=>`<option value="${i}">${esc(n)}</option>`).join('')}catch(e){}
  if(!$('mine').classList.contains('hide')&&!dirty)loadList()}
start();setTimeout(poll,1000);
</script></body></html>
)HTML";
