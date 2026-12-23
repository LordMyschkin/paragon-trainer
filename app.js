"use strict";

const UUID = {service:0x1826, feature:0x2acc, data:0x2acd, speedRange:0x2ad4, inclineRange:0x2ad5, control:0x2ad9};
const key = "paragon.programs.v1";
const defaults = [
  {id:"dauerlauf",name:"Dauerlauf",phases:[{kind:"time",amount:90,speed:9,incline:3}]},
  {id:"wechsel",name:"3-km-Wechsel",phases:[{kind:"distance",amount:1,speed:9,incline:0},{kind:"distance",amount:1,speed:10,incline:0},{kind:"distance",amount:1,speed:9,incline:2}]}
];
const $ = id => document.getElementById(id);
const format = (n,d=1) => n == null ? "—" : n.toFixed(d).replace(".",",");
let programs;
try { const stored=JSON.parse(localStorage.getItem(key)); programs=Array.isArray(stored)&&stored.length?stored:defaults; }
catch { programs=defaults; }
let selected=programs[0].id, editing=null, active=null, lastData=0, lastDistance=0;
let reading={speed:null,incline:null,distance:null};
let bounds={speed:[0.8,20],incline:[0,15]};
let device=null, server=null, control=null, dataChar=null, hasControl=false, supports={speed:false,incline:false};
let commandChain=Promise.resolve(), pending=null;
let runGeneration=0, phaseApplying=false, stopping=false;
const delay=ms=>new Promise(resolve=>setTimeout(resolve,ms));

