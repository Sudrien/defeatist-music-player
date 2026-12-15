#!/usr/bin/env python3
# radio_server.py <an .mp3> [port file] -- a directory and its stations, on
# 127.0.0.1, for screenshots.sh: made-up names, and one real tune at 192
# kbit/s in real time. "slow" never says anything.
#
# SPDX-License-Identifier: MIT
import http.server, sys, time

NAMES = ["Radio Seven Seconds", "The Staircase", "Banister FM", "A Station with a Good Deal of Name, Too Much for One Row",
         "Attic Jazz", "Landing 98.6", "Night Landing"]
TUNE = open(sys.argv[1], "rb").read()


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        self.send_response(200)
        if self.path.startswith("/m3u/"):
            base = f"http://127.0.0.1:{self.server.server_port}"
            body = "#EXTM3U\n"
            for i, n in enumerate([] if "nowhere" in self.path else NAMES):
                body += f"#RADIOBROWSERUUID:{i:08x}-0000-0000-0000-000000000000\n#EXTINF:-1,{n}\n{base}/{'slow' if i == 1 else i}\n"
            self.end_headers()
            self.wfile.write(body.encode())
        elif self.path == "/slow":
            time.sleep(60)
        elif self.path.startswith("/json/"):
            print("counted", self.path, file=sys.stderr, flush=True)
            self.end_headers()
        else:
            self.send_header("icy-name", NAMES[int(self.path[1:])])
            self.send_header("icy-metaint", "16000")
            self.end_headers()
            t0, title = time.time(), b"StreamTitle='The Banisters - Two Steps at a Time';"
            title += bytes(-len(title) % 16)
            try:
                for k in range(10 ** 6):
                    at = k * 16000 % (len(TUNE) - 16000)
                    self.wfile.write(TUNE[at:at + 16000] + (b"\0" if k else bytes([len(title) // 16]) + title))
                    time.sleep(max(0, t0 + k * 16000 / 24000 - 6 - time.time()))
            except OSError:
                pass


s = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
s.daemon_threads = True
if len(sys.argv) > 2:
    open(sys.argv[2], "w").write(str(s.server_port))
s.serve_forever()
