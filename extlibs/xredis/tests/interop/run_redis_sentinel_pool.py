"""Keep a native C pool alive across owned real Redis/Sentinel failover."""
from pathlib import Path
import argparse,json,subprocess,tempfile,ssl,time,traceback,shutil,hashlib,select,sys
from run_redis_role import exchange as tcp_exchange
from sentinel_load_report import load_report
from run_redis_sentinel_seeds import FIXTURE_PORTS, ports_for_fixture

def sha(p):
 with Path(p).open('rb') as f:return hashlib.file_digest(f,'sha256').hexdigest()
def windows_listeners(client):
 if client.suffix.lower()!='.exe' or sys.platform=='win32':return set()
 # WSL loopback forwarding cannot own a port already listened on by Windows.
 output=subprocess.check_output(
     ['powershell.exe','-NoProfile','-NonInteractive','-Command',
      '(Get-NetTCPConnection -State Listen -ErrorAction Stop).LocalPort'],
     text=True,encoding='ascii',errors='replace',timeout=20)
 return {int(line.strip()) for line in output.splitlines() if line.strip().isdigit()}

def main():
 parser=argparse.ArgumentParser(description=__doc__)
 mode=parser.add_mutually_exclusive_group()
 mode.add_argument('--replicas',action='store_true')
 mode.add_argument('--refresh',action='store_true')
 mode.add_argument('--listen',choices=('master',))
 parser.add_argument('--client',type=Path,required=True)
 parser.add_argument('--report',type=Path,required=True)
 parser.add_argument('--server',default=shutil.which('redis-server') or 'redis-server')
 parser.add_argument('--tls',type=int,choices=(12,13))
 parser.add_argument('--openssl',type=Path,default=shutil.which('openssl'))
 parser.add_argument('--runtime-root',type=Path)
 parser.add_argument('--case',type=int,nargs=2,metavar=('FACTORY','PROTOCOL'))
 parser.add_argument('--load',type=int,nargs=4,metavar=('COUNT','RATE','SLOTS','TIMEOUT_MS'))
 trigger=parser.add_mutually_exclusive_group()
 trigger.add_argument('--control',action='store_true',help='run the same fixed-arrival workload without requesting failover')
 trigger.add_argument('--kill-primary',action='store_true',help='kill the owned primary and observe automatic Sentinel promotion')
 parser.add_argument('--rejoin',action='store_true',help='restart the former primary and verify replication and the same pool')
 parser.add_argument('--drop-increment-reply',action='store_true',help='discard a replicated INCR reply once before primary exit')
 a=parser.parse_args()
 if a.rejoin and (not a.kill_primary or a.load):parser.error('--rejoin requires --kill-primary without --load')
 if a.drop_increment_reply and (not a.kill_primary or a.rejoin or a.load or a.tls):
  parser.error('--drop-increment-reply requires plaintext --kill-primary without --rejoin or --load')
 if a.control and not a.load:parser.error('--control requires --load')
 if a.kill_primary and (not a.listen or not a.case):parser.error('--kill-primary requires --listen master and one --case')
 if a.load:
  count,rate,slots,timeout=a.load
  if not a.listen or not (0<rate<=100000 and 3*rate<=count<=min(300000,30*rate) and 1<=slots<=1024 and 1<=timeout<=10000):
   parser.error('--load requires --listen, a 3..30 second schedule, 1..1024 slots and a 1..10000 ms deadline')
 if a.tls and (not a.listen or not a.openssl):parser.error('--tls requires --listen and OpenSSL')
 matrix=[(factory,protocol) for factory in range(3) for protocol in (2,3,0)]
 if a.case:
  if tuple(a.case) not in matrix:parser.error('expected factory 0..2 and protocol 0, 2 or 3')
  matrix=[tuple(a.case)]
 client=a.client.absolute();report=a.report.absolute();report.parent.mkdir(parents=True,exist_ok=True)
 transport='mutual TLS 1.'+str(a.tls-10)+' with Redis ACL' if a.tls else 'plaintext'
 result=dict(schema=1,complete=False,mode='events-'+a.listen if a.listen else 'replica' if a.replicas else 'refresh' if a.refresh else 'master',transport=transport,client_sha256=sha(client),server_version=subprocess.check_output([a.server,'--version'],text=True).strip(),server_sha256=sha(a.server),runner_sha256=sha(__file__),fixtures=[],cases=[],limits=['Owned loopback fixture; server and client run on the same host.','Each probe holds three old leases and one queued acquisition; the old blocking command is observed server-side and checked for replay.','Refresh mode remaps Sentinel to another master and confirms the old node and connections remain live before the hint.' if a.refresh else 'Failover mode triggers a real Sentinel election.']);children=[];logs=[];launches={}
 if a.load:
  result['load']=dict(schedule=a.load,control=a.control,pool_members=3,engine_workers=2,
      ledger_helper_sha256=sha(Path(__file__).with_name('sentinel_load_report.py')))
  result['limits']=[
      'Disposable loopback topology. One controlled Sentinel FAILOVER request per election case.',
      'Three exclusive pool members; binary PING on each lease. Per-offer latency starts at the planned arrival.',
      'Windows probe may use loopback forwarding to the WSL Redis host. Client and controller clocks are independent.',
  ]
 if a.kill_primary:
  result['trigger']='primary_exit'
  result['limits'][0]='Disposable loopback topology. The verified primary process is killed once and Sentinel promotes the replica.'
 if a.drop_increment_reply:
  result['limits'][1]='Three old leases held and one acquisition queued before the relay withholds one completed INCR reply.'
  result['reply_loss_fixture_sha256']=sha(Path(__file__).with_name('sentinel_reply_loss.py'))
 def save():report.write_text(json.dumps(result,indent=2)+'\n')
 def identity(port):
  data,_=exchange(port,['INFO','SERVER']);return dict(line.split(b':',1) for line in data.split(b'\r\n') if b':' in line)
 def owned(retired=None):
  for name,port,p in children:
   if p is retired:
    assert p.poll() is not None,'owned primary still running'
    continue
   info=identity(port);expected=next(x for x in result['fixtures'] if x['name']==name);assert p.poll() is None and int(info[b'process_id'])==p.pid and info[b'run_id'].decode()==expected['run_id']
 relay=None
 temporary=tempfile.TemporaryDirectory(prefix='sentinel-discovery ',dir=a.runtime_root)
 try:
  runtime=Path(temporary.name)
  reserved=windows_listeners(client)
  ports=ports_for_fixture(reserved)
  if a.load:result['fixture_port_policy']=dict(range=[FIXTURE_PORTS.start,FIXTURE_PORTS.stop-1],windows_listeners_excluded=len(reserved))
  tls=None
  exchange=tcp_exchange
  if a.tls:
   from sentinel_tls_fixture import SentinelTls
   tls=SentinelTls(runtime,a.tls,a.openssl)
   result['public_certificate_sha256']=tls.public_hashes
   result['openssl_sha256']=sha(tls.openssl)
   result['tls_fixture_sha256']=sha(Path(__file__).with_name('sentinel_tls_fixture.py'))
   exchange=tls.exchange
  master,replica,sentinel,relay_port=ports
  def start(name,port):
   directory=runtime/name;directory.mkdir()
   args=[a.server,'--bind','127.0.0.1','--port',str(port),'--dir',str(directory),'--save','','--appendonly','no','--repl-diskless-sync-delay','0']
   if name=='replica':args+=['--replicaof','127.0.0.1',str(master)]
   if name=='sentinel':
    config=directory/'sentinel.conf';config.write_text(f'bind 127.0.0.1\nport {port}\ndir {json.dumps(str(directory))}\nsentinel monitor cache 127.0.0.1 {master} 1\nsentinel down-after-milliseconds cache 5000\nsentinel failover-timeout cache 10000\n');args=[a.server,str(config),'--sentinel']
   if tls:
    config=directory/'redis.conf'
    config.write_text(tls.config(name,port,master,directory),encoding='utf-8')
    args=[a.server,str(config)]+(['--sentinel'] if name=='sentinel' else [])
   launches[name]=args
   return launch(name,port,args,directory/'server.log')

  def launch(name,port,args,log_path):
   log=log_path.open('xb');logs.append((name,log,log_path))
   p=subprocess.Popen(args,stdout=log,stderr=subprocess.STDOUT);children.append((name,port,p));due=time.monotonic()+10
   while True:
    assert p.poll() is None,(name,'process exited',p.returncode)
    try:info=identity(port);assert int(info[b'process_id'])==p.pid;break
    except OSError:
     assert time.monotonic()<due;time.sleep(.02)
   fixture=dict(name=name,port=port,pid=p.pid,run_id=info[b'run_id'].decode())
   result['fixtures'].append(fixture);save()
   return fixture
  for name,port in zip(('master','replica','sentinel'),ports):start(name,port)

  def listed_replica(port):
   peers,_=exchange(sentinel,['SENTINEL','REPLICAS','cache'])
   for entry in peers:
    fields=dict(zip(entry[::2],entry[1::2]))
    flags=fields.get(b'flags',b'')
    if int(fields[b'port'])==port and not any(flag in flags for flag in (b's_down',b'o_down',b'disconnected')):
     return fields
   return None

  def confirm_promotable(primary,port):
   # Redis 8 Sentinel may reject an INFO sample older than five seconds
   # during election. A three-second down interval leaves room for the
   # election to use this verified sample before it ages out.
   due=time.monotonic()+12
   while True:
    peer=listed_replica(port)
    if (peer and peer[b'role-reported']==b'slave' and peer[b'master-host']==b'127.0.0.1' and
        int(peer[b'master-port'])==primary and peer[b'master-link-status']==b'ok' and
        int(peer[b'slave-priority'])>0 and int(peer[b'info-refresh'])<1000 and
        int(peer[b'last-ok-ping-reply'])<1000):
     return dict(port=port,upstream_port=primary,info_age_ms=int(peer[b'info-refresh']),
                 ping_age_ms=int(peer[b'last-ok-ping-reply']),priority=int(peer[b'slave-priority']))
    assert time.monotonic()<due,'Sentinel has no fresh promotion candidate'
    time.sleep(.05)

  def confirm_replicated(primary,former,expected):
   key='xredis-sentinel-rejoin'
   assert exchange(primary,['GET',key])[0]==expected.encode()
   due=time.monotonic()+30
   while True:
    endpoint,_=exchange(sentinel,['SENTINEL','GET-MASTER-ADDR-BY-NAME','cache'])
    source,_=exchange(primary,['ROLE'])
    role,_=exchange(former,['ROLE'])
    assert endpoint==[b'127.0.0.1',str(primary).encode()] and source[0]==b'master', 'verified primary changed'
    if (role[:4]==[b'slave',b'127.0.0.1',primary,b'connected'] and
        listed_replica(former) and exchange(former,['GET',key])[0]==expected.encode()):
     return
    assert time.monotonic()<due,'former primary did not rejoin and replicate'
    time.sleep(.05)

  due=time.monotonic()+15
  while True:
   value,_=exchange(replica,['ROLE'])
   peers,_=exchange(sentinel,['SENTINEL','REPLICAS','cache'])
   if value[3]==b'connected' and peers:break
   assert time.monotonic()<due,'replica not observed by Sentinel';time.sleep(.05)
  if a.kill_primary and not a.load:
   owned()
   assert exchange(sentinel,['SENTINEL','SET','cache','down-after-milliseconds','3000'])[0]==b'OK'
  if tls:
   owned()
   result['policy_checks']=tls.check_policy(sentinel,master)
   save()
  def stable():
   # Startup stalls can leave Sentinel serving queries in TILT while it
   # suspends elections. Wait before starting the probe and failover clock.
   due=time.monotonic()+40
   while b'sentinel_tilt:0' not in exchange(sentinel,['INFO','SENTINEL'])[0].splitlines():
    assert time.monotonic()<due,'Sentinel did not leave TILT before failover'
    time.sleep(.1)
   due=time.monotonic()+20
   while True:
    endpoint,_=exchange(sentinel,['SENTINEL','GET-MASTER-ADDR-BY-NAME','cache']);current=int(endpoint[1]);other=replica if current==master else master
    role,_=exchange(other,['ROLE']);stats,_=exchange(sentinel,['SENTINEL','MASTER','cache']);stats=dict(zip(stats[::2],stats[1::2]))
    if role[0]==b'slave' and role[3]==b'connected' and b'failover' not in stats[b'flags'] and listed_replica(other):
     return current,other
    assert time.monotonic()<due,'replica not ready for the next controlled failover';time.sleep(.05)
  for factory,protocol in matrix:
   if a.refresh:
    endpoint,_=exchange(sentinel,['SENTINEL','GET-MASTER-ADDR-BY-NAME','cache'])
    current=int(endpoint[1]);target=replica if current==master else master
   else:current,target=stable()
   owned();run=lambda port:next(x['run_id'] for x in result['fixtures'] if x['port']==port)
   initial,destination=(target,current) if a.replicas else (current,target)
   if a.control:destination=initial
   initial_run=run(initial)
   args=[str(client),str(sentinel),str(destination),initial_run,run(destination),str(factory),str(protocol),'3']
   if a.drop_increment_reply:
    from sentinel_reply_loss import KEY, ReplyLoss
    owned()
    assert exchange(current,['GET',KEY])[0] is None and exchange(target,['GET',KEY])[0] is None
    relay=ReplyLoss(('127.0.0.1',relay_port),current)
    args.extend(['events-master-reply-loss',str(current),str(relay_port)])
   elif a.rejoin:args.append('events-master-rejoin')
   elif a.listen:args.append('events-'+a.listen)
   elif a.replicas:args.append('replica')
   elif a.refresh:args.append('refresh')
   if tls:args.extend(tls.probe_args(client))
   if a.load:args.extend(['load',*map(str,a.load)])
   probe=subprocess.Popen(args,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,text=True);prefix=[]
   case=dict(factory=factory,protocol=protocol,initial_port=initial,target_port=destination,process_id=probe.pid,ready=False,exit_code=None);result['cases'].append(case);save()
   retired=None
   try:
    def expect(marker,seconds):
     due=time.monotonic()+seconds
     while True:
      ready,_,_=select.select([probe.stdout],[],[],.2)
      if ready:
       line=probe.stdout.readline();prefix.append(line)
       if line.strip()==marker:return
      if probe.poll() is not None:raise AssertionError(f'probe ended before {marker}: '+''.join(prefix)+probe.stdout.read())
      assert time.monotonic()<due,f'probe did not reach {marker}'
    if relay:
     case['reply_loss']=relay.wait()
     due=time.monotonic()+8
     while exchange(target,['GET',KEY])[0]!=b'1':
      assert time.monotonic()<due,'the withheld increment did not reach the replica'
      time.sleep(.02)
     assert exchange(current,['GET',KEY])[0]==b'1'
     case['reply_loss']['replicated_before_exit']=1
    else:
     expect('READY',25)
    if a.kill_primary and not a.load:
     case['promotion_candidate']=confirm_promotable(current,target)
    case['ready']=True
    save();owned()
    if a.load:
     probe.stdin.write('GO\n');probe.stdin.flush()
     expect('ELECT',10);marker=time.monotonic()
     case['manual_failover_requests']=0
    if a.control:
     pass
    elif a.refresh:
     exchange(sentinel,['SENTINEL','REMOVE','cache'])
     exchange(target,['REPLICAOF','NO','ONE'])
     exchange(sentinel,['SENTINEL','MONITOR','cache','127.0.0.1',str(target),'1'])
     endpoint,_=exchange(sentinel,['SENTINEL','GET-MASTER-ADDR-BY-NAME','cache'])
     old,_=exchange(current,['ROLE']);new,_=exchange(target,['ROLE'])
     clients,_=exchange(current,['CLIENT','LIST'])
     assert int(endpoint[1])==target and old[0]==new[0]==b'master' and b'cmd=blpop' in clients
     case['old_live_before_hint']=True
    else:
     sent=time.monotonic()
     if a.kill_primary:
      name,victim_port,retired=next(row for row in children if row[1]==current)
      assert name=='master' and victim_port==initial and retired.poll() is None
      retired.kill()
      exit_code=retired.wait(timeout=5)
      assert exit_code!=0
      case['primary_exit']=dict(pid=retired.pid,port=victim_port,run_id=initial_run,exit_code=exit_code)
      case['manual_failover_requests']=0
     else:
      exchange(sentinel,['SENTINEL','FAILOVER','cache'])
      case['manual_failover_requests']=1
     ack=time.monotonic();due=ack+25
     if a.kill_primary:
      case['controller_timing_seconds']=dict(signal_to_exit=ack-sent)
      if a.load:case['controller_timing_seconds']['marker_to_signal']=sent-marker
      save()
     elif a.load:
      case['controller_timing_seconds']=dict(marker_to_send=sent-marker,send_to_ack=ack-sent)
     case['interrupted_control_reads']=0
     while True:
      try:
       endpoint,_=exchange(sentinel,['SENTINEL','GET-MASTER-ADDR-BY-NAME','cache'])
       new,_=exchange(target,['ROLE'])
       old=None
       if retired is None:old,_=exchange(current,['ROLE'])
      except (ConnectionError,TimeoutError,ssl.SSLEOFError,ssl.SSLZeroReturnError,ValueError) as error:
       # Role changes can kill authenticated read-only side connections too.
       if not tls or (isinstance(error,ValueError) and str(error)!='incomplete fixture RESP line'):
        raise
       case['interrupted_control_reads']+=1
      else:
       former_ready=old is None or (old[0]==b'slave' and (not a.replicas or old[3]==b'connected'))
       if int(endpoint[1])==target and new[0]==b'master' and former_ready:
        if a.kill_primary:
         case['controller_timing_seconds']['exit_to_verified_primary']=time.monotonic()-ack
        elif a.load:
         case['controller_timing_seconds']['send_to_verified_roles']=time.monotonic()-sent
        break
      assert time.monotonic()<due,'Sentinel failover did not complete';time.sleep(.05)
    release=None if a.load or relay else 'GO\n'
    if a.rejoin:
     probe.stdin.write(release);probe.stdin.flush()
     expect('PROMOTED',25)
     assert retired is not None and retired.poll() is not None
     restart=launch('rejoined-master',current,launches['master'],runtime/'master'/'rejoin.log')
     assert restart['pid']!=retired.pid and restart['run_id']!=initial_run
     case['rejoin']=dict(restart=restart,upstream_port=target,replicated_counts=[])
     save();owned(retired)
     confirm_replicated(target,current,'1')
     case['rejoin']['replicated_counts'].append(1);save()
     release='REJOIN\n'
    output,_=probe.communicate(release,timeout=45 if a.load else 35)
    case.update(exit_code=probe.returncode,output=''.join(prefix)+output,probe_reaped=probe.poll() is not None)
    assert probe.returncode==0,case['output']
    if relay:
     assert 'REPLY-LOSS old=1 new=2 suppressed=1' in output.splitlines()
     held=relay.evidence()
     assert all(case['reply_loss'][key]==value for key,value in held.items())
     assert exchange(target,['GET',KEY])[0]==b'2'
     case['reply_loss']['after_promotion_and_new_increment']=2
    if a.rejoin:
     assert 'REJOIN verified generation=2 writes=2' in output.splitlines()
     confirm_replicated(target,current,'2')
     with (runtime/'sentinel'/'server.log').open(encoding='utf-8') as log:
      evidence=log.read()
     assert f'+switch-master cache 127.0.0.1 {current} 127.0.0.1 {target}' in evidence
     assert f'+convert-to-slave slave 127.0.0.1:{current} 127.0.0.1 {current}' in evidence
     case['rejoin']['replicated_counts'].append(2)
     case['rejoin']['sentinel_conversion']=True
    if a.load:
     ledger=report.with_name(f'{report.stem}-{factory}-{protocol}-offers.csv.gz')
     case['load']=load_report(output,a.load,a.control,ledger)
     case['output']=''.join(prefix)+'\n'.join(line for line in output.splitlines() if not line.startswith('LOAD '))
    save();owned(retired)
    print('factory',factory,'protocol',protocol,
          'fixed-arrival workload passed' if a.load else 'persistent pool refresh passed' if a.refresh else
          'persistent pool failover passed',flush=True)
   finally:
    if probe.poll() is None:probe.kill();tail,_=probe.communicate(timeout=5);case['aborted_output']=''.join(prefix)+tail
    case['probe_reaped']=probe.poll() is not None;case['exit_code']=probe.returncode;save()
    if relay:
     relay.close()
     relay=None
  result['complete']=True
 except BaseException:
  result['failure']=traceback.format_exc();raise
 finally:
  if relay:relay.close()
  for name,port,p in children:
   if p.poll() is None:p.terminate()
  for name,port,p in children:
   try:p.wait(timeout=5)
   except subprocess.TimeoutExpired:p.kill();p.wait(timeout=5)
  for name,log,log_path in logs:
   log.close();shutil.copy2(log_path,report.with_name(report.stem+'-'+name+'.log'))
  temporary.cleanup();result['runtime_material_removed']=not Path(temporary.name).exists();result['processes_terminal']=all(p.poll() is not None for _,_,p in children);save()
if __name__=='__main__':main()
