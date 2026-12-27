"""Read-only extraction of System32 DLLs from an NTFS volume inside a qcow2 image."""
import struct,sys,os,mmap
IMG,OUT=sys.argv[1:3]; WANT=set(sys.argv[3].split(','))
fd=os.open(IMG,os.O_RDONLY)
h=os.pread(fd,104,0); assert h[:4]==b'QFI\xfb'
bf,bs,cb,size,crypt,l1n=struct.unpack_from('>QIIQII',h,8); l1o=struct.unpack_from('>Q',h,40)[0]
assert not bf and not crypt
CS=1<<cb; L2=CS//8; M=0x00fffffffffffe00
l1=struct.unpack(f'>{l1n}Q',os.pread(fd,8*l1n,l1o)); l2c={}
def rd(o,n):
    out=bytearray()
    while n:
        c=o>>cb; i=o&(CS-1); k=min(n,CS-i); a=l1[c//L2]&M; b=0
        if a:
            if a not in l2c: l2c[a]=struct.unpack(f'>{L2}Q',os.pread(fd,CS,a))
            e=l2c[a][c%L2]
            if e>>62&1:
                import zlib
                x=62-(cb-8); co=e&((1<<x)-1); ns=(e>>x&((1<<(cb-8))-1))+1
                raw=os.pread(fd,ns*512-(co&511),co); out+=zlib.decompressobj(-12).decompress(raw,CS)[i:i+k]; o+=k;n-=k; continue
            b=0 if e&1 else e&M
        out+=os.pread(fd,k,b+i) if b else bytes(k)
        o+=k; n-=k
    return bytes(out)
mbr=rd(0,512); parts=[struct.unpack_from('<I',mbr,446+16*i+8)[0]*512 for i in range(4)]
psz=[struct.unpack_from('<I',mbr,446+16*i+12)[0]*512 for i in range(4)]
P=parts[psz.index(max(psz))]; b=rd(P,512); assert b[3:7]==b'NTFS'
bps=struct.unpack_from('<H',b,11)[0]; spc=b[13]; CL=bps*(spc if spc<128 else 1<<(256-spc)); mft=struct.unpack_from('<Q',b,48)[0]
r=struct.unpack_from('<b',b,64)[0]; RS=1<<-r if r<0 else r*CL
def fix(x):
    x=bytearray(x); uo,un=struct.unpack_from('<HH',x,4)
    for i in range(1,un): x[i*512-2:i*512]=x[uo+2*i:uo+2*i+2]
    return bytes(x)
def runs(a):
    p=struct.unpack_from('<H',a,32)[0]; lcn=0; out=[]
    while a[p]:
        l,o=a[p]&15,a[p]>>4; n=int.from_bytes(a[p+1:p+1+l],'little')
        if o: lcn+=int.from_bytes(a[p+1+l:p+1+l+o],'little',signed=True); out.append((lcn,n))
        else: out.append((None,n))
        p+=1+l+o
    return out
def attrs(x):
    p=struct.unpack_from('<H',x,20)[0]
    while p+8<=len(x):
        t,n=struct.unpack_from('<II',x,p)
        if t==0xffffffff or not n: break
        yield t,x[p:p+n]; p+=n
def data(rs,n):
    o=bytearray()
    for l,c in rs:
        if len(o)>=n: break
        o+=bytes(c*CL) if l is None else rd(P+l*CL,c*CL)
    return bytes(o[:n])
r0=fix(rd(P+mft*CL,RS)); da=[a for t,a in attrs(r0) if t==0x80][0]
mr=runs(da); total=struct.unpack_from('<Q',da,48)[0]; print('MFT',total>>20,'MiB rec',RS,'cluster',CL)
files={}; dirs={}; idx=0; rec=[]
for l,c in mr:
    for s in range(0,c*CL,1<<20):
        k=min(1<<20,c*CL-s); blk=rd(P+l*CL+s,k)
        for j in range(0,k,RS):
            x=blk[j:j+RS]
            if x[:4]==b'FILE' and struct.unpack_from('<H',x,22)[0]&1:
                try: x=fix(x)
                except Exception: idx+=1; continue
                for t,a in attrs(x):
                    if t==0x30:
                        q=struct.unpack_from('<H',a,20)[0]; par=struct.unpack_from('<Q',a,q)[0]&0xffffffffffff
                        nm=a[q+66:q+66+2*a[q+64]].decode('utf-16le','replace').lower()
                        if struct.unpack_from('<H',x,22)[0]&2: dirs[idx]=(nm,par)
                        elif nm in WANT: rec.append((idx,nm,par,x))
            idx+=1
def path(d,n=0):
    if d==5 or n>12 or d not in dirs: return ''
    return path(dirs[d][1],n+1)+'/'+dirs[d][0]
byidx={}
os.makedirs(OUT,exist_ok=True); got=set()
for i,nm,par,x in rec:
    if path(par)!='/windows/system32' or nm in got: continue
    ds=[a for t,a in attrs(x) if t==0x80 and a[9]==0]
    if not ds: print(nm,'no inline $DATA (attribute list)'); continue
    a=ds[0]
    if a[8]==0: d=a[struct.unpack_from('<H',a,20)[0]:]
    else: d=data(runs(a),struct.unpack_from('<Q',a,48)[0])
    if d[:2]!=b'MZ': print(nm,'not MZ, len',len(d),[hex(t) for t,_ in attrs(x)]); continue
    open(f'{OUT}/{nm}','wb').write(d); got.add(nm)
print('extracted',len(got),'missing',sorted(WANT-got))
