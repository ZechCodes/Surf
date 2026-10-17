// Fresh-profile, dependency-free CDP probe. Node >=22; no account credentials.
import { spawn, execFileSync } from 'node:child_process';
import { mkdirSync, mkdtempSync, readFileSync, writeFileSync, chmodSync } from 'node:fs';
import { resolve, join } from 'node:path';
import { performance } from 'node:perf_hooks';

const [binary, extension, output] = process.argv.slice(2);
if (!binary || !extension || !output) throw new Error('Usage: node runtime.mjs BROWSER EXTENSION_DIR OUTPUT.json');
const root = resolve(import.meta.dirname, '.local');
mkdirSync(root, { recursive: true });
const profile = mkdtempSync(join(root, 'profile-'));
const nativeHost = join(profile, 'surf-native-probe.py');
writeFileSync(nativeHost, `#!/usr/bin/env python3
import sys, struct, json
while True:
    header = sys.stdin.buffer.read(4)
    if len(header) != 4: break
    size = struct.unpack('<I', header)[0]
    if size > 65536: break
    msg = json.loads(sys.stdin.buffer.read(size))
    out = json.dumps({'type': 'pong', 'probe': msg.get('probe')}).encode()
    sys.stdout.buffer.write(struct.pack('<I', len(out)) + out)
    sys.stdout.buffer.flush()
`);
chmodSync(nativeHost, 0o700);
mkdirSync(join(profile, 'NativeMessagingHosts'));
writeFileSync(join(profile, 'NativeMessagingHosts/com.surf.foundation_probe.json'), JSON.stringify({
  name:'com.surf.foundation_probe', description:'Isolated Surf transport probe', path:nativeHost,
  type:'stdio', allowed_origins:['chrome-extension://fcoeoabgfenejglbffodgkkbkcdhcgfn/']
}));
const args = ['--headless=new', '--no-first-run', '--no-default-browser-check',
  '--remote-debugging-pipe', '--site-per-process', '--enable-automation',
  `--user-data-dir=${profile}`, `--load-extension=${resolve(extension)}`, 'about:blank'];
const report = { started_at: new Date().toISOString(), binary: resolve(binary), args,
  profile_policy: 'new empty directory; no account data imported', checks: {} };
