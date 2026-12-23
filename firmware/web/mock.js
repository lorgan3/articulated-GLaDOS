// Development only (index.html's line marked dev; not in the firmware): stands in for the board's /api so the UI
// runs from a plain file. Same JSON as stateJson() in src/main.cpp; joints ramp at the set speed.
(()=>{const D=[['lift',0,60,0,17,22/9],['bend',-20,60,-20,170,-2],['roll',-45,45,0,90,1],['yaw',-90,90,0,90,-1]];
const J=D.map(([name,dmin,dmax,start,servoHome,per])=>{const a=start+(0-servoHome)/per,b=start+(180-servoHome)/per;
 return {name,designMin:dmin,designMax:dmax,start,servoHome,home:start,enabled:true,per,travelMin:Math.min(a,b),travelMax:Math.max(a,b),min:dmin,max:dmax,pos:start,target:start,attached:true}});
let speed=60,eye=180;const talk={state:'asleep',motion:true,speaking:false,sender:'',port:7700,volume:60,view:{lift:30,bend:41,yaw:30}};const cl=(v,a,b)=>Math.min(b,Math.max(a,v));
const cmd=(j,a)=>{return cl(j.servoHome+j.per*(a-j.start),0,180)};
const state=()=>({joints:J.map(j=>({...j,servo:cmd(j,j.pos),assemblyServo:cmd(j,j.start)})),speed,eye,
 wifi:{connected:false,ssid:'',ip:'',rssi:0,ap:true,apSsid:'GLaDOS-DEMO',host:'glados.local'},talk});
const byName=n=>J.find(j=>j.name==n),wake=()=>{talk.state='awake';['lift','bend','yaw'].forEach(n=>{const j=byName(n);if(!j.enabled)return;j.target=cl(talk.view[n],j.min,j.max);j.attached=true});byName('roll').target=byName('roll').home};
setInterval(()=>{J.forEach(j=>{if(!j.attached)return;const e=j.target-j.pos,st=120*speed/100*0.03;j.pos=Math.abs(e)<=st?j.target:j.pos+Math.sign(e)*st})},30);
const ok=o=>new Response(JSON.stringify(o),{status:200}),bad=m=>new Response(m,{status:400});
window.fetch=async(url,o={})=>{const p=url.replace('/api/',''),q=new URLSearchParams(o.body||''),n=q.get('j');
 const on=J.filter(j=>j.enabled),sel=(p.startsWith('config')?J:on).filter(j=>n=='all'||j.name==n);await new Promise(r=>setTimeout(r,30));
 if(['move','home','assembly','release','talk/sleep'].includes(p))talk.state='asleep';
 switch(p){case 'state':return ok(state());
 case 'move':sel.forEach(j=>{j.target=cl(+q.get('a'),j.min,j.max);j.attached=true});return ok(state());
 case 'home':on.forEach(j=>{j.target=cl(j.home,j.min,j.max);j.attached=true});return ok(state());
 case 'assembly':sel.forEach(j=>{j.pos=j.target=j.start;j.attached=true});return ok(state());
 case 'release':sel.forEach(j=>j.attached=false);return ok(state());
 case 'config':{const j=sel[0],v=k=>q.has(k)?+q.get(k):j[k];const mn=cl(v('min'),j.travelMin,j.travelMax),mx=cl(v('max'),j.travelMin,j.travelMax);
  if(mn>mx)return bad('min is above max');Object.assign(j,{min:mn,max:mx,home:cl(v('home'),mn,mx)});
  if(q.has('enabled')){j.enabled=q.get('enabled')=='1';if(!j.enabled){j.attached=false;j.target=j.pos}talk.state='asleep'}
  j.target=cl(j.target,j.min,j.max);return ok(state())}
 case 'config/reset':sel.forEach(j=>Object.assign(j,{min:j.designMin,max:j.designMax,home:j.start}));return ok(state());
 case 'speed':speed=cl(+q.get('v'),5,100);return ok(state());
 case 'eye':eye=+q.get('v');return ok(state());
 case 'talk/view':['lift','bend','yaw'].forEach(k=>talk.view[k]=q.has(k)?+q.get(k):byName(k).pos);return ok(state());
 case 'talk/wake':if(!talk.motion)return bad('moving while speaking is off');wake();return ok(state());
 case 'talk/sleep':return ok(state());
 case 'talk/stop':talk.speaking=false;return ok(state());
 case 'talk/test':talk.speaking=true;setTimeout(()=>talk.speaking=false,1100);return ok(state());
 case 'talk/config':if(q.has('motion'))talk.motion=q.get('motion')=='1';if(q.has('volume'))talk.volume=+q.get('volume');if(!talk.motion)talk.state='asleep';return ok(state());
 case 'wifi/scan':await new Promise(r=>setTimeout(r,600));return ok([{ssid:'Home',rssi:-48,open:false},{ssid:'Neighbours 5G',rssi:-71,open:false},{ssid:'Cafe',rssi:-80,open:true}]);
 case 'wifi':return new Response('saved, restarting (demo: nothing happens)');
 case 'wifi/forget':return new Response('forgotten (demo)');
 default:return bad('demo: '+p)}};})();
