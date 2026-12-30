"""Windows integration test against a loopback stub; no enterprise account needed."""
import ctypes, json, os, socket, subprocess, sys, threading, time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.request import Request, urlopen
from urllib.error import HTTPError

identity = dict(account_id='demo', source_instance='test_1')
rows = []
class Stub(BaseHTTPRequestHandler):
    def reply(self, result):
        self.send_response(200)
        self.send_header('Content-Type', 'application/json')
        self.end_headers()
        self.wfile.write(json.dumps(result).encode())

    def do_GET(self):
        assert self.headers['X-Ingest-Key'] == 'dummy-key'
        assert self.path == '/api/ingest/config'
        self.reply(dict(**identity, groups=['trial@chatroom'], version='v1', send_allowed=True))

    def do_POST(self):
        body = json.loads(self.rfile.read(int(self.headers['Content-Length'])))
        assert not self.headers.get('Authorization')
        if self.path == '/api/ingest/bind':
            assert body == {'code': 'trial'} and not self.headers.get('X-Ingest-Key')
            self.reply(dict(**identity, key='dummy-key'))
            return
        assert self.headers['X-Ingest-Key'] == 'dummy-key'
        assert all(body[k] == v for k,v in identity.items())
        if self.path == '/api/ingest/heartbeat':
            assert body['status']['send_enabled'] is False
            self.reply({'config_version': 'v1'})
            return
        assert self.path == '/api/ingest/messages'
        row = body['event']
        assert row['position'] == body['position'] == 42
        assert row['payload']['route']['conversation'] == 'trial@chatroom'
        assert row['payload']['message']['text'] == '测试' and row['author']['id'] == 'demo-user'
        rows.append(row)
        self.reply(dict(position=42, outcome='STORED' if len(rows)==1 else 'DUPLICATE'))

server = ThreadingHTTPServer(('127.0.0.1',0), Stub)
origin = 'http://127.0.0.1:%d' % server.server_port
target = 'WeComReception/' + origin
cred = ctypes.c_void_p()
if ctypes.windll.advapi32.CredReadW(target, 1, 0, ctypes.byref(cred)):
    raise RuntimeError('credential exists; refusing to overwrite')
threading.Thread(target=server.serve_forever,daemon=True).start()
with socket.socket() as s:
    s.bind(('127.0.0.1',0))
    port = s.getsockname()[1]

def call(msg=None, token='local'):
    req = Request('http://127.0.0.1:%d/api/v1/' % port + ('status' if msg is None else 'platform/messages'),
                  data=None if msg is None else json.dumps(msg).encode(), headers={'Authorization':'Bearer '+token,'Content-Type':'application/json'})
    try:
        with urlopen(req,timeout=3) as res: return res.status,json.load(res)
    except HTTPError as e: return e.code,json.load(e)

env = dict(os.environ,WECOM_PLATFORM_URL=origin,WECOM_BIND_CODE='trial',WECOM_GROUP_MAP='{"groupA":"trial@chatroom"}')
try:
    for run in range(2):
        p = subprocess.Popen([sys.argv[1],'--no-gui','--no-inject','--port',str(port),'--token','local'],env=env)
        try:
            for i in range(60):
                assert p.poll() is None, p.returncode
                try:
                    if call()[1]['platform']['online']: break
                except OSError: pass
                time.sleep(.1)
            else: raise AssertionError('not online')
            msg=dict(account_id='demo',position=42,conversation_type='group',conversation_id='groupA',sender_id='demo-user',msg_type='text',content='测试',msg_id='m1',timestamp=1798611300)
            assert call(msg,'wrong')[0]==401
            assert call(dict(msg,conversation_type='private'))[0]==400
            assert call(dict(msg,account_id='other'))[0]==403
            assert call(dict(msg,conversation_id='unlisted'))[0]==403
            assert call(dict(msg,position=0))[0]==400
            assert call(msg)[1]['outcome']==('STORED' if not run else 'DUPLICATE')
        finally:
            p.terminate(); p.wait()
        env.pop('WECOM_BIND_CODE',None)
    assert len(rows)==2 and rows[0]==rows[1]
    print('platform smoke OK')
finally:
    server.shutdown(); server.server_close()
    ctypes.windll.advapi32.CredDeleteW(target,1,0)
