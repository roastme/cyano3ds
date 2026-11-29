import collections, subprocess, sys, os
w_h = {}
def hdr(path):
    b = open(path,'rb').read(52)
    w = int.from_bytes(b[8:12],'little'); h = int.from_bytes(b[4:8],'little')
    fmt = int.from_bytes(b[16:20],'little') & 0xFF
    return w,h,fmt
ok=bad=skip=0
for f in sorted(os.listdir("../pvr")):
    if not f.endswith(".pvr"): continue
    p = "../pvr/"+f
    w,h,fmt = hdr(p)
    if fmt not in (0x18,0x19): skip+=1; continue
    if not subprocess.run(["./pvrdec",p,"/tmp/m.ppm","/tmp/m.raw"],capture_output=True).returncode==0: print("dec fail",f); bad+=1; continue
    if not subprocess.run(["./refdec",p,"/tmp/r.raw"],capture_output=True).returncode==0: print("ref fail",f); bad+=1; continue
    mine=open("/tmp/m.raw","rb").read(); ref=open("/tmp/r.raw","rb").read()
    n=0; mx=0
    for y in range(h):
        ro=(h-1-y)*w*4
        for x in range(w):
            a=mine[ro+x*4:ro+x*4+4]; b=ref[y*w*4+x*4:y*w*4+x*4+4]
            d=max(abs(a[i]-b[i]) for i in range(4))
            if d: n+=1
            mx=max(mx,d)
    print(f"{f:34s} {w}x{h} fmt={fmt:02x} diffpx={n} max={mx} {'OK' if n==0 else 'FAIL'}")
    ok += (n==0); bad += (n!=0)
print(f"exact={ok} fail={bad} skipped(non-pvrtc)={skip}")
