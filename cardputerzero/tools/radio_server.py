#!/usr/bin/env python3
# radio_server.py <an .mp3> [port file] -- a directory and its stations, and
# podcasts, on 127.0.0.1, for screenshots.sh: made-up names, and one real tune at 192
# kbit/s in real time. "slow" never says anything.
#
# SPDX-License-Identifier: MIT
import http.server, json, sys, time

NAMES = ["Radio Seven Seconds", "The Staircase", "Banister FM", "A Station with a Good Deal of Name, Too Much for One Row",
         "Attic Jazz", "Landing 98.6", "Night Landing"]
SHOWS = ["The Handrail", "Stairwell Stories", "Mind the Step"]
EPISODES = ["Why Thirteen Steps?", "The Escalator, Part Two", "The Escalator, Part One", "A Caller from the Fourth Floor",
            "Banisters We Have Known", "Pilot"]
TUNE = open(sys.argv[1], "rb").read()


class Handler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def do_GET(self):
        if self.path.startswith("/api/") and self.headers.get("X-Auth-Key", "").startswith("BAD"):
            self.send_error(401)
            return
        self.send_response(200)
        if self.path.startswith("/m3u/"):
            base = f"http://127.0.0.1:{self.server.server_port}"
            body = "#EXTM3U\n"
            for i, n in enumerate([] if "nowhere" in self.path else NAMES):
                body += f"#RADIOBROWSERUUID:{i:08x}-0000-0000-0000-000000000000\n#EXTINF:-1,{n}\n{base}/{'slow' if i == 1 else i}\n"
            self.end_headers()
            self.wfile.write(body.encode())
        elif self.path.startswith("/feed"):
            base = f"http://127.0.0.1:{self.server.server_port}"
            body = "<rss><channel><title>The Handrail</title>"
            for i, n in enumerate(EPISODES):
                body += (f"<item><title>{n}</title><pubDate>{25 - 3 * i} Nov 2026 08:00:00 GMT</pubDate>"
                         f"<itunes:duration>{4000 - 611 * i}</itunes:duration>"
                         f"<enclosure url='{base}/episode{i}.mp3' type='audio/mpeg'/></item>")
            self.end_headers()
            self.wfile.write((body + "</channel></rss>").encode())
        elif self.path.startswith("/api/"):
            feeds = [{"id": i + 1, "title": n} for i, n in enumerate(SHOWS)]
            self.end_headers()
            self.wfile.write(json.dumps({"status": "true", "feeds": feeds}).encode())
        elif self.path.startswith("/episode"):      # the second, at a walk
            self.send_header("Content-Type", "audio/mpeg")
            self.send_header("Content-Length", str(len(TUNE)))
            self.end_headers()
            try:
                for at in range(0, len(TUNE), 16000):
                    self.wfile.write(TUNE[at:at + 16000])
                    time.sleep(0.1 if "episode1" in self.path else 0)
            except OSError:
                pass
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
