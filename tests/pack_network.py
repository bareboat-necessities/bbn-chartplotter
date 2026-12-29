"""Run under CTest or pass the path of pack-network-tests as the first argument."""
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
import json
from pathlib import Path
import subprocess
import sys
from tempfile import TemporaryDirectory
from threading import Lock, Thread
import time


class Server(ThreadingHTTPServer):
    # Join all request threads before inspecting the log, including aborted sends.
    daemon_threads = False


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        s = self.server
        name = Path(self.path).name
        body = (s.work / name).read_bytes()
        if name == "catalog.json":
            with s.lock:
                s.catalogues += 1
            self.send_response(200)
            self.end_headers()
            self.wfile.write(body)
            return

        offset = int(self.headers.get("Range", "bytes=0-")[6:-1])
        with s.lock:
            start = time.monotonic_ns()
            s.starts += 1
        finish = None
        try:
            if s.mode == "fail" and name == "osea-test-0-3d.bbnpak.001":
                finish = time.monotonic_ns()
                self.send_error(404)
                return
            self.send_response(206 if offset else 200)
            if offset:
                self.send_header("Content-Range", f"bytes {offset}-{len(body)-1}/{len(body)}")
            self.send_header("Content-Length", str(len(body) - offset))
            self.end_headers()
            # Throttle each connection independently. Slightly stagger the
            # completions so overlap with the disk lane is observable.
            chunk = 16384
            # Make the map slower than the optional regions that share its slots.
            delay = 0.047 if name.startswith("world-shapes.") else 0.010 + 0.002 * int(name.split("-")[2])
            for i in range(offset, len(body), chunk):
                if i + chunk >= len(body):
                    # Clock immediately before the last send: by the time it
                    # returns the client may have opened another connection.
                    finish = time.monotonic_ns()
                self.wfile.write(body[i:i + chunk])
                if s.mode == "cancel":
                    with s.lock:
                        if i >= chunk and s.starts >= 4 and not s.cancelled:
                            s.cancelled = time.monotonic_ns()
                            (s.work / "cancel").touch()
                    time.sleep(0.08)
                elif i + chunk < len(body):
                    time.sleep(delay)
        except ConnectionError:
            if s.mode not in ("cancel", "flush"):
                raise
        finally:
            with s.lock:
                s.log.append((start, finish or time.monotonic_ns(), name, len(body) - offset, offset))