function status(value){ $("status").textContent=value; }
function message(value){ $("message").textContent=value; $("message").hidden=!value; }
function save(){ localStorage.setItem(key,JSON.stringify(programs)); }
function selectedProgram(){ return programs.find(p=>p.id===selected); }
function renderPrograms(){
  const menu=$("program"); menu.replaceChildren();
  for(const p of programs){const o=document.createElement("option");o.value=p.id;o.textContent=p.name;menu.append(o);}
  if(!selectedProgram()) selected=programs[0]?.id;
  menu.value=selected||"";
  const list=$("phases"); list.replaceChildren();
  for(const phase of selectedProgram()?.phases||[]){
    const li=document.createElement("li");
    li.textContent=`${format(phase.amount)} ${phase.kind==="distance"?"km":"min"} · ${format(phase.speed)} km/h · ${format(phase.incline)} %`;
    list.append(li);
  }
  $("edit").disabled=!selectedProgram()||!!active;
  $("new").disabled=!!active;
  renderControls();
}
function renderControls(){
  const connected=!!server?.connected;
  $("connect").disabled=connected;
  $("disconnect").disabled=!connected||!!active;
  $("speed").textContent=format(reading.speed);
  $("incline").textContent=format(reading.incline);
  $("distance").textContent=format(reading.distance==null?null:reading.distance/1000,2);
  $("capabilities").textContent=connected?`Tempo steuerbar: ${supports.speed?"Ja":"Nein"} · Steigung steuerbar: ${supports.incline?"Ja":"Nein"} · Steuerung übernommen: ${hasControl?"Ja":"Nein"}`:"Steuerfunktionen werden nach der Verbindung geprüft.";
  const fresh=Date.now()-lastData<5000;
  const needsDistance=selectedProgram()?.phases?.some(p=>p.kind==="distance");
  $("start").disabled=!!active||stopping||!connected||!hasControl||!supports.speed||!supports.incline||!fresh||reading.speed==null||(needsDistance&&(reading.distance==null||Date.now()-lastDistance>=5000));
  $("stop").disabled=!active;
  if(!active){$("training").textContent="Sicherheitsschlüssel befestigen und vor dem Start auf die seitlichen Trittflächen stellen.";$("remaining").textContent="—";}
}
function readInt16(view,offset){return view.getInt16(offset,true);}
function parseData(event){
  const v=event.target.value; if(v.byteLength<2)return;
  const flags=v.getUint16(0,true);let i=2;
  if(!(flags&1)&&i+2<=v.byteLength){reading.speed=v.getUint16(i,true)/100;i+=2;}
  if(flags&2)i+=2;
  if((flags&4)&&i+3<=v.byteLength){reading.distance=v.getUint8(i)+(v.getUint8(i+1)<<8)+(v.getUint8(i+2)<<16);lastDistance=Date.now();i+=3;}
  if((flags&8)&&i+2<=v.byteLength){reading.incline=readInt16(v,i)/10;i+=2;}
  lastData=Date.now(); renderControls();
}
function parseResponse(event){
  const v=event.target.value;
  if(v.byteLength<3||v.getUint8(0)!==0x80||!pending||pending.op!==v.getUint8(1))return;
  const current=pending;pending=null;clearTimeout(current.timer);
  if(v.getUint8(2)===1)current.resolve();
  else current.reject(Error(`Laufband hat Befehl 0x${current.op.toString(16)} abgelehnt (Code ${v.getUint8(2)}).`));
}
function command(bytes){
  const run=async()=>{
    if(!control||!server?.connected)throw Error("Keine Bluetooth-Verbindung.");
    const op=bytes[0];
    const response=new Promise((resolve,reject)=>{
      const timer=setTimeout(()=>{if(pending?.op===op)pending=null;reject(Error("Keine Bestätigung vom Laufband."));},5000);
      pending={op,resolve,reject,timer};
    });
    try {const write=control.writeValueWithResponse?.bind(control)||control.writeValue.bind(control);await write(new Uint8Array(bytes));await response;}
    catch(e){if(pending?.op===op){clearTimeout(pending.timer);pending=null;}throw e;}
  };
  const result=commandChain.catch(()=>{}).then(run);
  commandChain=result;
  return result;
}
async function optionalRead(service,id){try{return await(await service.getCharacteristic(id)).readValue();}catch{return null;}}
async function connect(){
  $("diagnostic").textContent="App-Code: Klick angekommen.";
  message("");
  if(!navigator.bluetooth){status("Web Bluetooth hier nicht verfügbar.");message("Bitte die HTTPS-Seite direkt in Bluefy öffnen und den Bluetooth-Zugriff für Bluefy erlauben.");return;}
  try{
    status("Suche Laufband …");
    $("diagnostic").textContent="App-Code: Geräteauswahl angefordert.";
    device=await navigator.bluetooth.requestDevice({acceptAllDevices:true,optionalServices:[UUID.service]});
    $("diagnostic").textContent="App-Code: Gerät ausgewählt: "+(device.name||"ohne Namen");
    device.addEventListener("gattserverdisconnected",disconnected);
    server=await device.gatt.connect();
    const service=await server.getPrimaryService(UUID.service);
    const feature=await optionalRead(service,UUID.feature);
    if(feature?.byteLength>=8){const bits=feature.getUint32(4,true);supports={speed:!!(bits&1),incline:!!(bits&2)};}
    for(const [id,name,scale,signed] of [[UUID.speedRange,"speed",100,false],[UUID.inclineRange,"incline",10,true]]){
      const v=await optionalRead(service,id);
      if(v?.byteLength>=4){const a=signed?v.getInt16(0,true):v.getUint16(0,true),b=signed?v.getInt16(2,true):v.getUint16(2,true);if(a<=b)bounds[name]=[a/scale,b/scale];}
    }
    dataChar=await service.getCharacteristic(UUID.data);
    dataChar.addEventListener("characteristicvaluechanged",parseData);
    await dataChar.startNotifications();
    try{
      control=await service.getCharacteristic(UUID.control);
      control.addEventListener("characteristicvaluechanged",parseResponse);
      await control.startNotifications();
      await command([0]); hasControl=true;
    }catch(e){control=null;message(`FTMS-Steuerung nicht verfügbar: ${e.message}`);}
    status(`Verbunden: ${device.name||"FTMS-Laufband"}`);
  }catch(e){status("Nicht verbunden");$("diagnostic").textContent="App-Code: "+e.name+": "+e.message;if(e.name!=="NotFoundError")message(`Verbindung fehlgeschlagen: ${e.message}`);}
  renderControls();
}
function disconnected(){
  const wasActive=!!active;runGeneration++;active=null;phaseApplying=false;server=null;control=null;dataChar=null;hasControl=false;
  reading={speed:null,incline:null,distance:null};lastData=lastDistance=0;
  status("Verbindung getrennt.");renderControls();renderPrograms();
  if(wasActive)message("Verbindung unterbrochen. Bitte das Laufband direkt stoppen und prüfen.");
}
function disconnect(){if(server?.connected)server.disconnect();}
function validate(p){
  if(!p?.name?.trim()||!p.phases?.length)return false;
  return p.phases.every(x=>Number.isFinite(x.amount)&&Number.isFinite(x.speed)&&Number.isFinite(x.incline)&&
    (x.kind==="distance"?x.amount>=0.1&&x.amount<=100:x.amount>=1&&x.amount<=240)&&
    x.speed>=bounds.speed[0]&&x.speed<=bounds.speed[1]&&x.incline>=bounds.incline[0]&&x.incline<=bounds.incline[1]);
}
async function applyPhase(phase,generation){
  phaseApplying=true;
  try{
    const n=Math.round(phase.incline*10);
    await command([3,n&255,(n>>8)&255]);
    let current=Math.max(bounds.speed[0],reading.speed??bounds.speed[0]);
    while(Math.abs(current-phase.speed)>0.05){
      if(generation!==runGeneration||!active)return;
      const next=current+Math.sign(phase.speed-current)*Math.min(1,Math.abs(phase.speed-current));
      const raw=Math.round(next*100);
      await command([2,raw&255,(raw>>8)&255]);
      current=next;
      if(Math.abs(current-phase.speed)>0.05)await delay(2000);
    }
  }finally{phaseApplying=false;}
}
async function start(){
  const p=selectedProgram();if(!validate(p)){message("Programmwerte liegen außerhalb der zulässigen Bereiche.");return;}
  if($("start").disabled)return;
  runGeneration++;
  const generation=runGeneration;
  active={program:structuredClone(p),index:0,started:null,distance:null,state:"countdown",countdownUntil:Date.now()+3000};
  renderControls();renderPrograms();message("");
  try{
    await delay(3000);
    if(generation!==runGeneration||!active)return;
    active.state="starting";
    if(reading.speed<=0.1){
      const low=Math.round(bounds.speed[0]*100);
      await command([2,low&255,(low>>8)&255]);
      if(generation!==runGeneration||!active)return;
      await command([7]);
      const until=Date.now()+10000;
      while((reading.speed??0)<=0.1&&Date.now()<until){
        if(generation!==runGeneration||!active)return;
        await delay(250);
      }
      if((reading.speed??0)<=0.1)throw Error("Band meldet nach FTMS-Start keine Bewegung.");
    }
    if(generation!==runGeneration||!active)return;
    active.state="ramping";
    await applyPhase(active.program.phases[0],generation);
    if(generation!==runGeneration||!active)return;
    active.started=Date.now();active.distance=reading.distance;active.state="running";
  }catch(e){
    if(generation!==runGeneration)return;
    await stop(`Start nicht abgeschlossen: ${e.message} Bitte Laufband direkt prüfen.`);
  }
}
function fail(e){
  if(active)void stop(`Steuerbefehl fehlgeschlagen: ${e.message} Bitte Laufband direkt prüfen.`);
  else message(`Steuerbefehl fehlgeschlagen: ${e.message} Bitte Laufband direkt stoppen und prüfen.`);
}
async function stop(note){
  const wasCountdown=active?.state==="countdown";
  runGeneration++;active=null;stopping=true;renderControls();renderPrograms();
  if(wasCountdown){stopping=false;message("Start abgebrochen.");renderControls();return;}
  if(!control||!server?.connected){stopping=false;message("Keine Bluetooth-Verbindung. Bitte Laufband direkt stoppen.");renderControls();return;}
  try{await command([8,1]);message(note||"Stopp bestätigt. Bitte prüfen, ob das Laufband steht.");}
  catch(e){message(`${note||"Stopp nicht bestätigt."} Bluetooth-Stopp fehlgeschlagen: ${e.message} Bitte Stopptaste am Laufband verwenden.`);}
  finally{stopping=false;renderControls();}
}
function tick(){
  renderControls();if(!active)return;
  if(!server?.connected||Date.now()-lastData>5000){fail(Error("Keine aktuellen Laufbanddaten."));return;}
  if(active.state==="countdown"){
    $("training").textContent="Band startet in …";
    $("remaining").textContent=String(Math.max(1,Math.ceil((active.countdownUntil-Date.now())/1000)));
    return;
  }
  if(active.state==="starting"){$("training").textContent="Starte Laufband über Bluetooth …";$("remaining").textContent="—";return;}
  if(active.state==="ramping"){
    if(reading.speed<=0.1){runGeneration++;active=null;renderControls();renderPrograms();message("Laufband wurde gestoppt. Programm beendet.");return;}
    $("training").textContent="Stelle Tempo und Steigung ein …";$("remaining").textContent="—";return;
  }
  if(reading.speed<=0.1){active=null;renderControls();renderPrograms();message("Laufband wurde gestoppt. Programm beendet.");return;}
  const p=active.program.phases[active.index];
  if(p.kind==="distance"&&(!Number.isFinite(reading.distance)||Date.now()-lastDistance>5000||reading.distance<active.distance)){fail(Error("Distanzdaten fehlen oder wurden zurückgesetzt."));return;}
  const remaining=p.kind==="distance"?Math.max(0,p.amount-(reading.distance-active.distance)/1000):Math.max(0,Math.ceil(p.amount*60-(Date.now()-active.started)/1000));
  $("training").textContent=`${active.program.name} · Abschnitt ${active.index+1}/${active.program.phases.length}`;
  $("remaining").textContent=p.kind==="distance"?`${format(remaining,2)} km`:`${Math.floor(remaining/60)}:${String(remaining%60).padStart(2,"0")}`;
  if(remaining>0||phaseApplying)return;
  if(active.index+1>=active.program.phases.length){void stop("Programm beendet. Bitte prüfen, ob das Laufband steht.");return;}
  active.index++;active.state="ramping";
  const generation=runGeneration;
  void applyPhase(active.program.phases[active.index],generation).then(()=>{
    if(generation!==runGeneration||!active)return;
    active.started=Date.now();active.distance=reading.distance;active.state="running";
  }).catch(fail);
}
function phaseRow(p){
  const row=document.createElement("div");row.className="phase-row";
  row.innerHTML='<div class="phase-grid"><label>Ziel<select class="kind"><option value="time">Zeit (Minuten)</option><option value="distance">Distanz (km)</option></select></label><label>Wert<input class="amount" type="number" min="0.1" max="240" step="0.1" required></label><label>Tempo (km/h)<input class="target-speed" type="number" min="0.8" max="20" step="0.1" required></label><label>Steigung (%)<input class="target-incline" type="number" min="0" max="15" step="0.1" required></label></div><button type="button" class="secondary remove-phase">Abschnitt entfernen</button>';
  row.querySelector(".kind").value=p.kind;row.querySelector(".amount").value=p.amount;row.querySelector(".target-speed").value=p.speed;row.querySelector(".target-incline").value=p.incline;
  row.querySelector(".remove-phase").onclick=()=>row.remove();
  $("phase-editor").append(row);
}
function openEditor(isNew){
  editing=isNew?{id:crypto.randomUUID(),name:"Neues Programm",phases:[{kind:"time",amount:30,speed:5,incline:0}]}:structuredClone(selectedProgram());
  $("program-name").value=editing.name;$("phase-editor").replaceChildren();editing.phases.forEach(phaseRow);
  $("delete-program").hidden=isNew;$("editor").showModal();
}
function saveEditor(event){
  event.preventDefault();
  const p={id:editing.id,name:$("program-name").value.trim(),phases:[...$("phase-editor").children].map(row=>({kind:row.querySelector(".kind").value,amount:Number(row.querySelector(".amount").value),speed:Number(row.querySelector(".target-speed").value),incline:Number(row.querySelector(".target-incline").value)}))};
  if(!validate(p)){message("Bitte alle Abschnitte mit gültigen Werten ausfüllen.");return;}
  const i=programs.findIndex(x=>x.id===p.id);if(i<0)programs.push(p);else programs[i]=p;
  selected=p.id;save();renderPrograms();$("editor").close();message("");
}
$("connect").addEventListener("click",connect);$("disconnect").onclick=disconnect;$("start").onclick=start;$("stop").onclick=()=>void stop();
$("program").onchange=e=>{selected=e.target.value;renderPrograms();};
$("edit").onclick=()=>openEditor(false);$("new").onclick=()=>openEditor(true);
$("add-phase").onclick=()=>phaseRow({kind:"time",amount:10,speed:5,incline:0});
$("cancel-edit").onclick=()=>$("editor").close();$("editor-form").onsubmit=saveEditor;
$("delete-program").onclick=()=>{programs=programs.filter(p=>p.id!==editing.id);if(!programs.length)programs=structuredClone(defaults);selected=programs[0].id;save();renderPrograms();$("editor").close();};
document.addEventListener("visibilitychange",()=>{if(document.hidden&&active)void stop("Seite verlassen: Stopp angefordert. Bitte Laufband direkt prüfen.");});
window.addEventListener("pagehide",()=>{if(active)void stop("Seite geschlossen: Stopp angefordert. Bitte Laufband direkt prüfen.");});
if(!navigator.bluetooth)status("Web Bluetooth fehlt. Bitte in Bluefy öffnen.");
if("serviceWorker" in navigator)navigator.serviceWorker.register("service-worker.js").catch(()=>{});
renderPrograms();setInterval(tick,1000);
