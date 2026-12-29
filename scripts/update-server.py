"""Stands in for downloads.zainou.com in tests: update-server.py FOLDER VERSION [PORT]

Serves FOLDER on this computer, redirects <project>/latest/<file> to version VERSION, and prints its port.
"""
import http.server
import os
import re
import sys

folder, version = os.path.abspath(sys.argv[1]), sys.argv[2]


class Handler(http.server.SimpleHTTPRequestHandler):
    def __init__(self, *args):
        super().__init__(*args, directory=folder)

    def do_GET(self):
        latest = re.fullmatch(r'/(\w+)/latest/([\w.+-]+)', self.path)
        if not latest or not os.path.isdir(f'{folder}/{latest[1]}'):
            return super().do_GET()
        self.send_response(302)
        self.send_header('Location', f'/{latest[1]}/v{version}/{latest[2]}')
        self.send_header('Content-Length', '0')
        self.end_headers()


server = http.server.ThreadingHTTPServer(('127.0.0.1', int(sys.argv[3]) if len(sys.argv) > 3 else 0), Handler)
print(server.server_port, flush=True)
server.serve_forever()