def run(binary, work, mode):
    with Server(("127.0.0.1", 0), Handler) as s:
        s.mode, s.work, s.log, s.lock = mode, work, [], Lock()
        s.starts = s.cancelled = s.catalogues = 0
        server = Thread(target=s.serve_forever, args=(0.02,))
        server.start()
        try:
            result = subprocess.run([binary, str(s.server_port), work, mode], capture_output=True,
                                    text=True, timeout=35)
        finally:
            s.shutdown()
            server.join()
    if result.returncode:
        raise RuntimeError(f"{mode} exited {result.returncode}: {result.stderr}")
    report = json.loads(result.stdout)
    spans = sorted(s.log)
    assert s.catalogues == 1, s.catalogues
    if mode in ("resume", "recover", "retry"):
        assert report["planned"] == sum(row[3] for row in spans), (report, spans)
    if mode == "recover":
        # All valid volumes, including the revision that hit a disk error,
        # were already fetched. The client verified the eight active packs.
        assert not spans, spans
        assert not list(work.rglob("*.part")), "Leftover volume"
        return
    peak = max(sum(a <= start < b for a, b, *_ in spans) for start, *_ in spans)
    assert peak <= 4, spans
    if mode == "cancel":
        assert peak == len(spans) == 4 and s.cancelled, spans
        latency = (report["end"] - s.cancelled) / 1e6
        assert 0 <= latency < 2000, latency
        print(f"Cancellation joined all workers after {latency:.1f} ms")
    elif mode == "retry":
        assert spans and all(row[2].startswith("osea-test-0-") for row in spans), spans
    elif mode == "resume":
        assert peak == 4 and any(offset for *_, offset in spans), spans
    elif mode == "disk":
        assert len(spans) == 16 and len(list(work.rglob("*.part"))) == 2, spans
        assert not list(work.rglob(".stage-*")), "Unrecoverable partial extraction"
    elif mode == "flush":
        assert not list(work.rglob(".stage-*")), "Cancelled extraction left on disk"
    elif mode == "again":
        assert not list(work.rglob(".stage-*")) and not list(work.rglob("*.part")), "Leftover files"
    elif mode == "fail":
        assert any(row[2].startswith("osea-test-7-") for row in spans), spans
    else:
        assert len(spans) == len({row[2] for row in spans}) == 16, spans
        assert peak == (1 if mode == "serial" else 4), spans
        assert report["reported"] == peak, report
        if mode != "serial":
            first_finish = min(b for _, b, *_ in spans[:4])
            assert spans[3][0] < first_finish <= spans[4][0], spans
            if mode == "basemap":
                assert sum(name.startswith("world-shapes.") for _, _, name, *_ in spans[:4]) == 2, spans
                last_map = max(b for _, b, name, *_ in spans if name.startswith("world-shapes."))
                assert any(all(b < last_map for _, b, name, *_ in spans if name.startswith(f"osea-test-{i}-"))
                           for i in range(7)), spans
                assert report["events"][0][1:] == ["world-shapes", "extract"], report
            else:
                assert len({name.split(".")[0] for _, _, name, *_ in spans[:4]}) == 4, spans
        active = None
        intervals = []
        for stamp, pack, event in report["events"]:
            if event == "extract":
                if active is None:
                    active, began = pack, stamp
                    registered = False
                assert active == pack, report
            elif event == "register":
                assert active == pack, report
                registered = True
            else:
                assert active == pack and registered, report
                intervals.append((began, stamp))
                active = None
        assert len(intervals) == 8 and active is None, intervals
        overlap = sum(any(a < stop and start < b for a, b, *_ in spans) for start, stop in intervals)
        if mode == "stall":
            # At most four packs besides the one syncing to disk.
            started = {name.split(".")[0] for a, b, name, *_ in spans if a < intervals[0][1]}
            assert len(started) <= 5, started
        if mode in ("parallel", "stall"):
            assert overlap, (spans, intervals)
        elapsed = report["elapsed"] / 1e9
        disk = sum(stop - start for start, stop in intervals) / 1e9
        network = (max(row[1] for row in spans) - spans[0][0]) / 1e9
        mib = sum(row[3] for row in spans) / 2**20
        print(f"{mode}: {mib:.3f} MiB, elapsed={elapsed:.3f}s, transfer span={network:.3f}s, "
              f"throughput={mib / network:.3f} MiB/s, peak transfers={peak}, "
              f"disk lanes=1, disk stages={disk:.3f}s, installs overlapping HTTP={overlap}/8, RSS={report['rss_kib']} KiB")
        print("Server request intervals (ms, relative to first GET):",
              [(name, round((a - spans[0][0]) / 1e6), round((b - spans[0][0]) / 1e6))
               for a, b, name, *_ in spans])
        return elapsed


def main(binary):
    with TemporaryDirectory() as work:
        serial = run(binary, Path(work), "serial")
    with TemporaryDirectory() as work:
        parallel = run(binary, Path(work), "parallel")
    print(f"Controlled serial/parallel elapsed ratio {serial / parallel:.2f}")
    with TemporaryDirectory() as work:
        run(binary, Path(work), "stall")
    with TemporaryDirectory() as work:
        run(binary, Path(work), "basemap")
    for first, second in [("cancel", "resume"), ("fail", "retry"), ("disk", "recover"),
                          ("flush", "again")]:
        with TemporaryDirectory() as work:
            run(binary, Path(work), first)
            run(binary, Path(work), second)
            print(f"{first} and {second}: verified registry and transfer history")


if __name__ == "__main__":
    main(sys.argv[1])
