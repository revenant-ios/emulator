# This Source Code Form is subject to the terms of the Mozilla Public
# License, v. 2.0. If a copy of the MPL was not distributed with this
# file, You can obtain one at https://mozilla.org/MPL/2.0/.

import argparse
import http.server
import os
import re
import time


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--root", required=True)
    parser.add_argument("--port-file", required=True)
    parser.add_argument("--log", required=True)
    parser.add_argument("--cut-after", type=int, default=-1)
    parser.add_argument("--delay-ms", type=int, default=0)
    parser.add_argument("--chunk", type=int, default=65536)
    parser.add_argument("--ignore-range", action="store_true")
    options = parser.parse_args()
    root = os.path.realpath(options.root)

    class Handler(http.server.BaseHTTPRequestHandler):
        def log_message(self, format, *values):
            pass

        def record(self, status):
            with open(options.log, "a") as log:
                log.write("%s %s range=%s status=%d\n" % (
                    self.command, self.path, self.headers.get("Range", "-"), status))

        def do_HEAD(self):
            self.serve(False)

        def do_GET(self):
            self.serve(True)

        def serve(self, body):
            name = os.path.basename(self.path.split("?", 1)[0])
            path = os.path.join(root, name)
            if not os.path.isfile(path):
                self.record(404)
                self.send_response(404)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            size = os.path.getsize(path)
            start, end, status = 0, size - 1, 200
            header = None if options.ignore_range else self.headers.get("Range")
            if header:
                match = re.fullmatch(r"bytes=(\d+)-(\d*)", header.strip())
                if not match or int(match.group(1)) >= size:
                    self.record(416)
                    self.send_response(416)
                    self.send_header("Content-Range", "bytes */%d" % size)
                    self.send_header("Content-Length", "0")
                    self.end_headers()
                    return
                start = int(match.group(1))
                if match.group(2):
                    end = min(int(match.group(2)), size - 1)
                status = 206
            length = end - start + 1
            self.record(status)
            self.send_response(status)
            self.send_header("Accept-Ranges", "bytes")
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(length))
            if status == 206:
                self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
            self.end_headers()
            if not body:
                return
            limit = length if options.cut_after < 0 else min(length, options.cut_after)
            sent = 0
            with open(path, "rb") as source:
                source.seek(start)
                while sent < limit:
                    chunk = source.read(min(options.chunk, limit - sent))
                    if not chunk:
                        break
                    self.wfile.write(chunk)
                    sent += len(chunk)
                    if options.delay_ms:
                        time.sleep(options.delay_ms / 1000.0)

    server = http.server.HTTPServer(("127.0.0.1", 0), Handler)
    temporary = options.port_file + ".tmp"
    with open(temporary, "w") as handle:
        handle.write(str(server.server_address[1]))
    os.replace(temporary, options.port_file)
    server.serve_forever()


if __name__ == "__main__":
    main()
