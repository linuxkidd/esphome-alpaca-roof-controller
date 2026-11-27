#pragma once

// Weather / safety configuration page, served at /setup/v1/safetymonitor/0/setup and
// /setup/v1/observingconditions/0/setup. Talks to /weather/api/{meta,config,status}.

namespace esphome::alpaca_dome {

static const char WEATHER_UI_HTML[] = R"HTMLPAGE(<!doctype html>
<html lang="en"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width,initial-scale=1">
<title>Weather &amp; Safety</title>
<style>
:root{--bg:#f6f7f9;--card:#fff;--fg:#1d2330;--mut:#667085;--bd:#d9dde3;--ok:#1a7f37;--bad:#c62828;--warn:#b26a00;--acc:#2f5fd0}
@media(prefers-color-scheme:dark){:root{--bg:#14171c;--card:#1d2128;--fg:#e6e8eb;--mut:#98a2b3;--bd:#323844;--ok:#3fb950;--bad:#f0605a;--warn:#e3a33b;--acc:#6e9bff}}
*{box-sizing:border-box}body{margin:0;font:14px/1.45 system-ui,-apple-system,Segoe UI,sans-serif;background:var(--bg);color:var(--fg)}
header{position:sticky;top:0;z-index:2;background:var(--card);border-bottom:1px solid var(--bd);padding:10px 18px;display:flex;gap:14px;align-items:center;flex-wrap:wrap}
h1{font-size:17px;margin:0 8px 0 0}h2{font-size:15px;margin:22px 0 8px}
main{max-width:1180px;margin:0 auto;padding:6px 18px 60px}
.badge{padding:3px 10px;border-radius:999px;font-weight:600;font-size:13px;color:#fff}
.b-ok{background:var(--ok)}.b-bad{background:var(--bad)}.b-warn{background:var(--warn)}.b-mut{background:var(--mut)}
.reasons{color:var(--mut);flex:1;min-width:200px}
.card{background:var(--card);border:1px solid var(--bd);border-radius:8px;padding:12px 14px;margin:10px 0}
.row{display:flex;gap:10px;flex-wrap:wrap;align-items:flex-end}
label{display:flex;flex-direction:column;font-size:12px;color:var(--mut);gap:3px}
input,select{font:inherit;font-size:14px;color:var(--fg);background:var(--bg);border:1px solid var(--bd);border-radius:5px;padding:5px 7px;min-width:0}
input[type=number]{width:96px}.w-topic{width:260px}.w-path{width:150px}.w-name{width:190px}.w-id{width:140px}
table{border-collapse:collapse;width:100%;margin-top:8px;table-layout:fixed}
.src input,.src select,.rules input,.rules select{width:100%}
.src th:nth-child(1){width:27%}.src th:nth-child(2){width:15%}.src th:nth-child(3){width:21%}.src th:nth-child(4){width:10%}
.src th:nth-child(5){width:9%}.src th:nth-child(6){width:14%}.src th:nth-child(7){width:44px}
.rules th:nth-child(1){width:19%}.rules th:nth-child(2){width:14%}.rules th:nth-child(3){width:17%}.rules th:nth-child(4){width:10%}
.rules th:nth-child(5){width:11%}.rules th:nth-child(6){width:11%}.rules th:nth-child(7){width:12%}.rules th:nth-child(8){width:44px}
td.live{overflow:hidden;text-overflow:ellipsis}th,td{text-align:left;padding:4px 5px;border-top:1px solid var(--bd);vertical-align:middle}
th{font-size:12px;color:var(--mut);font-weight:500}
button{font:inherit;border:1px solid var(--bd);background:var(--card);color:var(--fg);border-radius:5px;padding:5px 10px;cursor:pointer}
button.primary{background:var(--acc);border-color:var(--acc);color:#fff;font-weight:600}
button.del{color:var(--bad)}
.live{font-variant-numeric:tabular-nums;white-space:nowrap}
.s-fresh,.s-ok,.s-safe{color:var(--ok)}.s-stale,.s-unsafe,.s-no_data{color:var(--bad)}.s-pending,.s-grace{color:var(--warn)}
.msg{margin-left:auto}.msg.err{color:var(--bad)}.msg.ok{color:var(--ok)}
.hint{color:var(--mut);font-size:12px}
</style></head><body>
<header><h1>Weather &amp; Safety</h1><span id="badge" class="badge b-mut">&hellip;</span>
<span id="reasons" class="reasons"></span><span id="mqtt" class="hint"></span>
<span id="msg" class="msg"></span><button class="primary" id="save">Save &amp; apply</button></header>
<main>
<div class="card row">
<label>Default return-to-safe grace (s)<input type="number" id="grace" min="0" max="86400"></label>
<span class="hint">Unsafe takes effect immediately. A rule only returns to safe after it has stayed safe for its grace period.
A check with all of its sources stale is unsafe. With no rules configured, the monitor reports unsafe.</span>
</div>
<h2>Parameters</h2>
<p class="hint">Each parameter combines one or more MQTT sources. Each source: read value (raw payload, or a JSON path such as
<code>wind.speed</code> or <code>data[0].t</code>) &rarr; conversion &rarr; + calibration offset. Only fresh sources are combined (median / min / max).
Map a parameter to an ObservingConditions property to report it over Alpaca (converted to the ASCOM unit automatically).</p>
<div id="params"></div><button id="addParam">+ Add parameter</button>
<h2>Safety rules</h2>
<p class="hint">Each rule: <b>unsafe when</b> parameter &lt;comparison&gt; set point. Leave grace blank to use the default.</p>
<div class="card"><table class="rules"><thead><tr><th>Name</th><th>ID</th><th>Parameter</th><th>Unsafe when</th><th>Set point</th><th>Grace (s)</th><th>Status</th><th></th></tr></thead>
<tbody id="rules"></tbody></table><button id="addRule" style="margin-top:8px">+ Add rule</button></div>
</main>
<script>
let META={conversions:[],oc:[],units:[]},CFG={default_grace_s:1800,params:[],rules:[]},STATUS={};
const $=s=>document.querySelector(s);
const el=(t,a={},...k)=>{const e=document.createElement(t);for(const[n,v]of Object.entries(a)){if(n=='on')for(const[ev,f]of Object.entries(v))e.addEventListener(ev,f);else if(n in e&&n!='list')e[n]=v;else e.setAttribute(n,v)}k.flat().forEach(c=>e.append(c instanceof Node?c:document.createTextNode(c)));return e};
const slug=s=>s.toLowerCase().replace(/[^a-z0-9]+/g,'_').replace(/^_+|_+$/g,'').slice(0,32);
const opt=(v,l,sel)=>el('option',{value:v,selected:v===sel},l??v);
function inp(o,k,attrs={},cast){const{_after,...rest}=attrs;return el('input',Object.assign({},rest,{value:o[k]??'',on:{input:e=>{const v=e.target.value;o[k]=cast?cast(v):v;_after&&_after()}}}))}
const num=v=>v===''?null:Number(v);
function sel(o,k,opts,after){const s=el('select',{on:{change:e=>{o[k]=e.target.value;after&&after()}}});opts.forEach(([v,l])=>s.append(opt(v,l,o[k])));return s}

function render(){
 $('#grace').value=CFG.default_grace_s;
 const P=$('#params');P.innerHTML='';
 CFG.params.forEach((p,pi)=>{
  const idInput=inp(p,'id',{className:'w-id',_after:()=>{p._idTouched=true;renderRules()}});
  const nameInput=inp(p,'name',{className:'w-name',_after:()=>{if(!p._idTouched&&p._new){p.id=slug(p.name);idInput.value=p.id;renderRules()}}});
  const unitOpts=[['','(none)'],...META.units.map(u=>[u,u])];if(p.unit&&!META.units.includes(p.unit))unitOpts.push([p.unit,p.unit]);
  const unitSel=sel(p,'unit',[...unitOpts,['__custom','custom…']],()=>{if(p.unit=='__custom'){p.unit=prompt('Unit')||'';render()}});
  const ocSel=sel(p,'oc',[['','(not reported)'],...META.oc.map(o=>[o.id,o.label+' ['+o.unit+']'])]);
  const tb=el('tbody');
  p.sources.forEach((s,si)=>{
   const custom=el('span',{className:'row'},el('label',{},'mult',inp(s,'mult',{type:'number',step:'any'},Number)),el('label',{},'add',inp(s,'add',{type:'number',step:'any'},Number)));
   custom.style.display=s.conv=='custom'?'':'none';
   tb.append(el('tr',{},
    el('td',{},inp(s,'topic',{className:'w-topic',placeholder:'weather/station/wind'})),
    el('td',{},inp(s,'path',{className:'w-path',placeholder:'(raw value)'})),
    el('td',{},sel(s,'conv',META.conversions.map(c=>[c.id,c.label]),()=>{custom.style.display=s.conv=='custom'?'':'none'}),custom),
    el('td',{},inp(s,'cal',{type:'number',step:'any'},Number)),
    el('td',{},inp(s,'stale_s',{type:'number',min:1,max:86400},Number)),
    el('td',{className:'live',id:`src_${pi}_${si}`},''),
    el('td',{},el('button',{className:'del',title:'Remove source',on:{click:()=>{p.sources.splice(si,1);render()}}},'✕'))));
  });
  P.append(el('div',{className:'card'},
   el('div',{className:'row'},
    el('label',{},'Name',nameInput),el('label',{},'ID',idInput),el('label',{},'Unit',unitSel),
    el('label',{},'Decimals',inp(p,'decimals',{type:'number',min:0,max:4},Number)),
    el('label',{},'Combine',sel(p,'aggregate',[['median','median'],['min','min'],['max','max']])),
    el('label',{},'ObservingConditions',ocSel),
    el('span',{className:'live',id:`par_${pi}`,style:'margin-left:auto;font-size:16px'},''),
    el('button',{className:'del',on:{click:()=>{if(confirm('Remove '+(p.name||'parameter')+'?')){CFG.params.splice(pi,1);render()}}}},'Remove')),
   el('table',{className:'src'},el('thead',{},el('tr',{},...['MQTT topic','JSON path','Conversion','Calibration +','Stale (s)','Latest',''].map(h=>el('th',{},h)))),tb),
   el('button',{style:'margin-top:6px',on:{click:()=>{p.sources.push({topic:'',path:'',conv:'none',mult:1,add:0,cal:0,stale_s:300});render()}}},'+ Add source')));
 });
 renderRules();updateLive();
}
function renderRules(){
 const R=$('#rules');R.innerHTML='';
 CFG.rules.forEach((r,ri)=>{
  const idInput=inp(r,'id',{className:'w-id',_after:()=>{r._idTouched=true}});
  const nameInput=inp(r,'name',{className:'w-name',_after:()=>{if(!r._idTouched&&r._new){r.id=slug(r.name);idInput.value=r.id}}});
  R.append(el('tr',{},el('td',{},nameInput),el('td',{},idInput),
   el('td',{},sel(r,'param',[['','(choose)'],...CFG.params.map(p=>[p.id,p.name||p.id])])),
   el('td',{},sel(r,'cmp',['>','>=','<','<=','==','!='].map(c=>[c,c]))),
   el('td',{},inp(r,'setpoint',{type:'number',step:'any'},Number)),
   el('td',{},inp(r,'grace_s',{type:'number',min:0,max:86400,placeholder:'default'},num)),
   el('td',{className:'live',id:`rule_${ri}`},''),
   el('td',{},el('button',{className:'del',on:{click:()=>{CFG.rules.splice(ri,1);renderRules()}}},'✕'))));
 });
}
function fmt(v,d){return v==null?'—':Number(v).toFixed(d??1)}
function updateLive(){
 const st=STATUS;if(!st.params)return;
 const b=$('#badge');b.textContent=st.safe?'SAFE':'UNSAFE';b.className='badge '+(st.safe?'b-ok':'b-bad');
 $('#reasons').textContent=st.safe?'':st.reasons;$('#mqtt').textContent=st.mqtt_connected?'MQTT connected':'MQTT disconnected';
 CFG.params.forEach((p,pi)=>{const s=st.params.find(x=>x.id===p.id);const c=document.getElementById('par_'+pi);if(!c)return;
  if(!s){c.textContent='(not saved)';c.className='live hint';return}
  c.textContent=(s.value!=null?fmt(s.value,s.decimals)+' '+(s.unit||''):'')+' '+s.state+` (${s.fresh}/${s.sources.length})`;c.className='live s-'+s.state;
  p.sources.forEach((src,si)=>{const x=s.sources[si];const e=document.getElementById(`src_${pi}_${si}`);if(!e||!x||x.topic!==src.topic)return;
   e.textContent=(x.value!=null?fmt(x.value,s.decimals):'—')+(x.age_s!=null?` · ${x.age_s}s`:'')+' · '+x.state;e.className='live s-'+x.state})});
 CFG.rules.forEach((r,ri)=>{const s=st.rules.find(x=>x.id===r.id);const e=document.getElementById('rule_'+ri);if(!e)return;
  if(!s){e.textContent='(not saved)';e.className='live hint';return}
  e.textContent=s.state+(s.state=='grace'?` ${s.grace_remaining_s}s`:'');e.className='live s-'+s.state});
}
async function poll(){try{STATUS=await (await fetch('/weather/api/status')).json();updateLive()}catch(e){}setTimeout(poll,2000)}
function msg(t,ok){const m=$('#msg');m.textContent=t;m.className='msg '+(ok?'ok':'err')}
$('#grace').addEventListener('input',e=>CFG.default_grace_s=Number(e.target.value));
$('#addParam').onclick=()=>{CFG.params.push({_new:true,id:'',name:'',unit:'',decimals:1,aggregate:'median',oc:'',sources:[{topic:'',path:'',conv:'none',mult:1,add:0,cal:0,stale_s:300}]});render()};
$('#addRule').onclick=()=>{CFG.rules.push({_new:true,id:'',name:'',param:CFG.params[0]?.id||'',cmp:'>',setpoint:0,grace_s:null});renderRules()};
$('#save').onclick=async()=>{
 const body=JSON.stringify(CFG,(k,v)=>k.startsWith('_')?undefined:v);
 try{const r=await fetch('/weather/api/config',{method:'POST',headers:{'Content-Type':'application/json'},body});const j=await r.json();
  if(r.ok){msg('Saved and applied',true);CFG.params.forEach(p=>{delete p._new});CFG.rules.forEach(r=>{delete r._new})}else msg(j.error||('Error '+r.status))}catch(e){msg('Save failed: '+e)}};
(async()=>{try{META=await (await fetch('/weather/api/meta')).json();CFG=await (await fetch('/weather/api/config')).json()}catch(e){msg('Load failed: '+e)}render();poll()})();
</script></body></html>)HTMLPAGE";

}  // namespace esphome::alpaca_dome
