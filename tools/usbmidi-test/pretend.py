#!/usr/bin/env python3
"""pretend.py - a USB MIDI keyboard that is not there, for QEMU's usb-redir.

    pretend.py [--port 4000] [--cables 1] [--interrupt] [--high]

    qemu-system-x86_64 ... -device nec-usb-xhci,id=x \\
        -chardev socket,id=m,host=127.0.0.1,port=4000,reconnect=1 \\
        -device usb-redir,bus=x.0,chardev=m,id=midi

It is a device with one MIDIStreaming interface: an endpoint IN, one OUT. What
it is to send comes on standard input, a line each; what it gets it prints.

    90 3c 40        a MIDI message, on cable 0
    1: 90 3c 40     on cable 1
    f0 7d 01 f7     a system exclusive message, any length
    raw 00000000    USB MIDI packets as they are, in one transfer
    burst 500       so many notes at once
    stall           the next transfer IN fails, as from a broken device
    unplug, plug    pulled out, put in again
    quit
"""
import argparse
import os
import select
import socket
import struct
import sys

a = argparse.ArgumentParser()
a.add_argument('--port', type=int, default=4000)
a.add_argument('--cables', type=int, default=1)
a.add_argument('--interrupt', action='store_true', help='interrupt endpoints, not bulk ones')
a.add_argument('--high', action='store_true', help='high speed: packets of 512 bytes')
o = a.parse_args()

MPS = 512 if o.high else 64
KIND = 3 if o.interrupt else 2
CAPS = 1 << 1 | 1 << 4 | 1 << 5 | 1 << 6    # device version, packet sizes, 64-bit ids, 32-bit lengths


def descriptor(kind, *body):
    return bytes([len(body) + 2, kind, *body])


def configuration():
    jacks = b''
    n = o.cables
    for c in range(n):                  # embedded and external jacks, both ways
        jacks += descriptor(0x24, 2, 1, 1 + 4 * c, 0) + descriptor(0x24, 2, 2, 2 + 4 * c, 0)
        jacks += descriptor(0x24, 3, 1, 3 + 4 * c, 1, 2 + 4 * c, 1, 0)
        jacks += descriptor(0x24, 3, 2, 4 + 4 * c, 1, 1 + 4 * c, 1, 0)
    ends = b''
    for ep, first in ((0x01, 1), (0x81, 3)):
        ends += descriptor(5, ep, KIND, MPS & 255, MPS >> 8, 1 if o.interrupt else 0, 0, 0)
        ends += descriptor(0x25, 1, n, *[first + 4 * c for c in range(n)])
    streaming = descriptor(0x24, 1, 0, 1, (len(jacks) + 7) & 255, (len(jacks) + 7) >> 8) + jacks
    body = (descriptor(4, 0, 0, 0, 1, 1, 0, 0) + descriptor(0x24, 1, 0, 1, 9, 0, 1, 1) +
            descriptor(4, 1, 0, 2, 1, 3, 0, 0) + streaming + ends)
    return descriptor(2, (len(body) + 9) & 255, (len(body) + 9) >> 8, 2, 1, 0, 0x80, 50) + body


DEVICE = descriptor(1, 0, 2, 0, 0, 0, 64, 0x09, 0x12, 0x01, 0, 0, 1, 1, 2, 0, 1)
STRINGS = ['', 'Pretend', 'Keys 25']


def packets(cable, m):
    """One MIDI message as USB MIDI packets."""
    out, c = b'', cable << 4
    if m[0] == 0xF0:
        while len(m) > 3:
            out, m = out + bytes([c | 4]) + m[:3], m[3:]
        return out + bytes([c | 4 + len(m)]) + m.ljust(3, b'\0')
    if m[0] < 0xF0:
        return bytes([c | m[0] >> 4]) + m.ljust(3, b'\0')
    return bytes([c | {1: 15 if m[0] >= 0xF8 else 5, 2: 2, 3: 3}[len(m)]]) + m.ljust(3, b'\0')


def text(p):
    return ' '.join('%02x' % b for b in p)


