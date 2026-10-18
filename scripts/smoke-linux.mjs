// Native Linux smoke: isolated default-profile root, product, process and window evidence.
import {spawn, execFileSync} from 'node:child_process';
import {mkdirSync, mkdtempSync, readFileSync, writeFileSync, readdirSync} from 'node:fs';
import {dirname, resolve, join, relative} from 'node:path';
import {createServer} from 'node:http';
import assert from 'node:assert/strict';
const [binaryArg, backend, outputArg] = process.argv.slice(2);
if (!binaryArg || !['wayland','x11','headless'].includes(backend) || !outputArg || process.platform !== 'linux')
  throw Error('Usage (Linux): node scripts/smoke-linux.mjs BINARY wayland|x11|headless OUTPUT.json');
const binary=resolve(binaryArg), output=resolve(outputArg);
mkdirSync(dirname(output),{recursive:true});
const root=resolve(import.meta.dirname,'../.local/smoke'); mkdirSync(root,{recursive:true});
const config=mkdtempSync(join(root,'config-'));
const args=['--no-first-run','--no-default-browser-check','--remote-debugging-pipe','--enable-automation',
  ...(backend==='headless'?['--headless=new']:[`--ozone-platform=${backend}`]),'about:blank'];
// Leave default sandbox/site-isolation policy intact. XDG override avoids real profiles
// while testing the source's default profile basename (no --user-data-dir).
const launchEnv={...process.env,XDG_CONFIG_HOME:config,CHROME_CONFIG_HOME:config,XDG_CACHE_HOME:join(config,'cache')};
delete launchEnv.CHROME_USER_DATA_DIR;
delete launchEnv.CHROME_DESKTOP;
if(backend==='wayland') assert(launchEnv.WAYLAND_DISPLAY,'Wayland session required');
if(backend==='x11') assert(launchEnv.DISPLAY,'X11 display required');
const report={started_at:new Date().toISOString(),binary,backend,args,config,
  evidence_scope:backend==='headless'?'headless only':'native headed launch',checks:{},observations:{},failures:[]};
let stderr='',buffer=Buffer.alloc(0),seq=0,alive=true;
const pending=new Map();
const browser=spawn(binary,args,{env:launchEnv,stdio:['ignore','ignore','pipe','pipe','pipe']});
function rejectAll(error){alive=false;for(const p of pending.values()){clearTimeout(p.timer);p.reject(error);}pending.clear();}
browser.on('error',rejectAll);browser.on('exit',code=>rejectAll(Error(`Browser exited ${code}`)));
browser.stderr.on('data',b=>stderr+=b);
browser.stdio[4].on('data',data=>{buffer=Buffer.concat([buffer,data]);let end;
  while((end=buffer.indexOf(0))!==-1){const raw=buffer.subarray(0,end).toString();buffer=buffer.subarray(end+1);if(!raw)continue;
    const msg=JSON.parse(raw),p=pending.get(msg.id);if(p){pending.delete(msg.id);clearTimeout(p.timer);msg.error?p.reject(Error(JSON.stringify(msg.error))):p.resolve(msg.result);}}});
function send(method,params={},sessionId){return new Promise((resolve,reject)=>{
  if(!alive)return reject(Error('Browser unavailable'));
  const id=++seq,timer=setTimeout(()=>{pending.delete(id);reject(Error(`Timeout ${method}`));},15000);
  pending.set(id,{resolve,reject,timer});browser.stdio[3].write(JSON.stringify({id,method,params,...(sessionId?{sessionId}:{})})+'\0');});}
const sleep=ms=>new Promise(r=>setTimeout(r,ms));
async function page(url){const {targetId}=await send('Target.createTarget',{url});const {sessionId}=await send('Target.attachToTarget',{targetId,flatten:true});
  for(let i=0;i<50;i++){const r=await send('Runtime.evaluate',{expression:'({ready:document.readyState,url:location.href})',returnByValue:true},sessionId);if(r.result.value?.ready==='complete' && r.result.value?.url===url)break;await sleep(100);}return{targetId,sessionId};}