let stderr = '', pending = new Map(), sequence = 0, buffer = Buffer.alloc(0);
const started = performance.now();
const browser = spawn(binary, args, { stdio: ['ignore', 'ignore', 'pipe', 'pipe', 'pipe'] });
browser.stderr.on('data', b => { stderr += b; });
browser.on('error', e => { for (const p of pending.values()) p.reject(e); });
browser.on('exit', code => { for (const p of pending.values()) p.reject(new Error(`Browser exited ${code}`)); });
browser.stdio[4].on('data', data => {
  buffer = Buffer.concat([buffer, data]);
  let end;
  while ((end = buffer.indexOf(0)) !== -1) {
    const raw = buffer.subarray(0, end).toString(); buffer = buffer.subarray(end + 1);
    if (!raw) continue;
    const msg = JSON.parse(raw), waiter = pending.get(msg.id);
    if (waiter) { pending.delete(msg.id); clearTimeout(waiter.timer); msg.error ? waiter.reject(new Error(JSON.stringify(msg.error))) : waiter.resolve(msg.result); }
  }
});
function send(method, params = {}, sessionId) {
  return new Promise((resolve, reject) => {
    const id = ++sequence;
    const timer = setTimeout(() => { pending.delete(id); reject(new Error(`Timeout: ${method}`)); }, 20000);
    pending.set(id, { resolve, reject, timer });
    browser.stdio[3].write(JSON.stringify({ id, method, params, ...(sessionId ? {sessionId} : {}) }) + '\0');
  });
}
const sleep = ms => new Promise(r => setTimeout(r, ms));
async function evaluate(session, expression, userGesture = false) {
  const r = await send('Runtime.evaluate', { expression, awaitPromise: true, returnByValue: true, userGesture }, session);
  if (r.exceptionDetails) throw new Error(JSON.stringify(r.exceptionDetails));
  return r.result.value;
}
async function page(url) {
  const {targetId} = await send('Target.createTarget', {url});
  const {sessionId} = await send('Target.attachToTarget', {targetId, flatten: true});
  await sleep(700);
  return {targetId, sessionId};
}
try {
  report.browser = await send('Browser.getVersion');
  report.launch_to_cdp_ms = Math.round(performance.now() - started);
  let worker;
  for (let i = 0; i < 50; ++i) {
    const {targetInfos} = await send('Target.getTargets');
    worker = targetInfos.find(t => t.type === 'service_worker' && t.url.startsWith('chrome-extension://fcoeoabgfenejglbffodgkkbkcdhcgfn/'));
    if (worker) break;
    await sleep(200);
  }
  if (!worker) throw new Error('Claude service worker did not start');
  report.worker = worker;
  const {sessionId} = await send('Target.attachToTarget', {targetId: worker.targetId, flatten: true});
  let ready = false;
  for(let i=0;i<50;++i) {
    ready = await evaluate(sessionId, `typeof globalThis.chrome?.runtime?.getManifest === 'function'`);
    if(ready) break;
    await sleep(100);
  }
  if(!ready) throw new Error('Extension worker bindings did not initialize');
  report.checks.identity_and_apis = await evaluate(sessionId, `(async()=>({id: chrome.runtime.id, version: chrome.runtime.getManifest().version,
    redirect: chrome.identity.getRedirectURL(), platform: await chrome.runtime.getPlatformInfo(),
    apis: Object.fromEntries(['sidePanel','storage','scripting','debugger','tabGroups','tabs','alarms','notifications','webNavigation','declarativeNetRequest','offscreen','downloads','identity','system'].map(k=>[k,typeof chrome[k]])),
    permissions: await chrome.permissions.getAll(), nativeMessaging: typeof chrome.runtime.connectNative}))()`);
  report.checks.operations = await evaluate(sessionId, `(async()=>{
    const result = {}; const check = async(name,fn)=>{try {result[name]={ok:true,value:await fn()}}catch(e){result[name]={ok:false,error:String(e)}}};
    let tab;
    await check('tabs.create', async()=>{tab=await chrome.tabs.create({url:'https://example.com',active:true});return {id:tab.id}});
    await new Promise(r=>setTimeout(r,1500));
    await check('storage.local',async()=>{await chrome.storage.local.set({surfProbe:'roundtrip'});const r=await chrome.storage.local.get('surfProbe');await chrome.storage.local.remove('surfProbe');return r});
    await check('storage.session',async()=>{await chrome.storage.session.set({surfProbe:'roundtrip'});const r=await chrome.storage.session.get('surfProbe');await chrome.storage.session.remove('surfProbe');return r});
    await check('storage.managed',()=>chrome.storage.managed.get(null));
    await check('scripting.executeScript',()=>chrome.scripting.executeScript({target:{tabId:tab.id},func:()=>({title:document.title,origin:location.origin})}));
    await check('tabGroups',async()=>{const id=await chrome.tabs.group({tabIds:[tab.id]});await chrome.tabGroups.update(id,{title:'Surf probe',color:'blue'});return await chrome.tabGroups.get(id)});
    await check('debugger',async()=>{await chrome.debugger.attach({tabId:tab.id},'1.3');try{return await chrome.debugger.sendCommand({tabId:tab.id},'Runtime.evaluate',{expression:'document.title',returnByValue:true})}finally{await chrome.debugger.detach({tabId:tab.id})}});
    await check('alarms',async()=>{await chrome.alarms.create('surf-probe',{delayInMinutes:1});const a=await chrome.alarms.get('surf-probe');await chrome.alarms.clear('surf-probe');return a});
    await check('DNR.sessionRules',()=>chrome.declarativeNetRequest.getSessionRules());
    await check('sidePanel.setOptions',async()=>{await chrome.sidePanel.setOptions({tabId:tab.id,path:'sidepanel.html',enabled:true});return await chrome.sidePanel.getOptions({tabId:tab.id})});
    await check('sidePanel.open',()=>chrome.sidePanel.open({tabId:tab.id}));
    await check('offscreen',async()=>{const exists=await chrome.offscreen.hasDocument();if(!exists)await chrome.offscreen.createDocument({url:'offscreen.html',reasons:['AUDIO_PLAYBACK'],justification:'Surf API compatibility probe'});const active=await chrome.offscreen.hasDocument();if(!exists)await chrome.offscreen.closeDocument();return {active}});
    await check('downloads.search',()=>chrome.downloads.search({limit:1}));
    await check('webNavigation.getAllFrames',()=>chrome.webNavigation.getAllFrames({tabId:tab.id}));
    await check('notifications.permission',()=>chrome.notifications.getPermissionLevel());
    await check('nativeMessaging.absentHost',()=>new Promise(resolve=>{const p=chrome.runtime.connectNative('com.surf.probe_intentionally_missing');p.onDisconnect.addListener(()=>resolve({error:chrome.runtime.lastError?.message}));setTimeout(()=>{p.disconnect();resolve({timeout:true})},3000)}));
    await check('nativeMessaging.syntheticRoundtrip',()=>new Promise((resolve,reject)=>{const p=chrome.runtime.connectNative('com.surf.foundation_probe');const t=setTimeout(()=>{p.disconnect();reject(new Error('Native host timeout'))},3000);p.onMessage.addListener(msg=>{clearTimeout(t);resolve(msg);p.disconnect()});p.onDisconnect.addListener(()=>{clearTimeout(t);if(chrome.runtime.lastError)reject(new Error(chrome.runtime.lastError.message))});p.postMessage({probe:'surf-roundtrip'})}));
    await check('contexts',()=>chrome.runtime.getContexts({}));
    return result;
  })()`, true);
  const probeTabId = report.checks.operations['tabs.create'].value?.id;
  try {
    report.checks.side_panel_immediate_gesture = await evaluate(sessionId,
      `chrome.sidePanel.open({tabId:${probeTabId}}).then(()=>({opened:true}),e=>({opened:false,error:String(e)}))`, true);
    await sleep(300);
    report.checks.panel_contexts = await evaluate(sessionId, `chrome.runtime.getContexts({contextTypes:['SIDE_PANEL']})`);
  } catch(e) { report.checks.side_panel_immediate_gesture = {error:String(e)}; }
  const panel = await page('chrome-extension://fcoeoabgfenejglbffodgkkbkcdhcgfn/sidepanel.html');
  await sleep(1500);
  report.checks.panel_document = await evaluate(panel.sessionId, '({title:document.title,text:document.body.innerText.slice(0,5000)})');
  const screenshot = await send('Page.captureScreenshot', {format:'png'}, panel.sessionId);
  writeFileSync(output+'.login.png', Buffer.from(screenshot.data,'base64'));
  const panelTab = await evaluate(panel.sessionId, `chrome.tabs.getCurrent().then(async t=>{await chrome.sidePanel.setOptions({tabId:t.id,path:'sidepanel.html',enabled:true});return t.id})`);
  await evaluate(panel.sessionId, `(()=>{const b=document.createElement('button');b.id='surf-probe-open';b.textContent='Surf probe';b.style='position:fixed;left:0;top:0;width:120px;height:40px;z-index:2147483647';b.onclick=()=>{chrome.sidePanel.open({tabId:${panelTab}}).then(()=>globalThis.surfPanelProbe={opened:true},e=>globalThis.surfPanelProbe={opened:false,error:String(e)})};document.body.appendChild(b)})()`);
  await send('Page.bringToFront',{},panel.sessionId);
  await send('Input.dispatchMouseEvent',{type:'mousePressed',x:30,y:20,button:'left',clickCount:1},panel.sessionId);
  await send('Input.dispatchMouseEvent',{type:'mouseReleased',x:30,y:20,button:'left',clickCount:1},panel.sessionId);
  await sleep(500);
  report.checks.side_panel_trusted_click = await evaluate(panel.sessionId, 'globalThis.surfPanelProbe ?? {missing:true}');
  report.checks.panel_contexts = await evaluate(sessionId, `chrome.runtime.getContexts({contextTypes:['SIDE_PANEL']})`);
  await evaluate(panel.sessionId, `document.querySelector('#surf-probe-open').remove()`);
  const loginButton = await evaluate(panel.sessionId, `(()=>{const b=[...document.querySelectorAll('button')].find(e=>e.textContent.trim()==='Log in');if(!b)return null;const r=b.getBoundingClientRect();return {x:r.x+r.width/2,y:r.y+r.height/2}})()`);
  if(loginButton) {
    await send('Page.bringToFront',{},panel.sessionId);
    await send('Input.dispatchMouseEvent',{type:'mousePressed',...loginButton,button:'left',clickCount:1},panel.sessionId);
    await send('Input.dispatchMouseEvent',{type:'mouseReleased',...loginButton,button:'left',clickCount:1},panel.sessionId);
    await sleep(1300);
    const {targetInfos} = await send('Target.getTargets');
    report.checks.login_navigation = targetInfos.filter(t=>t.url.startsWith('https://claude.ai/')).map(t=>{const u=new URL(t.url);return {origin:u.origin,path:u.pathname,query_keys:[...u.searchParams.keys()],client_id:u.searchParams.get('client_id'),redirect_uri:u.searchParams.get('redirect_uri'),code_challenge_method:u.searchParams.get('code_challenge_method')}});
  }
  const sandbox = await page('chrome://sandbox');
  report.checks.sandbox = await evaluate(sandbox.sessionId, 'document.body.innerText');
  const isolation = await page('chrome://process-internals');
  await evaluate(isolation.sessionId, `Array.from(document.querySelectorAll('a,button')).find(e=>e.textContent.trim()==='Site Isolation')?.click()`);
  await sleep(300);
  report.checks.site_isolation = await evaluate(isolation.sessionId, 'document.body.innerText');
  report.checks.process_security = execFileSync('ps', ['-eo','pid,ppid,args'], {encoding:'utf8'}).split('\n').filter(l=>l.includes(profile)).map(l=>{
    const pid=l.trim().split(/\s+/)[0];let status='';try{status=readFileSync(`/proc/${pid}/status`,'utf8').split('\n').filter(x=>/^(Name|NoNewPrivs|Seccomp|Seccomp_filters):/.test(x)).join('\n')}catch{}return {command:l.trim(),status};
  });
  report.unexpected_failures = Object.entries(report.checks.operations)
    .filter(([name,result])=>name!=='sidePanel.open' && !result.ok).map(([name])=>name);
  if(!report.checks.side_panel_trusted_click?.opened) report.unexpected_failures.push('side_panel_trusted_click');
  if(!report.checks.panel_contexts?.length) report.unexpected_failures.push('SIDE_PANEL context');
  if(!report.checks.site_isolation.includes('Site Per Process')) report.unexpected_failures.push('site_isolation');
  if(process.platform==='linux' && !report.checks.sandbox.includes('Seccomp-BPF sandbox\tYes')) report.unexpected_failures.push('sandbox');
  report.outcome = report.unexpected_failures.length ? 'completed-with-failures' : 'completed';
  if(report.unexpected_failures.length) process.exitCode=1;
} catch (e) { report.outcome = 'failed'; report.error = String(e); process.exitCode = 1; }
finally {
  report.elapsed_ms = Math.round(performance.now()-started);
  try { await send('Browser.close'); } catch {}
  browser.kill('SIGTERM');
  for (const p of pending.values()) clearTimeout(p.timer);
  writeFileSync(output, JSON.stringify(report,null,2)+'\n');
  writeFileSync(output+'.stderr.log', stderr);
  console.log(JSON.stringify({outcome:report.outcome,output,launch_to_cdp_ms:report.launch_to_cdp_ms,error:report.error}));
}
