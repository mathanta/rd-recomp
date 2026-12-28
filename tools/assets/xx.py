P1,P2,P3,P4,P5=11400714785074694791,14029467366897019727,1609587929392839161,9650029242287828579,2870177450012600261
M=(1<<64)-1
def rl(x,r): return ((x<<r)|(x>>(64-r)))&M
def rd(a,v): return (rl((a+v*P2)&M,31)*P1)&M
def xxh64(d,seed=0):
    n=len(d); i=0
    if n>=32:
        v=[(seed+P1+P2)&M,(seed+P2)&M,seed,(seed-P1)&M]
        while i+32<=n:
            for k in range(4): v[k]=rd(v[k],int.from_bytes(d[i:i+8],'little')); i+=8
        h=(rl(v[0],1)+rl(v[1],7)+rl(v[2],12)+rl(v[3],18))&M
        for k in range(4): h=((h^rd(0,v[k]))*P1+P4)&M
    else: h=(seed+P5)&M
    h=(h+n)&M
    while i+8<=n: h^=rd(0,int.from_bytes(d[i:i+8],'little')); h=(rl(h,27)*P1+P4)&M; i+=8
    if i+4<=n: h^=(int.from_bytes(d[i:i+4],'little')*P1)&M; h=(rl(h,23)*P2+P3)&M; i+=4
    while i<n: h^=(d[i]*P5)&M; h=(rl(h,11)*P1)&M; i+=1
    h^=h>>33; h=(h*P2)&M; h^=h>>29; h=(h*P3)&M; return h^(h>>32)
