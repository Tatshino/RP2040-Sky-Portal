"""Pretends to be the game.  pip install hidapi   then   python test_portal.py"""
import hid

portal = hid.device()
portal.open(0x1430, 0x0150)

def send(*cmd):
    portal.write(bytes([0, *cmd]) + bytes(32 - len(cmd)))

send(ord("R"))
send(ord("A"), 1)
print("Connected. Press BOOT to change figure, Ctrl+C to quit.")
last = None
try:
    while True:
        r = portal.read(32, 1000)
        if not r:
            continue
        if r[0] == ord("S") and r[1] != last:
            last = r[1]
            for i in range(2):
                if last >> (2 * i) & 3 == 1:
                    send(ord("Q"), 0x10 + i, 1)
            if last == 0:
                print("Portal is empty")
        elif r[0] == ord("Q") and r[1] in (0x10, 0x11):
            print("Figure on portal, ID", r[3] | r[4] << 8)
except KeyboardInterrupt:
    portal.close()
