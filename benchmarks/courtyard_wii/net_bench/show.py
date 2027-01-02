import json,sys
for k,r in json.load(open(sys.argv[1])).items():
    c=r['client']
    f=lambda h:'/'.join(f"{c[h][x]/1000:.1f}" for x in ('p50','p95','p99','max'))
    print(k,'rtt',r['rtt_ms'],'chk',r['checks_ok'],'/',r['checks_sent'],'bad',r['checks_bad'],'rec',r['recover_ms'])
    print('  frames',c['frame']['n'],'fps',round(1e6/c['frame']['mean'],2),'over',c['over1'],c['over2'],'fmax',c['frame']['max'],'work',f('work'),'gap',f('gap'),'input',f('input'),'n',c['input']['n'],'lost',c['lost_inputs'],'off',c['offline_frames'],c['offline_over1'],'drops',c['drops'],'B/s',int(c['bytes']/r['secs']))
