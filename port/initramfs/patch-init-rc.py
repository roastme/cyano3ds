import sys
p = sys.argv[1]
lines = open(p).read().splitlines(keepends=True)
out, svc, dropped = [], None, []
for ln in lines:
    if ln.startswith("service "):
        svc = ln.split()[1]
    if svc == "servicemanager" and ln.strip() == "critical":
        continue
    if svc == "servicemanager" and ln.strip() == "user system":
        dropped.append("servicemanager->root")
        continue
    if svc == "media" and ln.strip() == "user media":
        dropped.append("media->root")
        continue
    out.append(ln)
open(p, "w").write("".join(out))
print("    init.rc: servicemanager no longer 'critical' (no reboot loop)")
for d in dropped:
    print("    init.rc: %s (bring-up)" % d)