class Device:
    def __init__(self, s):
        self.s, self.waiting, self.queue, self.stall, self.plugged = s, [], [], False, False
        self.receiving = False
        self.got = b''
        self.out = b''

    def send(self, kind, body, ident=0):
        self.s.sendall(struct.pack('<IIQ', kind, len(body), ident) + body)

    def plug(self):
        types, inter, iface, mps = [255] * 32, [0] * 32, [0] * 32, [0] * 32
        types[0] = types[16] = 0
        mps[0] = mps[16] = 64
        for i in (1, 17):
            types[i], iface[i], mps[i], inter[i] = KIND, 1, MPS, 1 if o.interrupt else 0
        self.send(4, struct.pack('<I', 2) + bytes([0, 1]).ljust(32, b'\0') + bytes([1, 1]).ljust(32, b'\0') +
                  bytes([1, 3]).ljust(32, b'\0') + bytes(32))
        self.send(5, bytes(types) + bytes(inter) + bytes(iface) + struct.pack('<32H', *mps))
        self.send(1, struct.pack('<BBBBHHH', 2 if o.high else 1, 0, 0, 0, 0x1209, 1, 0x100))
        self.plugged = True

    def unplug(self):
        self.send(2, b'')
        self.plugged, self.waiting, self.receiving = False, [], False

    def control(self, ident, body):
        ep, request, rtype, _, value, index, length = struct.unpack('<BBBBHHH', body[:10])
        data, status = b'', 0
        if rtype == 0x80 and request == 6:
            kind, n = value >> 8, value & 255
            if kind == 1:
                data = DEVICE
            elif kind == 2:
                data = configuration()
            elif kind == 3 and n < len(STRINGS):
                data = descriptor(3, 9, 4) if n == 0 else descriptor(3, *STRINGS[n].encode('utf-16-le'))
            else:
                status = 4              # it stalls
        elif rtype & 0x80:
            status = 4
        data = data[:length]
        self.send(100, struct.pack('<BBBBHHH', ep, request, rtype, status, value, index, len(data)) + data, ident)

    def feed(self):
        """Give the transfers that wait what there is."""
        while o.interrupt and self.receiving and (self.queue or self.stall):
            data, status = (b'', 4) if self.stall else (self.queue.pop(0), 0)
            self.stall = False
            self.send(103, struct.pack('<BBH', 0x81, status, len(data)) + data)
        while self.waiting and (self.queue or self.stall):
            ident, ep, stream, room = self.waiting.pop(0)
            data, status = (b'', 4) if self.stall else (self.queue.pop(0), 0)
            self.stall = False
            self.send(101, struct.pack('<BBHIH', ep, status, len(data), stream, 0) + data, ident)

    def tell(self, data):
        for i in range(0, len(data) - 3, 4):
            print('got', text(data[i:i + 4]), flush=True)

    def packet(self, kind, ident, body):
        if kind == 0:
            self.plug()
        elif kind == 6:
            self.send(8, bytes([0, body[0]]), ident)
        elif kind == 7:
            self.send(8, bytes([0, 1]), ident)
        elif kind in (9, 10):
            self.send(11, bytes([0, body[0], body[1] if kind == 9 else 0]), ident)
        elif kind in (15, 16):
            self.receiving = kind == 15
            self.send(17, bytes([0, body[0]]), ident)
        elif kind == 21:
            for w in [w for w in self.waiting if w[0] == ident]:
                self.waiting.remove(w)
                self.send(101, struct.pack('<BBHIH', w[1], 1, 0, w[2], 0), ident)
        elif kind == 100:
            self.control(ident, body)
        elif kind == 101:
            ep, _, length, stream = struct.unpack('<BBHI', body[:8])
            if ep & 0x80:
                self.waiting.append((ident, ep, stream, length))
            else:
                self.tell(body[10:])
                self.send(101, struct.pack('<BBHIH', ep, 0, length, stream, 0), ident)
        elif kind == 103:
            ep, _, length = struct.unpack('<BBH', body[:4])
            self.tell(body[4:])
            self.send(103, struct.pack('<BBH', ep, 0, length), ident)
        self.feed()

    def read(self):
        data = self.s.recv(65536)
        if not data:
            return False
        self.got += data
        while True:
            # (Its hello has the short header: ids of 64 bits only after it.)
            n = 12 if not self.plugged and not self.out else 16
            if len(self.got) < n:
                return True
            kind, length = struct.unpack('<II', self.got[:8])
            if len(self.got) < n + length:
                return True
            ident = int.from_bytes(self.got[8:n], 'little')
            body, self.got = self.got[n:n + length], self.got[n + length:]
            self.out = b'x'
            self.packet(kind, ident, body)

    def line(self, line):
        w = line.split()
        if not w:
            return
        if w[0] == 'unplug':
            self.unplug()
        elif w[0] == 'plug':
            self.plug()
        elif w[0] == 'stall':
            self.stall = True
        elif w[0] == 'raw':
            self.queue.append(bytes.fromhex(''.join(w[1:])))
        elif w[0] == 'burst':
            p = b''.join(packets(0, bytes([0x90, i & 127, 1 + (i >> 7)])) for i in range(int(w[1])))
            self.queue += [p[i:i + MPS] for i in range(0, len(p), MPS)]
        else:
            cable = int(w.pop(0)[:-1]) if w[0].endswith(':') else 0
            p = packets(cable, bytes(int(x, 16) for x in w))
            self.queue += [p[i:i + MPS] for i in range(0, len(p), MPS)]
        self.feed()


server = socket.socket()
server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
server.bind(('127.0.0.1', o.port))
server.listen(1)
typed = b''
print('waiting for QEMU on port', o.port, flush=True)
while True:
    s, _ = server.accept()
    print('QEMU is here', flush=True)
    d = Device(s)
    s.sendall(struct.pack('<III', 0, 68, 0) + b'pretend.py'.ljust(64, b'\0') + struct.pack('<I', CAPS))
    while True:
        ready = select.select([s, sys.stdin], [], [])[0]
        if s in ready and not d.read():
            break
        if sys.stdin in ready:
            more = os.read(0, 65536)        # (not readline(): select() does not see what that keeps)
            typed += more
            *lines, typed = typed.split(b'\n')
            for line in lines:
                if line.strip() == b'quit':
                    sys.exit()
                d.line(line.decode())
            if not more:
                sys.exit()
    print('QEMU has gone', flush=True)
