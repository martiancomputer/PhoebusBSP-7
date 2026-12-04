#!/usr/bin/env python3
"""Serve only the sealed migration files to one explicitly selected wired client."""
import argparse,http.server,ipaddress,os,stat
from pathlib import Path
p=argparse.ArgumentParser(description=__doc__);p.add_argument('--bind',required=True);p.add_argument('--client',required=True);p.add_argument('--port',type=int,default=4991);p.add_argument('--directory',type=Path,default=Path(__file__).resolve().parents[2]/'build/nand-layout/ready');a=p.parse_args()
allowed=frozenset(['kernel.img','system.ubi','config.tar','authorization','authorization.sig','layout','layout.sig','SHA256SUMS'])
client=str(ipaddress.ip_address(a.client));root=os.open(a.directory,os.O_RDONLY|os.O_DIRECTORY|os.O_NOFOLLOW)
class Handler(http.server.BaseHTTPRequestHandler):
 def do_GET(self):self.serve(False)
 def do_HEAD(self):self.serve(True)
 def serve(self,head):
  name=self.path.removeprefix('/')
  if self.client_address[0]!=client or name not in allowed:self.send_error(403);return
  try:fd=os.open(name,os.O_RDONLY|os.O_CLOEXEC|os.O_NOFOLLOW|os.O_NONBLOCK,dir_fd=root)
  except OSError:self.send_error(404);return
  with os.fdopen(fd,'rb') as source:
   st=os.fstat(source.fileno())
   if not stat.S_ISREG(st.st_mode) or not 0<st.st_size<=64*1024*1024:self.send_error(404);return
   self.send_response(200);self.send_header('Content-Length',str(st.st_size));self.send_header('Cache-Control','no-store');self.end_headers()
   if not head:
    while block:=source.read(65536):self.wfile.write(block)
 def setup(self):super().setup();self.connection.settimeout(30)
with http.server.HTTPServer((a.bind,a.port),Handler) as server:
 print('Serving sealed migration inputs to the selected client only.',flush=True)
 try:server.serve_forever()
 finally:os.close(root)
