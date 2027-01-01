#!/usr/bin/env python3
"""server.py - an IMAP and an SMTP server that misbehave, for mail-check
(`make mail-check`): server.py PROGRAM ARGS. The user's name says how, and
is a mailbox of its own. A line "CTL ..." instead of a command asks about
a mailbox or changes it."""
import re, socketserver, subprocess, sys, tempfile, threading, time

lock = threading.RLock()
boxes = {}
class Box:
    def __init__(self):
        self.validity, self.next, self.count = 7, 1, {}
        self.folders = {'INBOX': {}, 'Trash': {}}
        for i in range(6): self.add()
    def add(self, folder='INBOX', text=None):
        self.folders[folder][self.next] = [set(), text or 'From: Ann <ann@x.org>\r\nSubject: %d\r\nMessage-ID: <%d@x>\r\n\r\nText %d\r\n' % (self.next, self.next, self.next)]
        self.next += 1
def box(name):
    with lock: return boxes.setdefault(name, Box())

def words(s): return [a.replace('\\"', '"') if a or not b else b for a, b in re.findall(r'"((?:[^"\\]|\\.)*)"|([^" ]+)', s)]

class Imap(socketserver.StreamRequestHandler):
    def say(self, s): self.wfile.write((s + '\r\n').encode())
    def handle(self):
        try: self.talk()
        except (OSError, ValueError): pass
    def control(self, a):
        b = box(a[1])
        with lock:
            if a[0] == 'uids': self.say(','.join(str(u) + ('s' if '\\Seen' in m[0] else '') for u, m in sorted(b.folders[a[2]].items())))
            elif a[0] == 'count': self.say(str(b.count.get(a[2], 0)))
            elif a[0] == 'renumber': b.validity += 1; b.folders['INBOX'] = {u - 1: m for u, m in b.folders['INBOX'].items() if u > 1}; self.say('ok')
            elif a[0] == 'add': b.add(); self.say('ok')
    def talk(self):
        self.say('* OK hello')
        b, mode, sel, seen = None, '', None, 0
        while True:
            l = self.rfile.readline().decode().rstrip('\r\n')
            if not l: return
            tag, cmd, rest = (l.split(' ', 2) + ['', ''])[:3]
            if tag == 'CTL': self.control([cmd] + rest.split()); continue
            C = cmd.upper()
            if C == 'UID': cmd, rest = (rest.split(' ', 1) + [''])[:2]; C = 'UID ' + cmd.upper()
            if b:
                with lock: b.count[C] = b.count.get(C, 0) + 1
            if C == 'CAPABILITY': self.say('* CAPABILITY IMAP4rev1 UIDPLUS MOVE' + ('' if mode == 'noidle' else ' IDLE'))
            elif C == 'LOGIN':
                mode = words(rest)[0]; b = box(mode)
                with lock: b.count[C] = b.count.get(C, 0) + 1
                if mode == 'refused': self.say(tag + ' NO [AUTHENTICATIONFAILED] Wrong password'); return
            elif C == 'LOGOUT': return
            elif C == 'LIST':
                self.say('* LIST () "/" INBOX'); self.say('* LIST (\\Trash) "/" Trash')
            elif C == 'SELECT':
                name = words(rest)[0]
                if mode == 'noselect' and name == 'INBOX': self.say(tag + ' NO Not today'); continue
                with lock:
                    if mode == 'between' and b.count[C] == 2: b.add()
                    sel, seen = b.folders[name], len(b.folders[name])
                    self.say('* %d EXISTS' % seen); self.say('* OK [UIDVALIDITY %d] x' % b.validity); self.say('* OK [UIDNEXT %d] x' % b.next)
            elif C in ('UID FETCH', 'FETCH'):
                what = rest.split(' ', 1)[1]; a, _, z = rest.split(' ')[0].partition(':')
                with lock: l = [(i + 1, u, m) for i, (u, m) in enumerate(sorted(sel.items()))]
                if mode == 'slow' and 'BODY.PEEK[]' in what: time.sleep(1)
                if mode == 'big' and 'BODY.PEEK[]' in what:
                    self.wfile.write(b'* 1 FETCH (UID 1 BODY[] {73400320}\r\n')
                    for i in range(70): self.wfile.write(b'x' * 1048576)
                    self.wfile.write(b')\r\n'); self.say(tag + ' OK'); continue
                for i, u, m in l:
                    if not int(a) <= u <= (1 << 32 if z == '*' else int(z or a)): continue
                    s = 'UID %d FLAGS (%s) RFC822.SIZE %d' % (u, ' '.join(m[0]), len(m[1]))
                    if 'BODY' in what: s += ' BODY[%s {%d}\r\n%s' % (']' if 'PEEK[]' in what else 'HEADER.FIELDS (X)]', len(m[1]), m[1])
                    self.say('* %d FETCH (%s)' % (i, s))
            elif C in ('UID STORE', 'UID MOVE', 'UID EXPUNGE'):
                if mode == 'nochange': self.say(tag + ' NO Read only'); continue
                if mode == 'slow': time.sleep(0.2)
                uids = {u for p in rest.split(' ')[0].split(',') for u in range(int(p.split(':')[0]), int(p.split(':')[-1]) + 1)}
                with lock:
                    for u in sorted(uids & set(sel)):
                        if C == 'UID STORE':
                            f = set(re.search(r'\((.*)\)', rest).group(1).split())
                            sel[u][0] = sel[u][0] | f if '+FLAGS' in rest else sel[u][0] - f
                        elif C == 'UID EXPUNGE': sel.pop(u)
                        else: b.folders[words(rest)[1]][b.next] = sel.pop(u); b.next += 1
            elif C == 'IDLE':
                self.say('+ go')
                if mode == 'bye': self.say('* BYE Closed for maintenance'); return
                self.connection.settimeout(0.1)
                while True:
                    try: d = self.connection.recv(100)
                    except TimeoutError: d = None
                    except OSError: d = None
                    if d is not None: break
                    if mode == 'chatty': self.say('* OK still here')
                    if len(sel) != seen: seen = len(sel); self.say('* %d EXISTS' % seen)
                self.connection.settimeout(None)
                if not d: return
            self.say(tag + ' OK done')

class Smtp(socketserver.StreamRequestHandler):
    def say(self, s): self.wfile.write((s + '\r\n').encode())
    def handle(self):
        self.say('220 hello')
        who = ''
        try:
            while True:
                l = self.rfile.readline().decode().strip(); c = l.upper()
                if not l: return
                if c.startswith('EHLO'): self.say('250-x'); self.say('250 SIZE 10000000')
                elif c.startswith('MAIL'):
                    who = l
                    if 'endless' in who:
                        while True: self.wfile.write(b'250-on and on and on\r\n' * 100)
                    self.say('250 ok')
                elif c == 'DATA':
                    self.say('354 go')
                    while self.rfile.readline() != b'.\r\n': pass
                    if 'breaks' in who: return
                    if 'slow' in who: time.sleep(70)
                    self.say('250 taken')
                elif c == 'QUIT': return
                else: self.say('250 ok')
        except OSError: pass

class Threads(socketserver.ThreadingTCPServer): daemon_threads = True; allow_reuse_address = True; block_on_close = False
servers = [Threads(('127.0.0.1', 0), h) for h in (Imap, Smtp)]
for s in servers: threading.Thread(target=s.serve_forever, daemon=True).start()
with tempfile.TemporaryDirectory() as d:
    sys.exit(subprocess.run([sys.argv[1], str(servers[0].server_address[1]), str(servers[1].server_address[1]), d] + sys.argv[2:], timeout=110).returncode)
