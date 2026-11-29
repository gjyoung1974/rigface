"""The real front panel on a real HPSDR radio (Radioberry), through its rigctld port.

IT TRANSMITS (PTT for a second or two in DIGI, USB and CW on 14.060 MHz, at the
default 25 % drive): dummy load first.

    python3 tests/hw_hpsdr.py [radio address] [program] [rigctld port]

The address defaults to 127.0.0.1 (the radioberry daemon on this machine) and
program to build/rigface. This is tests/hw_gui.py for an HPSDR Protocol 1
radio instead of a QMX. The panel runs with its settings in a temporary
directory, so your own are not touched. The radio is left on 14.060 MHz USB.

That the radio streams is taken from the S-meter: the discovery reply's status
byte is no use for it (radioberry-juice, firmware 73, says idle throughout).
PTT is checked as far as the panel; watch a wattmeter for the RF itself.
"""
import os, signal, socket, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
host = sys.argv[1] if len(sys.argv) > 1 else '127.0.0.1'
exe = sys.argv[2] if len(sys.argv) > 2 else os.path.join(ROOT, 'build', 'rigface')
port = int(sys.argv[3]) if len(sys.argv) > 3 else 4599

fails = 0
def check(name, ok, detail=''):
    global fails
    fails += not ok
    print('ok  ' if ok else 'FAIL', name, ('  [%s]' % (detail,)) if detail != '' else '', flush=True)

def discover():
    """Protocol 1 discovery: (status, firmware, board), or None if nothing answers."""
    u = socket.socket(socket.AF_INET, socket.SOCK_DGRAM); u.settimeout(2)
    try:
        u.sendto(bytes([0xef, 0xfe, 2]) + bytes(60), (host, 1024))
        d, _ = u.recvfrom(2048)
        return (d[2], d[9], d[10]) if len(d) >= 11 and d[:2] == b'\xef\xfe' else None
    except OSError:
        return None
    finally:
        u.close()

d = discover()
check('radio answers discovery', d is not None, 'status/firmware/board %s' % (d,))
if d is None:
    sys.exit(1)

env = dict(os.environ, XDG_CONFIG_HOME=tempfile.mkdtemp(prefix='rigface-hw-'))
app = subprocess.Popen([exe, '--radio', host, '--rigctld-port', str(port)], env=env)
s = None
for _ in range(100):
    try:
        s = socket.create_connection(('127.0.0.1', port), timeout=1); break
    except OSError:
        time.sleep(0.2)
check('front panel started, rigctld port open', s is not None and app.poll() is None)
if not s:
    app.kill(); sys.exit(1)
s.settimeout(3)
def cmd(line):
    s.sendall((line + '\n').encode())
    time.sleep(0.25)
    try:
        return s.recv(65536).decode().strip()
    except socket.timeout:
        return '<timeout>'
def until(line, want, secs=8):
    end = time.time() + secs; r = ''
    while time.time() < end:
        r = cmd(line)
        if want(r): return r
        time.sleep(0.3)
    return r
def isnum(r):
    return r.lstrip('-').isdigit()
try:
    check('set frequency 14.060', cmd('F 14060000') == 'RPRT 0')
    r = until('f', lambda r: r == '14060000'); check('read frequency', r == '14060000', r)
    # the S-meter only reads once the radio streams: this waits for the connection
    r = until('l STRENGTH', lambda r: isnum(r) and -80 < int(r) < 40, 15)
    check('S-meter reads (radio streaming)', isnum(r) and -80 < int(r) < 40, r + ' dB re S9')
    for m in ('CW', 'LSB', 'PKTUSB', 'AM', 'FM', 'USB'):
        a = cmd('M %s 0' % m); time.sleep(0.5); r = cmd('m').split('\n')
        check('mode ' + m, a == 'RPRT 0' and r[0] == m, '%s -> %s' % (a, r))
    for f in (1840000, 3573000, 7074000, 21074000, 28074000, 14060000):
        cmd('F %d' % f); r = until('f', lambda r: r == str(f)); time.sleep(0.5); l = cmd('l STRENGTH')
        check('tune %d' % f, r == str(f) and isnum(l), 'f=%s S=%s' % (r, l))
    a = cmd('S 1 VFOB'); b = cmd('I 14065000'); time.sleep(0.8)
    check('split on, TX 14.065', a == 'RPRT 0' and b == 'RPRT 0' and cmd('i') == '14065000' and cmd('s').split('\n')[0] == '1',
          '%s %s i=%s s=%s' % (a, b, cmd('i'), cmd('s').replace('\n', ' ')))
    a = cmd('S 0 VFOA'); time.sleep(0.8)
    check('split off', a == 'RPRT 0' and cmd('s').split('\n')[0] == '0', cmd('s').replace('\n', ' '))
    rx = cmd('l STRENGTH')
    # transmit: DIGI (no audio is fed), USB from the microphone, CW (a carrier)
    for m in ('PKTUSB', 'USB', 'CW'):
        cmd('M %s 0' % m); time.sleep(0.8)
        a = cmd('T 1'); time.sleep(1.5); t = cmd('t'); alive = app.poll() is None
        b = cmd('T 0'); time.sleep(1.0); t0 = cmd('t')
        check('PTT on and off in ' + m, alive and a == 'RPRT 0' and t == '1' and b == 'RPRT 0' and t0 == '0',
              'T1 %s t=%s T0 %s t=%s' % (a, t, b, t0))
    cmd('M USB 0'); time.sleep(0.5)
    r = cmd('f'); check('still on 14.060 after transmit', r == '14060000', r)
    time.sleep(1.0)
    r = cmd('l STRENGTH'); check('receiving again (S-meter)', isnum(r) and -80 < int(r) < 40, '%s, before transmit %s' % (r, rx))
    check('front panel still running', app.poll() is None)
finally:
    s.close()
    app.send_signal(signal.SIGTERM)
    try:
        rc = app.wait(10)
    except subprocess.TimeoutExpired:
        app.kill(); rc = 'killed'
    check('closed cleanly on SIGTERM', rc == 0, rc)
time.sleep(1.0)
d = discover()
check('radio still answers discovery', d is not None, d)
print('HPSDR HARDWARE TEST FAILED (%d)' % fails if fails else 'hpsdr hardware test passed')
sys.exit(1 if fails else 0)
