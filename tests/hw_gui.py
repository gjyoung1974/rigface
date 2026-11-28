"""The real front panel on a real QMX, driven through its rigctld port. macOS.

IT TRANSMITS (PTT on for a second or two, in DIGI and USB on 14.060 MHz):
put the radio on a dummy load first.

    python3 tests/hw_gui.py [program] [rigctld port] [screenshot prefix]

program defaults to build/rigface; build/Rigface.app/Contents/MacOS/rigface
tests the bundle. With a screenshot prefix, <prefix>-rx.png and <prefix>-tx.png
are taken with screencapture. The panel runs with its settings in a temporary
directory, so your own are not touched. The radio is left on 14.060 MHz USB.
"""
import fcntl, glob, os, select, signal, socket, subprocess, sys, tempfile, termios, time


# ---- raw CAT, for checking the radio once the panel has let go of it
def openp(path):
    fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    a = termios.tcgetattr(fd)
    a[0] = a[1] = a[3] = 0
    a[2] = (a[2] & ~(termios.CSIZE | termios.PARENB | termios.HUPCL)) | termios.CS8 | termios.CLOCAL | termios.CREAD
    termios.tcsetattr(fd, termios.TCSANOW, a)
    fcntl.ioctl(fd, termios.TIOCMBIC, (termios.TIOCM_DTR | termios.TIOCM_RTS).to_bytes(4, 'little'))
    return fd
def q(fd, cmd, wait=0.5):
    os.write(fd, cmd.encode())
    buf = b''; end = time.time() + wait
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], max(0, end - time.time()))
        if r:
            buf += os.read(fd, 4096)
            if buf.endswith(b';') and cmd.count(';') <= buf.count(b';'): break
    return buf.decode(errors='replace')


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
exe = sys.argv[1] if len(sys.argv) > 1 else os.path.join(ROOT, 'build', 'rigface')
port = int(sys.argv[2]) if len(sys.argv) > 2 else 4599
shot = sys.argv[3] if len(sys.argv) > 3 else ''
ttys = sorted(glob.glob('/dev/cu.usbmodem*'), key=lambda t: (len(t), t))
if not ttys:
    sys.exit('no /dev/cu.usbmodem* port: is the QMX plugged in?')
fails = 0
def check(name, ok, detail=''):
    global fails
    fails += not ok
    print('ok  ' if ok else 'FAIL', name, ('  [%s]' % detail) if detail != '' else '', flush=True)
env = dict(os.environ, XDG_CONFIG_HOME=tempfile.mkdtemp(prefix='rigface-hw-'))
app = subprocess.Popen([exe, '--radio', 'qmx:' + ttys[0], '--rigctld-port', str(port)], env=env)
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
try:
    check('set frequency 14.060', cmd('F 14060000') == 'RPRT 0')
    r = until('f', lambda r: r == '14060000'); check('read frequency', r == '14060000', r)
    # the S-meter only reads once the radio streams: this waits for the connection
    r = until('l STRENGTH', lambda r: r.lstrip('-').isdigit() and -80 < int(r) < 40, 15)
    check('S-meter reads (radio streaming)', r.lstrip('-').isdigit(), r + ' dB re S9')
    for m in ('CW', 'LSB', 'PKTUSB', 'AM', 'USB'):
        a = cmd('M %s 0' % m); time.sleep(0.5); r = cmd('m').split('\n')
        check('mode ' + m, a == 'RPRT 0' and r[0] == m, '%s -> %s' % (a, r))
    check('FM refused on a QMX', cmd('M FM 0').startswith('RPRT -'), cmd('m').split('\n')[0])
    for f in (21074000, 28074000, 14060000):
        cmd('F %d' % f); r = until('f', lambda r: r == str(f)); check('tune %d' % f, r == str(f), r)
    a = cmd('S 1 VFOB'); b = cmd('I 14065000'); time.sleep(0.8)
    check('split on, TX 14.065', a == 'RPRT 0' and b == 'RPRT 0' and cmd('i') == '14065000' and cmd('s').split('\n')[0] == '1',
          '%s %s i=%s s=%s' % (a, b, cmd('i'), cmd('s').replace('\n', ' ')))
    a = cmd('S 0 VFOA'); time.sleep(0.8)
    check('split off', a == 'RPRT 0' and cmd('s').split('\n')[0] == '0', cmd('s').replace('\n', ' '))
    if shot:
        subprocess.run(['screencapture', '-x', shot + '-rx.png'], stderr=subprocess.DEVNULL)
    # transmit: DIGI (no audio is fed, so no RF), then USB from the microphone
    for m in ('PKTUSB', 'USB'):
        cmd('M %s 0' % m); time.sleep(0.8)
        a = cmd('T 1'); time.sleep(1.5); t = cmd('t')
        if m == 'USB' and shot:
            subprocess.run(['screencapture', '-x', shot + '-tx.png'], stderr=subprocess.DEVNULL)
        b = cmd('T 0'); time.sleep(1.0); t0 = cmd('t')
        check('PTT on and off in ' + m, a == 'RPRT 0' and t == '1' and b == 'RPRT 0' and t0 == '0', 'T1 %s t=%s T0 %s t=%s' % (a, t, b, t0))
    r = cmd('f'); check('still on 14.060 after transmit', r == '14060000', r)
    r = cmd('l STRENGTH'); check('receiving again (S-meter)', r.lstrip('-').isdigit(), r)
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
fd = openp(ttys[0])
st = {c: q(fd, c + ';').strip(';')[2:] for c in ('TQ', 'Q9', 'FT', 'FA', 'MD')}
os.close(fd)
check('radio left in receive, I/Q mode off, simplex', st['TQ'] == '0' and st['Q9'] == '0' and st['FT'] == '0', st)
print('GUI HARDWARE TEST FAILED (%d)' % fails if fails else 'gui hardware test passed')
sys.exit(1 if fails else 0)
