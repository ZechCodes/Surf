// Real accepted workerd backend + native process + isolated Linux Secret Service.
// No credential/body logs. Each native invocation restarts, testing persistence.
import {spawn,execFileSync} from 'node:child_process';
import {createInterface} from 'node:readline';
import {randomUUID,randomBytes} from 'node:crypto';
import {fileURLToPath,pathToFileURL} from 'node:url';
import path from 'node:path';
import assert from 'node:assert/strict';
const root=path.resolve(path.dirname(fileURLToPath(import.meta.url)),'../../..');
const backend=path.join(root,'.local/auth-backend/backend/cloudflare');
process.chdir(backend);
const helpers=await import(pathToFileURL(path.join(backend,'test/helpers.mjs')));
const {SignJWT}=await import(pathToFileURL(path.join(backend,'node_modules/jose/dist/webapi/index.js')));
const jwk={...helpers.publicJWK,kid:'native-integration-1'};
const issuer='https://issuer.surf-integration.net';
const config={issuer,client_id:'surf-native',audience:'surf-sync',authorization_endpoint:issuer+'/authorize',token_endpoint:issuer+'/token',revocation_endpoint:issuer+'/revoke',api_base_url:'https://sync.surf-integration.net',pinned_jwks:{keys:[jwk]}};
const h=await helpers.setup({production:true,bindings:{AUTH_ISSUER:issuer,AUTH_JWKS:JSON.stringify(config.pinned_jwks)}});
let checks=0;
const profiles=new Map();
async function credential(subject,account,device,overrides={}){
 const now=Math.floor(Date.now()/1000);
 const claims={sub:subject,iat:now,exp:now+300,auth_time:now,scope:'surf:bootstrap surf:enroll surf:sync',...(account?{account_id:account}:{}),...(device?{device_id:device}:{}),...overrides};
 return {access_token:await new SignJWT(claims).setProtectedHeader({alg:'EdDSA',typ:'at+jwt',kid:jwk.kid}).setIssuer(issuer).setAudience('surf-sync').sign(helpers.issuer.privateKey),token_type:'Bearer',expires_in:300,refresh_token:randomBytes(32).toString('base64url')};
}
function native(profile,command,options={}){
 return new Promise((resolve,reject)=>{
  const p=spawn(path.join(root,'.local/native-auth/auth-integration-driver'),[],{stdio:['pipe','pipe','pipe']});
  let result;let failed=false;let processing=Promise.resolve();
  const timer=setTimeout(()=>{p.kill('SIGKILL');reject(Error('native_timeout'));},45000);
  p.stderr.on('data',()=>{});
  createInterface({input:p.stdout}).on('line',line=>{
   processing=processing.then(async()=>{
    const message=JSON.parse(line);
    if(message.call){
     const response=await h.raw(message.call,message.token,message.body);
     let body=await response.json();
     if(options.mutate)body=options.mutate(message.call,body);
     if(options.drop===message.call&&response.status===200){p.stdin.write(JSON.stringify({drop:true})+'\n');}
     else p.stdin.write(JSON.stringify({status:response.status,body})+'\n');
    } else result=message;
   }).catch(e=>{failed=true;p.kill('SIGKILL');reject(e);});
  });
  p.on('exit',async()=>{await processing;clearTimeout(timer);if(!failed)resolve(result??{error:'native_failed'});});
  p.stdin.write(JSON.stringify({profile,config,command})+'\n');
 });
}
async function ok(profile,command,options){const r=await native(profile,command,options);assert.ok(r.result,r.error??'missing_result');checks++;return r.result;}
async function fail(profile,command,expected,options){const r=await native(profile,command,options);assert.equal(r.error,expected);checks++;return r;}
async function login(profile,subject,account,device,overrides){return ok(profile,{action:'test_credentials',tokens:await credential(subject,account,device,overrides)});}
try{
 const p='native-test-'+randomUUID(),subject=randomUUID();
 let status=await ok(p,{action:'status'});assert.equal(status.consent,false);checks++;
 const device=(await ok(p,{action:'test_device'})).device_id;
 await login(p,subject);await ok(p,{action:'enable'});
 await fail(p,{action:'bootstrap'},'network_unavailable',{drop:'/v1/bootstrap'});
 status=await ok(p,{action:'bootstrap'});const account=status.binding.account_id;
 assert.equal(status.device_id,device);checks++;
 await login(p,subject,account,device);
 await fail(p,{action:'configure_recovery'},'network_unavailable',{drop:'/v1/recovery/configure'});
 let code=(await ok(p,{action:'configure_recovery'})).recovery_code;
 await fail(p,{action:'confirm_recovery',code:code+'x'},'invalid_recovery_code');
 status=await ok(p,{action:'confirm_recovery',code});assert.equal(status.recovery_ready,true);checks++;
 await ok(p,{action:'handshake'});
 const vector=JSON.parse(await (await import('node:fs/promises')).readFile(path.join(root,'native/auth/vendor/contracts/sync/envelope-vector.json')));
 const header={...vector.operation,account_id:account,stream_id:status.binding.stream_id,device_id:device,op_id:randomUUID(),entity_id:'1:'+randomUUID()};delete header.envelope;delete header.signature;
 const payload={...vector.plaintext,visit_id:header.entity_id};
 const intent={action:'seal_history',authority_generation:status.authority_generation,header,payload};
 const seal=await ok(p,intent);assert.equal((await ok(p,intent)).operation_bytes,seal.operation_bytes);checks++;
 await fail(p,{...intent,payload:{...payload,title:'changed'}},'op_id_conflict');
 await fail(p,{...intent,authority_generation:status.authority_generation-1},'stale_authority');
 const jwt=(await credential(subject,account,device)).access_token;
 const pushed=await h.call('/v1/push',jwt,{protocol:1,operations:[JSON.parse(seal.operation_bytes)]});assert.equal(pushed.status,200);assert.equal(pushed.results[0].status,'accepted');checks++;
 const opened=await ok(p,{action:'open_history',operation_bytes:seal.operation_bytes});assert.deepEqual(opened.payload,payload);checks++;
 await ok(p,{action:'seal_committed',op_id:header.op_id,operation_bytes:seal.operation_bytes});
 await fail(p,{action:'handshake'},'wrong_account_or_root',{mutate:(route,b)=>route==='/v1/handshake'?{...b,root_signing:randomBytes(32).toString('base64url')}:b});
 await fail(p,{action:'handshake'},'roster_gap',{mutate:(route,b)=>route==='/v1/handshake'?{...b,roster_version:b.roster_version+2}:b});
 const anchor=(await ok(p,{action:'pair_anchor'})).anchor;
 const p2='native-test-'+randomUUID();const device2=(await ok(p2,{action:'test_device'})).device_id;
 await login(p2,subject,account);await ok(p2,{action:'enable'});
 const pairing=await ok(p2,{action:'begin_pair',anchor});
 await fail(p,{action:'approve_pair',ticket:pairing.ticket,fingerprint:'wrong'},'fingerprint_mismatch');
 await fail(p,{action:'approve_pair',ticket:pairing.ticket,fingerprint:pairing.fingerprint},'network_unavailable',{drop:'/v1/devices/approve'});
 await ok(p,{action:'retry_lifecycle'});
 const approved=await ok(p,{action:'pair_return'});
 await fail(p2,{action:'finish_pair',receipt:approved.receipt.slice(0,-2)+'AA'},'integrity_error');
 await ok(p2,{action:'finish_pair',receipt:approved.receipt});
 await fail(p2,{action:'finish_pair',receipt:approved.receipt},'invalid_pair_state');
 await login(p2,subject,account,device2);await ok(p2,{action:'handshake'});
 // Update recovery bundle to latest authenticated roster before code recovery.
 await ok(p,{action:'rotate_keys'});
 await fail(p2,{action:'handshake'},'roster_gap');
 const reconnect=await ok(p2,{action:'trust_request'});
 const trust=await ok(p,{action:'approve_trust',ticket:reconnect.ticket,fingerprint:reconnect.fingerprint});
 await ok(p2,{action:'finish_trust',receipt:trust.receipt});
 await ok(p2,{action:'handshake'});
 const p3='native-test-'+randomUUID();const device3=(await ok(p3,{action:'test_device'})).device_id;
 await login(p3,subject,account);await ok(p3,{action:'enable'});
 await fail(p3,{action:'begin_recovery',code},'network_unavailable',{drop:'/v1/recovery/enroll'});
 assert.equal((await ok(p3,{action:'test_device'})).device_id,device3);checks++;
 await login(p3,subject,account,device3);
 await fail(p3,{action:'continue_recovery'},'network_unavailable',{drop:'/v1/recovery/bundle'});
 const recovered=await ok(p3,{action:'continue_recovery'});assert.equal(recovered.rotation_required,true);checks++;
 await ok(p3,{action:'rotate_keys'});
 await fail(p3,{action:'test_credentials',tokens:await credential(randomUUID(),account,device3)},'wrong_account');
 await fail(p3,{action:'test_credentials',tokens:await credential(subject,account,device3,{exp:Math.floor(Date.now()/1000)-1})},'invalid_token');
 await ok(p3,{action:'revoke_device',device_id:device2});
 await fail(p2,{action:'handshake'},'account_access_denied');
 await ok(p3,{action:'rotate_keys'});
 let current=p3;
 // Reach the actual tenth lifetime device slot through native recovery, without
 // synthetic database writes. Revoked entries still occupy their original slot.
 for(let slot=4;slot<=10;slot++){
  const candidate='native-test-'+randomUUID(), candidateId=(await ok(candidate,{action:'test_device'})).device_id;
  await login(candidate,subject,account);await ok(candidate,{action:'enable'});
  if(slot===10) await fail(candidate,{action:'begin_recovery',code},'network_unavailable',{drop:'/v1/recovery/enroll'});
  else await ok(candidate,{action:'begin_recovery',code});
  await login(candidate,subject,account,candidateId);
  const complete=await ok(candidate,{action:'continue_recovery'});
  assert.equal(complete.devices.length,slot);assert.equal(complete.device_id,candidateId);checks+=2;
  await ok(candidate,{action:'rotate_keys'});current=candidate;
 }
 const finalStatus=await ok(current,{action:'handshake'});assert.equal(finalStatus.devices.length,10);checks++;
 const off=await ok(p3,{action:'sign_out'});assert.equal(off.consent,false);assert.equal(off.binding.account_id,account);checks++;
 await fail(p3,{action:'seal_history',...intent,authority_generation:off.authority_generation},'signing_disabled');
 execFileSync('gdbus',['call','--session','--dest','org.freedesktop.secrets','--object-path','/org/freedesktop/secrets','--method','org.freedesktop.Secret.Service.Lock',"['/org/freedesktop/secrets/collection/login']"],{stdio:['ignore','pipe','pipe']});
 await fail(current,{action:'status'},'secret_store_locked');
 console.log(JSON.stringify({status:'passed',checks,backend_commit:'ef4a22f2708c61a362a701e46eb747b244780c99',secret_store:'isolated GNOME Secret Service',native_process_restarts:true}));
}finally{await h.close();}
