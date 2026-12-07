import json,subprocess,sys
B='tools/bringup/bu'
def rd(sym,n,t='u32'):
    return json.loads(subprocess.check_output([B,'mem','read',sym,'--type',t,'--count',str(n)]))['values']
idx=rd('regulator_hx_index',1)[0]; fr=rd('regulator_hx_frozen',1,'u8')[0]
v=[]
for k in range(0,576,192): v+=rd('regulator_hx+%d'%(4*k),192)
rows=[v[i*9:(i+1)*9] for i in range(64)]
rows=rows[idx:]+rows[:idx]
P=['DCM','duty','m3','m12']
T=5.44
print('frozen',fr)
print(' tick path ccm en ex cap hit redo skip | vout  vin | ton_ns(a2-a4) | q2on q2off | rst1r | dac step | icmd iavg | adc cpt | oenr tbper')
n=int(sys.argv[1]) if len(sys.argv)>1 else 64
for r in rows[-n:]:
    f=r[0]; a4=r[2]&0xFFFF; a2=r[2]>>16; c2=r[3]&0xFFFF; c3=r[3]>>16
    ic=r[6]&0xFFFF; ic=ic-65536 if ic>32767 else ic
    ia=r[6]>>16; ia=ia-65536 if ia>32767 else ia
    print('%5d %-4s %d %d %d %d %d %d %d | %5d %5d | %5.0f | %5d %5d | %08x | %4d %5d | %5d %5d | %5d %5d | %04x %5d'%(
        f>>16,P[f&3],(f>>2)&1,(f>>3)&1,(f>>4)&1,(f>>5)&1,(f>>6)&1,(f>>7)&1,(f>>8)&1,
        r[1]&0xFFFF,r[1]>>16,(a2-a4)/T if a2>a4 else -1,c2,c3,r[4],r[5]&0xFFFF,r[5]>>16,ic,ia,r[7]&0xFFFF,r[7]>>16,r[8]&0xFFFF,r[8]>>16))
