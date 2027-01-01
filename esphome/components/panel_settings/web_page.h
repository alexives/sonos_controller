// The web settings page and the sign-in page (design: canvas Web.dc.html).
// One HTML file each; the settings page reads /api/state and sends each
// change at once to /api/set.
#pragma once

#include <array>
#include <cstddef>

namespace esphome::panel_settings {

// Joins the parts of a page at compile time, so that it is sent from flash:
// a joined std::string takes 30 KB of RAM.
template<size_t... N> constexpr auto join(const char (&...part)[N]) {
  std::array<char, (0 + ... + (N - 1))> out{};
  size_t at = 0;
  auto add = [&](const char *s, size_t n) {
    for (size_t i = 0; i < n; i++)
      out[at++] = s[i];
  };
  (add(part, N - 1), ...);
  return out;
}

static constexpr char STYLE[] = R"CSS(
*{box-sizing:border-box}
body{margin:0;background:#0E1433;color:#fff;font:16px/1.3 Fredoka,system-ui,-apple-system,sans-serif}
main{max-width:520px;margin:0 auto;padding:24px 16px 32px;display:flex;flex-direction:column;gap:16px}
h1{margin:0;font-size:28px;font-weight:600}h2{margin:0 0 6px;font-size:20px;font-weight:600}
.sub,.note{color:#AEB6D9;font-size:14px}.sub{font-size:15px}
section{background:#1B2350;border-radius:24px;padding:16px;display:flex;flex-direction:column;gap:12px}
.list{gap:0}.list .note{margin-bottom:4px}
.row{display:flex;align-items:center;gap:12px;min-height:50px;border-top:2px solid rgba(255,255,255,.08)}
.row .t{flex:1;min-width:0;display:flex;flex-direction:column;line-height:1.2}
.row .n{font-size:17px;font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.row .s{font-size:13px;color:#AEB6D9}
.art{width:36px;height:36px;border-radius:10px;flex:none;object-fit:cover;background:#26306A}
.row label{flex:1;min-width:0;display:flex;align-items:center;gap:12px;min-height:50px}
.h{width:44px;margin:0 -8px 0 -12px;background:none;display:grid;place-items:center;flex:none;touch-action:none;cursor:grab;-webkit-user-select:none;user-select:none}
.h::before{content:"";width:18px;height:12px;border:solid #AEB6D9;border-width:2px 0;background:linear-gradient(#AEB6D9,#AEB6D9) center/100% 2px no-repeat}
.drag{position:relative;z-index:1;background:#26306A;border-radius:12px;box-shadow:0 6px 20px #0008}
input[type=checkbox]{width:24px;height:24px;flex:none;accent-color:#6FE3B5}
label.f{display:flex;flex-direction:column;gap:6px;font-size:15px;font-weight:500;color:#AEB6D9}
label.c{display:flex;align-items:center;justify-content:space-between;min-height:44px;font-size:17px;font-weight:600}
select,input[type=password],input[type=time]{height:44px;border-radius:12px;border:0;padding:0 12px;font:inherit;font-size:17px;background:#26306A;color:#fff;width:100%}
input[type=time]{-webkit-appearance:none;appearance:none;min-width:0}input[type=time]::-webkit-date-and-time-value{text-align:left}
.note:empty{display:none}
button{height:48px;border-radius:24px;border:0;background:#fff;color:#1C1E4A;font:inherit;font-size:17px;font-weight:600}
button:disabled{opacity:.6}
button.small{height:36px;border-radius:18px;padding:0 14px;font-size:15px;flex:none;background:#26306A;color:#fff}
input[type=radio]{width:24px;height:24px;flex:none;accent-color:#6FE3B5}
#systems .row{padding:8px 0}#systems .n{white-space:normal}
.msg{font-size:15px;min-height:1em}.err{color:#FF8FA3}.ok{color:#6FE3B5}
pre{margin:0;background:#0A0F28;border-radius:14px;padding:12px;font:12px/1.5 ui-monospace,Menlo,monospace;color:#C9CFEA;white-space:pre-wrap;word-break:break-word;max-height:360px;overflow:auto}
#toast{position:fixed;left:50%;bottom:24px;transform:translateX(-50%);background:#fff;color:#0E1433;border-radius:24px;padding:10px 20px;font-weight:600;display:none}
)CSS";

static const char LOGIN_HEAD[] = R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Sonos panel: sign in</title><style>)HTML";

static const char LOGIN_BODY[] = R"HTML(</style></head><body><main>
<div><h1>Sonos panel</h1><div class="sub">Sign in to change the settings.</div></div>
<section><form method="post" action="/login" style="display:flex;flex-direction:column;gap:12px">
<label class="f">Password<input type="password" name="password" autocomplete="current-password" autofocus></label>
<div class="msg err">%ERROR%</div>
<button type="submit">Sign in</button></form>
<div class="note">Tap the gear on the panel and scan its code.</div>
</section></main></body></html>)HTML";

static constexpr char PAGE_HEAD[] = R"HTML(<!doctype html><html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1"><title>Sonos panel settings</title><style>)HTML";

// The script, for the order of the favorites (tests/test_page.js):
// - place() is where a row goes that moved by dy pixels: past each row whose
//   middle its edge passed. `at` has the top and the height of each row.
// - While a row moves, or its order is not saved yet (held()), no new data
//   comes on the page. `turn` counts the changes: a load that began before one
//   has old data.
// - Near an edge of the screen the page scrolls (step()). A drag that starts
//   there must first go towards the edge or leave it: a tap moves nothing.
// - A drag saves when it ends, the keys when they rest. Two saves never run at
//   the same time, or the older one could arrive last.
// - The device keeps 256 places (FavoriteOrder::MAX).
// Copy: navigator.clipboard is only there on an HTTPS page, and this one is
// plain HTTP. So copy() uses a text field, as browsers did before. If that
// fails too, the text is selected for the user.
static constexpr char PAGE_BODY[] = R"HTML(</style></head><body><main>
<div><h1>Sonos panel</h1><div class="sub" id="info"></div></div>
<section class="list" id="systems" style="display:none"><h2 id="systems_h">Sonos systems</h2>
<span class="note" id="systems_n">A system that is off hides its rooms.</span>
<div id="systems_l"></div></section>
<section class="list" id="speakers"><h2>Speakers</h2>
<span class="note">A hidden room does not show on the panel. New rooms show by default.</span>
<div id="rooms"></div></section>
<section class="list"><h2>Favorites</h2>
<span class="note">A hidden favorite does not show on this device. Sonos artists and folders cannot play from it, so this list leaves them out. Drag the lines on the left to change the order. It changes nothing in Sonos.</span>
<div id="favs"></div>
<button type="button" id="fav_sonos" style="display:none;margin-top:12px">Use the order from Sonos</button><span class="note" id="favs_more"></span></section>
<section><h2 id="panel_h">Panel</h2>
<label class="f"><span id="room_t">Default room</span><select id="default_room"></select></label>
<span class="note" id="rooms_more" style="display:none"></span>
<label class="f" id="max_l" style="display:none">Maximum volume from the ring<select id="max_volume"></select></label>
<label class="f" id="ring_l" style="display:none">In a group, the ring changes<select id="ring_group">
<option value="0">This room</option><option value="1">The full group</option></select></label>
<label class="f" id="return_l">Return to default room after<select id="return_timeout">
<option value="30">30 seconds</option><option value="60">60 seconds</option><option value="120">2 minutes</option>
<option value="300">5 minutes</option><option value="0">Never</option></select></label>
<label class="f">Dim the screen after<select id="dim_after">
<option value="60">1 minute</option><option value="120">2 minutes</option><option value="300">5 minutes</option>
<option value="0">Never</option></select></label>
<label class="f">Time zone<select id="tz"></select></label>
<label class="f" id="turn_l">Screen orientation<select id="upside_down">
<option value="0">Normal</option><option value="1">Upside down</option></select></label>
<span class="note" id="dial_note" style="display:none">With nothing playing, the Dial shows the clock after this time.</span>
</section>
<section id="photos"><h2>Photo album</h2>
<span class="note">Photos from a shared iCloud album show when nobody uses the panel. In the Photos app, turn on "Public Website" for the album and copy its link.</span>
<label class="f">Album link<input id="album" type="url" autocomplete="off" placeholder="https://www.icloud.com/sharedalbum/#..."></label>
<div style="display:flex;gap:10px;align-items:center"><button type="button" id="album_btn">Save link</button><button type="button" id="album_rm">Remove link</button><span class="note" id="album_st"></span></div>
<label class="f">Start photos after<select id="photos_after">
<option value="60">1 minute</option><option value="120">2 minutes</option><option value="300">5 minutes</option>
<option value="0">Never</option></select></label>
<span class="note">With no album link, the screen dims as set above.</span>
</section>
<section id="updates"><h2>Updates</h2>
<div id="upd" style="display:none;background:linear-gradient(135deg,#FFD36B,#FF9F6B);color:#2A1400;border-radius:18px;padding:12px 14px;align-items:center;justify-content:space-between;gap:12px">
<span style="display:flex;flex-direction:column;line-height:1.2"><span style="font-size:17px;font-weight:600" id="upd_t">Update available</span><span style="font-size:14px;font-weight:500" id="upd_v"></span></span>
<button type="button" id="upd_btn" style="height:44px;padding:0 18px;border-radius:22px;font-size:16px;flex:none">Install</button></div>
<div class="note" id="upd_none"></div>
<label class="c">Automatic updates<input type="checkbox" id="auto_update"></label>
<label class="f">Install time<input type="time" id="update_time" step="3600"></label>
</section>
<section><h2>Password</h2>
<span class="note">The password protects this page and the panel's setup WiFi.</span>
<label class="f">Current password<input type="password" id="pw_cur" autocomplete="current-password"></label>
<label class="f">New password<input type="password" id="pw_new" autocomplete="new-password"></label>
<div class="msg" id="pw_msg"></div>
<button type="button" id="pw_btn">Change password</button>
</section>
<section><h2>Firmware</h2>
<label class="f">Upload a firmware file (.bin)<input type="file" id="fw" accept=".bin"></label>
<div class="msg" id="fw_msg"></div>
<button type="button" id="fw_btn">Upload and restart</button>
</section>
<section><h2>Diagnostics</h2>
<span class="note">If something is wrong, copy this text and send it to the person who helps you. It has no room names, passwords or network addresses. The device itself sends it to nobody.</span>
<pre id="diag"></pre>
<button type="button" id="diag_btn">Copy</button></section>
<section><h2>Logs</h2><pre id="log"></pre></section>
</main><div id="toast" role="status"></div>
<script>
const $=id=>document.getElementById(id);
function esc(s){return String(s).replace(/[&<>"]/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;'}[c]))}
let toastT;function toast(t){const e=$('toast');e.textContent=t;e.style.display='block';clearTimeout(toastT);toastT=setTimeout(()=>e.style.display='none',2500)}
async function post(url,data){const text=typeof data=='string';
 const r=await fetch(url,{method:'POST',headers:{'Content-Type':text?'text/plain':'application/x-www-form-urlencoded'},body:text?data:new URLSearchParams(data)});
 if(r.status==401){location.reload();throw new Error('signed out')}return r}
async function set(k,v){try{const r=await post('/api/set',{k,v});toast(r.ok?'Saved':'Not saved')}catch(e){toast('Not saved')}}
function hue(i){const h=(i*47+200)%360;return 'linear-gradient(135deg,hsl('+h+' 70% 62%),hsl('+((h+50)%360)+' 65% 38%))'}
const INPUTS={line:'<circle cx="12" cy="12" r="9"/><circle cx="12" cy="12" r="3"/>',tv:'<rect x="3" y="5" width="18" height="12" rx="2"/><path d="M8 20h8"/>'};
function tile(f,i){return f.art?'<img class="art" loading="lazy" src="'+esc(f.art)+'" alt="">':'<span class="art" style="display:grid;place-items:center;background:'+hue(i)+'">'+(f.input?'<svg width="24" height="24" fill="none" stroke="#fff" stroke-width="2">'+INPUTS[f.input]+'</svg>':'')+'</span>'}
let busy=false,shown=null;
let drag=null,order='',sending=false,turn=0,keyT,far=false;
const held=()=>busy||drag||order||sending,favRows=()=>[...$('favs').children];
function place(at,from,dy){const [t,h]=at[from];return at.reduce((n,[a,b],i)=>n+(i!=from&&a+b/2<t+dy+(i>from?h:0)),0)}
function names(){const rows=favRows();rows.forEach((r,i)=>r.querySelector('.h').setAttribute('aria-label','Move '+r.querySelector('.n').textContent+', '+(i+1)+' of '+rows.length+'. Up and down keys move it.'))}
function put(row,to){$('favs').insertBefore(row,favRows().filter(r=>r!=row)[to]||null);names();
 order=favRows().slice(0,256).map(r=>r.dataset.k).join('');far=to>255;turn++}
async function save(){clearTimeout(keyT);if(sending||!order)return;sending=true;let ok=true;
 while(ok&&order){const o=order;order='';try{ok=(await post('/api/fav_order',o)).ok}catch(e){ok=false}}
 order='';sending=false;turn++;last='';if(!ok&&!drag&&shown)render(shown);
 toast(!ok?'Not saved':far?'Only the first 256 keep their place':'Saved');load()}
function follow(){const d=drag,[t,h]=d.at[d.from],[e,g]=d.at[d.at.length-1],dy=Math.max(d.at[0][0]-t,Math.min(e+g-t-h,d.y+scrollY-d.y0));
 d.to=place(d.at,d.from,dy);
 d.rows.forEach((r,i)=>r.style.transform='translateY('+(i==d.from?dy:i>d.from&&i<=d.to?-h:i<d.from&&i>=d.to?h:0)+'px)')}
function step(now){const d=drag;if(!d)return;const y=d.y,by=y+d.s-d.y0,end=innerHeight-70,over=y<70?y-70:y>end?y-end:0,k=Math.min(now-(d.t||now),50)/80;d.t=now;
 if(!over||over*by>0&&Math.abs(by)>5)d.go=true;
 if(d.go&&(over<0?d.to>0:d.to<d.rows.length-1))scrollBy(0,over*k);
 follow();requestAnimationFrame(step)}
function drop(keep){const d=drag;if(!d)return;if(keep)follow();drag=null;d.row.classList.remove('drag');d.rows.forEach(r=>r.style.transform='');
 if(keep&&d.to!=d.from){put(d.row,d.to);save()}else if(order)save();else load()}
function handle(h){const row=h.parentNode;
 h.onpointerdown=e=>{if(drag||e.button||!e.isPrimary)return;const rows=favRows(),from=rows.indexOf(row);h.setPointerCapture(e.pointerId);clearTimeout(keyT);
  drag={id:e.pointerId,row,rows,from,to:from,at:rows.map(r=>[r.offsetTop,r.offsetHeight]),y:e.clientY,y0:e.clientY+scrollY,s:scrollY};row.classList.add('drag');requestAnimationFrame(step)};
 h.onpointermove=e=>{if(drag&&e.pointerId==drag.id)drag.y=e.clientY};
 h.onpointerup=e=>{if(drag&&e.pointerId==drag.id){drag.y=e.clientY;drop(true)}};
 h.onpointercancel=h.onlostpointercapture=e=>{if(drag&&e.pointerId==drag.id)drop(false)};
 h.onkeydown=e=>{if(e.key=='Escape')drop(false);const d={ArrowUp:-1,ArrowDown:1}[e.key];if(!d||drag)return;e.preventDefault();
  const rows=favRows(),to=rows.indexOf(row)+d;if(to<0||to>=rows.length)return;put(row,to);h.focus();clearTimeout(keyT);keyT=setTimeout(save,700)}}
function dial(s){
 document.title='Sonos Dial settings';document.querySelector('h1').textContent='Sonos Dial';$('panel_h').textContent='Dial';
 for(const k of ['speakers','return_l','turn_l','photos'])$(k).style.display='none';
 for(const k of ['max_l','ring_l','dial_note'])$(k).style.display='';
 $('room_t').textContent='Room';$('ring_group').value=String(s.ring_group);
 if(!$('max_volume').length)for(let v=100;v>=10;v-=5)$('max_volume').add(new Option(v==100?'No limit':v,v));
 $('max_volume').value=String(s.max_volume);
 const d=$('default_room'),wait='Loading rooms\u2026';
 d.options[0].textContent=s.rooms_known?'Choose a room':wait;
 if(s.default_room&&!s.rooms.some(r=>r.uuid==s.default_room))d.add(new Option(s.rooms_known?'Room not found':wait,s.default_room));
 $('rooms_more').style.display=s.rooms_more?'':'none';
 $('rooms_more').textContent='Not all rooms fit in the memory of the Dial. '+s.rooms_more+' more are not in this list.';
 $('favs_more').textContent=s.favs_more?'Not all favorites fit in the memory of the Dial. '+s.favs_more+' more are not in this list.':'';
}
function systems(s){
 const a=s.systems||[],two=a.filter(x=>x.used).length>1;
 $('systems').style.display=a.length?'':'none';
 $('systems_h').textContent=s.dial?'Sonos system':'Sonos systems';
 $('systems_n').style.display=two?'':'none';
 if(s.dial)$('systems_n').textContent='The Dial controls a room of one system. After a change, choose the room again.';
 $('systems_l').innerHTML=a.map(x=>'<div class="row"><span class="t"><span class="n">'+esc(x.name)+'</span><span class="s">'+esc(x.note)+'</span></span>'+
  '<button type="button" class="small" data-'+(x.used?'forget':'again')+'="'+x.place+'">'+(x.used?'Forget':'Use again')+'</button>'+
  (two&&x.used?'<input type="'+(s.dial?'radio" name="system':'checkbox')+'" aria-label="'+esc(x.name)+'" data-system="'+x.place+'"'+(x.on?' checked':'')+(x.can?'':' disabled')+'>':'')+'</div>').join('');
 const all=(k,f)=>document.querySelectorAll('[data-'+k+']').forEach(f),go=(k,v)=>set(k,v).then(()=>setTimeout(load,300));
 all('system',e=>e.onchange=()=>go('system:'+e.dataset.system,e.checked?'1':'0'));
 all('again',e=>e.onclick=()=>go('use_again:'+e.dataset.again,'1'));
 all('forget',e=>e.onclick=()=>{if(confirm('Forget this Sonos system? Its rooms go away, and another system can take its place.'))go('forget:'+e.dataset.forget,'1')});
}
function render(s){shown=s;const on=document.activeElement,k=on&&on.className=='h'&&on.parentNode.dataset.k;
 systems(s);
 $('info').textContent='Sonos '+(s.dial?'Dial':'panel')+' \u00b7 '+s.ip+' \u00b7 version '+s.version;
 $('rooms').innerHTML=s.rooms.map(r=>'<label class="row"><span class="t"><span class="n">'+esc(r.name)+'</span><span class="s">'+esc([r.system,r.note].filter(Boolean).join(' \u00b7 '))+'</span></span><input type="checkbox" data-room="'+esc(r.uuid)+'"'+(r.shown?' checked':'')+'></label>').join('')||'<div class="note">Looking for speakers\u2026</div>';
 $('favs').innerHTML=s.favs.map((f,i)=>'<div class="row" data-k="'+f.key+'"><button type="button" class="h"></button><label>'+tile(f,i)+'<span class="t"><span class="n">'+esc(f.t)+'</span><span class="s">'+esc(f.svc)+'</span></span><input type="checkbox" data-fav="'+f.key+'"'+(f.shown?' checked':'')+'></label></div>').join('');
 names();favRows().forEach(r=>{const h=r.querySelector('.h');handle(h);if(r.dataset.k==k)h.focus({preventScroll:true})});
 $('fav_sonos').style.display=s.fav_order?'':'none';
 document.querySelectorAll('[data-room]').forEach(e=>e.onchange=()=>set('room:'+e.dataset.room,e.checked?'0':'1'));
 document.querySelectorAll('[data-fav]').forEach(e=>e.onchange=()=>set('fav:'+e.dataset.fav,e.checked?'0':'1'));
 $('default_room').innerHTML='<option value="">Last selected room</option>'+s.rooms.filter(r=>r.shown).map(r=>'<option value="'+esc(r.uuid)+'">'+esc(r.name)+(r.system&&!r.name.endsWith(' '+r.system)?' \u00b7 '+r.system:'')+'</option>').join('');
 if(s.dial)dial(s);
 $('default_room').value=s.default_room;
 $('return_timeout').value=String(s.return_timeout);
 $('dim_after').value=String(s.dim_after);
 $('upside_down').value=String(s.upside_down);
 $('photos_after').value=String(s.photos_after);
 $('album_st').textContent=s.album_set?'A link is saved.':'No link saved.';$('album_rm').style.display=s.album_set?'':'none';
 $('tz').innerHTML=s.zones.map(z=>'<option>'+esc(z)+'</option>').join('');$('tz').value=s.tz;
 $('auto_update').checked=s.auto_update;$('update_time').value=String(s.update_hour).padStart(2,'0')+':00';
 $('updates').style.display=s.updates?'':'none';
 const u=s.update||{};$('upd').style.display=(u.state=='available'||u.state=='installing')?'flex':'none';
 $('upd_t').textContent=u.state=='installing'?'Installing\u2026':'Update available';
 $('upd_v').innerHTML='Version '+esc(u.latest||'')+(u.notes?' \u00b7 <a style="color:#2A1400" target="_blank" rel="noopener" href="'+esc(u.notes)+'">what is new</a>':'');
 $('upd_btn').style.display=u.state=='available'?'':'none';
 $('upd_none').textContent=u.state=='none'?'This '+(s.dial?'Dial':'panel')+' has the newest version.':'';
}
let last='';
async function load(){if(held())return;const from=turn;try{const r=await fetch('/api/state');if(r.status==401){location.reload();return}
 const t=await r.text();if(from!=turn||held()||t==last)return;const s=JSON.parse(t),e=document.activeElement;
 // An open list stays as it is, but not one that waits for its rooms.
 if(e&&e.tagName=='SELECT'&&!(e==$('default_room')&&shown&&shown.rooms_known===false&&s.rooms_known))return;last=t;render(s)}catch(e){}}
async function logs(){try{const r=await fetch('/api/log');if(r.ok){const e=$('log'),end=e.scrollTop+e.clientHeight>=e.scrollHeight-4;e.textContent=await r.text();if(end)e.scrollTop=e.scrollHeight}}catch(e){}}
async function diag(){if(!getSelection().isCollapsed)return;try{const r=await fetch('/api/diagnostics');if(r.ok)$('diag').textContent=await r.text()}catch(e){}}
function copy(t){const a=document.createElement('textarea');a.value=t;a.readOnly=true;a.style.cssText='position:fixed;top:0;opacity:0;font-size:16px';
 document.body.append(a);a.select();a.setSelectionRange(0,t.length);let ok=false;try{ok=document.execCommand('copy')}catch(e){}a.remove();return ok}
$('diag_btn').onclick=async()=>{const e=$('diag'),t=e.textContent;if(!t){toast('Not ready. Try again.');diag();return}let ok=copy(t);
 if(!ok)try{await navigator.clipboard.writeText(t);ok=true}catch(x){}
 if(!ok)getSelection().selectAllChildren(e);toast(ok?'Copied':'Not copied. Copy the selected text by hand')};
$('album_btn').onclick=()=>{const v=$('album').value.trim();if(v){set('album',v);$('album').value='';setTimeout(load,800)}};
$('album_rm').onclick=()=>{set('album','');setTimeout(load,800)};
$('fav_sonos').onclick=()=>{order='sonos';far=false;turn++;save()};
for(const k of ['default_room','return_timeout','dim_after','photos_after','tz','upside_down','ring_group','max_volume'])$(k).onchange=e=>set(k,e.target.value);
$('upd_btn').onclick=()=>{set('install','1');toast('Installing. The '+(shown.dial?'Dial':'panel')+' restarts when it is done.')};
$('auto_update').onchange=e=>set('auto_update',e.target.checked?'1':'0');
$('update_time').onchange=e=>set('update_hour',String(parseInt(e.target.value)||0));
$('pw_btn').onclick=async()=>{const m=$('pw_msg');m.className='msg';m.textContent='';
 const r=await post('/api/password',{current:$('pw_cur').value,next:$('pw_new').value});const t=await r.text();
 m.className='msg '+(r.ok?'ok':'err');m.textContent=r.ok?'Password changed. Old QR codes no longer sign in.':t;if(r.ok){$('pw_cur').value='';$('pw_new').value=''}};
$('fw_btn').onclick=async()=>{const f=$('fw').files[0],m=$('fw_msg');if(!f){m.className='msg err';m.textContent='Pick a .bin file first.';return}
 busy=true;$('fw_btn').disabled=true;m.className='msg';m.textContent='Uploading\u2026 Do not close this page.';
 try{const r=await fetch('/api/firmware',{method:'POST',headers:{'Content-Type':'application/octet-stream'},body:f});const t=await r.text();
  m.className='msg '+(r.ok?'ok':'err');m.textContent=r.ok?'Done. The panel restarts now.':t}catch(e){m.className='msg err';m.textContent='Upload failed.'}
 busy=false;$('fw_btn').disabled=false};
load();logs();diag();setInterval(load,5000);setInterval(logs,3000);setInterval(diag,30000);
</script></body></html>)HTML";

static constexpr auto PAGE = join(PAGE_HEAD, STYLE, PAGE_BODY);

// The sign-in page on the Dial: what to replace, and with what.
static const char *const DIAL_LOGIN_TEXTS[][2] = {
    {"Sonos panel: sign in", "Sonos Dial: sign in"},
    {"<h1>Sonos panel", "<h1>Sonos Dial"},
    {"Tap the gear on the panel and scan its code.",
     "On the Dial, swipe up, turn to Settings and press the ring. Then scan the code."},
};

}  // namespace esphome::panel_settings