async function text(sessionId){return(await send('Runtime.evaluate',{expression:'document.body.innerText',returnByValue:true},sessionId)).result.value;}
async function check(name,fn){try{report.checks[name]=await fn();}catch(e){report.failures.push(name);report.checks[name]={error:String(e)};}}
const server=createServer((req,res)=>{res.writeHead(200,{'Content-Type':'text/html'});res.end(req.url==='/frame'?'<h2>Isolated frame</h2>':`<!doctype html><title>Surf native smoke</title><h1>Surf native smoke</h1><iframe src="http://127.0.0.1:${server.address().port}/frame"></iframe>`);});
await new Promise(r=>server.listen(0,'127.0.0.1',r));
try{
  report.browser=await send('Browser.getVersion');
  await check('profile_and_identity',async()=>{const p=await page('chrome://version');const body=await text(p.sessionId);report.observations.version=body;
    if(backend==='headless'){
      // Upstream headless_mode_init.cc creates a unique temporary profile
      // beneath the default product directory plus "-headless".
      const profile=body.match(/^Profile Path\s+(.+)$/m)?.[1];
      assert(profile,'Profile path must be reported');
      assert(/^scoped_dir[^/]+\/Default$/.test(relative(join(config,'surf-headless'),profile)),
        'Headless profile must be isolated under config/surf-headless/scoped_dir*/Default');
    }else{
      assert(body.includes(join(config,'surf','Default')), 'Default profile must be under isolated config/surf/Default');
    }
    assert(/\bSurf\b/.test(body),'Product identity must include Surf');
    const image=await send('Page.captureScreenshot',{format:'png'},p.sessionId);writeFileSync(output+'.version.png',Buffer.from(image.data,'base64'));return body;});
  await check('sandbox',async()=>{const p=await page('chrome://sandbox'),body=await text(p.sessionId);report.observations.sandbox=body;
    assert(/Seccomp-BPF sandbox\s+Yes/.test(body),'Seccomp-BPF sandbox missing');assert(/Layer 1 Sandbox\s+Namespace/.test(body),'Namespace sandbox missing');return body;});
  await check('site_isolation',async()=>{const p=await page('chrome://process-internals');
    await send('Runtime.evaluate',{expression:"Array.from(document.querySelectorAll('a,button')).find(e=>e.textContent.trim()==='Site Isolation')?.click()"},p.sessionId);await sleep(300);
    const body=await text(p.sessionId);report.observations.site_isolation=body;
    assert(body.includes('Site Per Process'),'Default Site Per Process missing');return body;});
  const p=await page(`http://localhost:${server.address().port}/`);await sleep(700);
  report.checks.frame_tree=await send('Page.getFrameTree',{},p.sessionId);
  const image=await send('Page.captureScreenshot',{format:'png'},p.sessionId);writeFileSync(output+'.page.png',Buffer.from(image.data,'base64'));
  await check('renderer_processes',async()=>{const {processInfo}=await send('SystemInfo.getProcessInfo');
    const renderers=processInfo.filter(p=>p.type==='renderer');assert(renderers.length>=2,'Expected multiple renderer processes');
    return renderers.map(p=>{const body=readFileSync(`/proc/${p.id}/status`,'utf8');assert(/NoNewPrivs:\s+1/.test(body),'Renderer NoNewPrivs missing');assert(/Seccomp:\s+2/.test(body),'Renderer seccomp filter missing');return{pid:p.id,status:body.split('\n').filter(l=>/^(Name|NoNewPrivs|Seccomp|Seccomp_filters):/.test(l)).join('\n')};});});
  if(backend!=='headless')await check('native_window',async()=>{
    // This host is Hyprland. Native runner configurations can add their own
    // equivalent compositor inspection; absence must fail, not silently pass.
    const clients=JSON.parse(execFileSync('hyprctl',['clients','-j'],{encoding:'utf8'}));
    const matches=clients.filter(w=>w.pid===browser.pid);assert(matches.length,'No mapped compositor window for browser PID');
    assert(matches.every(w=>w.mapped),'Browser window must be mapped');
    assert(matches.every(w=>w.class.toLowerCase()==='surf'),'Window application ID must be Surf');
    assert(matches.every(w=>w.title.endsWith(' - Surf')),'Browser window title must identify Surf');
    assert(matches.every(w=>Boolean(w.xwayland)===(backend==='x11')),'Compositor backend mismatch');
    return matches.map(({pid,title,class:klass,xwayland,mapped,size})=>({pid,title,class:klass,xwayland,mapped,size}));
  });
}catch(e){report.failures.push('launch_or_protocol');report.error=String(e);}
finally{
  try{await send('Browser.close');}catch{}
  browser.kill('SIGTERM');await sleep(200);if(browser.exitCode===null)browser.kill('SIGKILL');
  rejectAll(Error('Smoke complete'));server.close();
  report.completed_at=new Date().toISOString();report.passed=report.failures.length===0;
  writeFileSync(output,JSON.stringify(report,null,2)+'\n');writeFileSync(output+'.stderr.log',stderr);
  console.log(JSON.stringify({passed:report.passed,output,failures:report.failures}));process.exitCode=report.passed?0:1;
}
