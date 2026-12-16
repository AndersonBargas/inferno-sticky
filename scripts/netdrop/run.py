import os, sys, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from drive import Guest, ROOT
from proxy import Proxy
pb = Proxy(5700, 5641)   # big transfer, -A
pk = Proxy(5701, 5642)   # authenticated + encrypted
g = Guest(os.path.join(ROOT, "out", "flash-inferno-rootfs.bin"), [(5641, 564), (5642, 565), (5643, 566)], os.environ.get("LOG", "/tmp/netdrop.log"))
try:
    g.wait(r"\n; ", 60); time.sleep(8)
    g.cmd("echo bind ether /net/ether0 > /net/ipifc/clone")
    g.cmd("ip/dhcp /net/ipifc/0", tmo=60)
    g.cmd("mkdir /tmp/r /tmp/s /tmp/keydb /tmp/usr /tmp/usr/inferno /tmp/usr/inferno/keyring")
    g.cmd("bind -c /tmp/keydb /keydb; bind -c /tmp/usr /usr")
    print(g.cmd("auth/createsignerkey -b 512 sticky", tmo=300))
    print(g.cmd("ls -l /keydb /usr/inferno/keyring")); print(g.cmd("auth/mkauthinfo -k 'key=/keydb/signerkey' inferno > /usr/inferno/keyring/default", tmo=300))
    g.send("styxlisten -R -A tcp!*!564 export / &"); time.sleep(2)
    g.send("styxlisten -R -v -k default tcp!*!565 export / &"); time.sleep(2)
    # --- big transfer, cut in the middle
    print(g.cmd("mount -R -A -v tcp!10.0.2.2!5700 /tmp/r", tmo=90))
    print("local", g.cmd("wc -c /dis/lib/*.dis", tmo=120).splitlines()[-1])
    g.note("big read start")
    g.send("wc -c /tmp/r/dis/lib/*.dis; echo fimC"); time.sleep(6)
    g.note("DOWN 12s mid-transfer"); pb.set("down"); time.sleep(12); g.note("UP"); pb.set("up")
    m = g.wait(r"\nfimC", 600); g.note("C completo")
    print(g.buf[g.buf.rfind("wc -c /tmp/r/dis/lib"):g.pos][-300:])
    # --- authenticated and encrypted
    for alg in ["aes_256_gcm", "rc4_256"]:
        g.note("mount -C " + alg)
        print(g.cmd("mount -R -v -C %s -k default tcp!10.0.2.2!5701 /tmp/s" % alg, tmo=300))
        print(g.cmd("wc -c /tmp/s/dis/sh.dis", tmo=300))
        g.note("BLACKHOLE 20s with " + alg); pk.set("black")
        g.send("wc -c /tmp/s/dis/acme.dis; echo fimD"); time.sleep(20); pk.set("up"); g.note("UP")
        g.wait(r"\nfimD", 300); g.note("D completo " + alg)
        print(g.buf[g.buf.rfind("wc -c /tmp/s/dis/acme"):g.pos][-300:])
        print(g.cmd("unmount /tmp/s", tmo=60))
    # --- -P -R: the server loses the session (restart), styxpersist redials
    g.send("styxlisten -R -v -k default tcp!*!566 export / &"); time.sleep(2)
    print(g.cmd("mount -P -R -v -C aes_256_gcm -k default tcp!10.0.2.2!5701 /tmp/s", tmo=300))
    print(g.cmd("cat /tmp/s/lib/ndb/local | wc -l", tmo=120))
    g.note("SERVER SWITCH (session lost)"); pk.set("down"); pk.dport = 5643; time.sleep(3); pk.set("up")
    print(g.cmd("cat /tmp/s/lib/ndb/local | wc -l", tmo=300))
    print(g.cmd("ls /prog | wc -l"))
finally:
    time.sleep(2); g.kill()
