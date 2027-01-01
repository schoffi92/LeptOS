#!/usr/bin/env python3
"""server.py PROGRAM - runs PROGRAM with the address of a small CalDAV server
that misbehaves on purpose. The first part of a path says how:

  /plain/  as it should be, but without sync-collection
  /lost/   the first PUT is done, and its answer lost
  /full/   gives whole addresses for its items
  /err/    500 for every event with "Bad" in it

POST PATH puts an item there without any condition; GET /log/NAME tells what
was asked of /NAME/, and forgets it."""
import hashlib, re, subprocess, sys, tempfile, threading, urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from xml.sax.saxutils import escape

items, log, lost = {}, {}, set()

def etag(text): return '"' + hashlib.md5(text.encode()).hexdigest()[:12] + '"'

class Server(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *a): pass
    def mode(self): return self.path.split('/')[1]
    def note(self, what): log.setdefault(self.mode(), []).append(what)
    def body(self): return self.rfile.read(int(self.headers.get('Content-Length') or 0)).decode()
    def answer(self, code, text='', **headers):
        b = text.encode()
        self.send_response(code)
        for k, v in headers.items(): self.send_header(k, v)
        self.send_header('Content-Length', str(len(b)))
        self.end_headers()
        self.wfile.write(b)
    def one(self, path, props):
        whole = 'http://%s' % self.headers['Host'] if self.mode() == 'full' else ''
        return '<d:response><d:href>%s%s</d:href><d:propstat><d:prop>%s</d:prop><d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>' % (whole, path, props)
    def many(self, inner):
        self.answer(207, '<?xml version="1.0"?><d:multistatus xmlns:d="DAV:" xmlns:c="urn:ietf:params:xml:ns:caldav">%s</d:multistatus>' % inner)
    def do_PROPFIND(self):
        self.body()
        self.note('LIST')
        r = self.one(self.path, '<d:resourcetype><d:collection/></d:resourcetype>')
        self.many(r + ''.join(self.one(p, '<d:getetag>%s</d:getetag>' % escape(etag(t))) for p, t in items.items() if p.startswith(self.path)))
    def do_REPORT(self):
        b = self.body()
        if 'sync-collection' in b: return self.answer(400)
        asked = [urllib.parse.urlparse(h).path for h in re.findall('<d:href>(.*?)</d:href>', b)]
        self.note('FETCH %d' % len(asked))
        self.many(''.join(self.one(p, '<d:getetag>%s</d:getetag><c:calendar-data>%s</c:calendar-data>' % (escape(etag(items[p])), escape(items[p]))) for p in asked if p in items))
    def do_GET(self):
        if self.path.startswith('/log/'): return self.answer(200, ','.join(log.pop(self.path[5:], [])))
        if self.path not in items: return self.answer(404)
        self.answer(200, items[self.path], ETag=etag(items[self.path]))
    def do_PUT(self):
        b, match = self.body(), self.headers.get('If-Match')
        self.note('PUT')
        if self.mode() == 'err' and 'Bad' in b: return self.answer(500)
        if self.headers.get('If-None-Match') and self.path in items: return self.answer(412)
        if match and (self.path not in items or etag(items[self.path]) != match): return self.answer(412)
        items[self.path] = b
        if self.mode() == 'lost' and self.path not in lost:
            lost.add(self.path)
            self.close_connection = True
            return
        self.answer(201, ETag=etag(b))
    def do_DELETE(self):
        self.note('DELETE')
        self.answer(204 if items.pop(self.path, None) else 404)
    def do_POST(self):
        items[self.path] = self.body()
        self.answer(200)

s = ThreadingHTTPServer(('127.0.0.1', 0), Server)
threading.Thread(target=s.serve_forever, daemon=True).start()
with tempfile.TemporaryDirectory() as d:
    sys.exit(subprocess.run([sys.argv[1], 'http://127.0.0.1:%d' % s.server_port, d], timeout=100).returncode)
