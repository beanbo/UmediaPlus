"""Offscreen desktop integration test. Run with the Qt and FFmpeg tools on PATH:
python tests/movie_collections.py path/to/umediaplus_client.exe

All commands, settings, progress, TMDB requests and playback stay on a temporary
loopback server. A silent sample stands in for every movie.
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

ROOT = Path(__file__).resolve().parents[1]
NO_WINDOW = getattr(subprocess, "CREATE_NO_WINDOW", 0)
MOVIES = [
    dict(id=11, title="Первая часть", release_date="2010-10-10"),
    dict(id=12, title="Вторая часть", release_date="2010-12-10"),
    dict(id=13, title="Третья часть", release_date="2012-01-05"),
]


def imdb(n):
    return "tt%07d" % n


def movie_id(n):
    return "imdb_" + imdb(n)


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, body):
        data = json.dumps(body).encode()
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        try:
            self.wfile.write(data)
        except ConnectionError:
            # The client's final long poll may still be open when the test ends.
            if not self.server.stopping.is_set():
                raise

    def do_POST(self):
        data = self.rfile.read(int(self.headers.get("Content-Length", 0)))
        if self.path == "/api/progress":
            self.server.saved.append(json.loads(data))
        self.reply({"ok": True})

    def do_GET(self):
        server = self.server
        url = urlsplit(self.path)
        q = {k: v[0] for k, v in parse_qs(url.query).items()}
        path = url.path
        if path == "/api/remote/poll":
            time.sleep(.08)
            commands = list(server.commands)
            self.reply(dict(seq=len(commands), commands=commands[int(q.get("since", 0)):], wait=1))
        elif path == "/api/catalog":
            card = dict(id=movie_id(13), type="movie", available=True, year=2012, source="local",
                        title=MOVIES[2]["title"], imdbId=imdb(13), g0="#111", g1="#333", ga=120)
            self.reply(dict(titles={card["id"]: card}, featured=card["id"], homeRows=[]))
        elif path == "/api/progress":
            self.reply([])
        elif path.startswith("/tmdb/3/find/"):
            self.reply({"movie_results": [{"id": 13}]})
        elif path.startswith("/tmdb/3/movie/"):
            n = int(path.rsplit("/", 1)[1])
            self.reply(dict(id=n, imdb_id=imdb(n), belongs_to_collection={"id": 42}))
        elif path == "/tmdb/3/collection/42":
            # Reverse order, duplicate, wrong media and an unreleased film.
            parts = MOVIES[::-1] + [MOVIES[1], dict(MOVIES[1], id=15, media_type="tv"),
                                    dict(MOVIES[2], id=16, release_date="2099-01-01")]
            self.reply(dict(id=42, name="Трилогия", parts=parts))
            server.loaded.set()
        elif path == "/api/title/resolve":
            server.resolves.append(q["id"])
            if not server.release.wait(8):
                self.send_error(503)
                return
            self.reply(dict(available=server.available, source="local"))
            server.answered.set()
        elif path == "/api/streams":
            server.streams.append((q["id"], int(q["s"]), int(q["e"])))
            self.reply(dict(videoUrl=server.sample, container="mp4", source="local"))
        else:
            self.reply({})


def exercise(exe, folder, server):
    addr = "127.0.0.1:%s" % server.server_port
    env = {k: v for k, v in os.environ.items() if not k.startswith("UMP_") and "PROXY" not in k.upper()}
    env.update(QT_QPA_PLATFORM="offscreen", QT_QUICK_BACKEND="software",
               UMP_GATEWAY="1", UMP_SERVER_IP=addr, UMP_TMDB_RELAY="http://" + addr,
               UMP_PROGRESS_FILE=str(folder / "progress.json"), UMP_SETTINGS_DIR=str(folder),
               UMP_CACHE_DIR=str(folder), UMP_SCREEN="title", UMP_TITLE=movie_id(13),
               VLC_PLUGIN_PATH=str(ROOT / "third_party/vlc-3.0.21/plugins"))
    app = subprocess.Popen([exe], cwd=folder, env=env, creationflags=NO_WINDOW)

    def wait(predicate, reason):
        deadline = time.monotonic() + 10
        while not predicate():
            if app.poll() is not None or time.monotonic() > deadline:
                raise AssertionError(f"{reason}: {server.streams}, {server.resolves}, exit={app.poll()}")
            time.sleep(.05)

    def send(*keys):
        for key in keys:
            action = "next" if key == "next" else "key"
            server.commands.append(dict(seq=len(server.commands) + 1, action=action, arg=key))

    try:
        wait(server.loaded.is_set, "collection did not load")
        time.sleep(.8)
        send("down", "right", "right", "ok", "up", "up", "ok")
        wait(lambda: len(server.streams) == 1, "failed to play first movie")
        assert server.streams == [(movie_id(11), 0, 0)]
        time.sleep(1.5)
        # Focus the real next-film button. A failed source must leave the movie playing.
        server.available = False
        server.answered.clear()
        send("right", "right", "ok")
        wait(server.answered.is_set, "button did not request second movie")
        time.sleep(.4)
        assert server.resolves[-1] == movie_id(12) and len(server.streams) == 1
        # A late success after Back must not start another stream either.
        server.available = True
        server.release.clear()
        server.answered.clear()
        send("next", "next")
        wait(lambda: len(server.resolves) == 3, "missing retry")
        send("back")
        time.sleep(.5)
        server.release.set()
        wait(server.answered.is_set, "missing late reply")
        time.sleep(.5)
        assert len(server.resolves) == 3 and len(server.streams) == 1
        send("next")
        wait(lambda: len(server.streams) == 2, "failed to play second movie")
        time.sleep(1.5)
        send("right", "right", "right", "ok", "down", "ok")
        wait(lambda: len(server.streams) == 3, "failed to select last movie inside the player")
        time.sleep(1)
        send("next")
        time.sleep(.7)
        assert app.poll() is None
        assert server.streams == [(movie_id(i), 0, 0) for i in (11, 12, 13)]
        assert server.resolves == [movie_id(11), movie_id(12), movie_id(12)]
        saved = {r["id"] for r in server.saved if r["s"] == r["e"] == 0 and r["positionMs"] > 0}
        assert {movie_id(11), movie_id(12)} <= saved, server.saved
        print("PASS: title, D-pad, source failure, cancel, retry, player list, last film, separate progress")
    finally:
        server.stopping.set()
        server.release.set()
        if app.poll() is None:
            app.kill()
        app.wait()


if __name__ == "__main__":
    with tempfile.TemporaryDirectory(prefix="ump-movies-") as temp, ThreadingHTTPServer(("127.0.0.1", 0), Handler) as srv:
        folder = Path(temp)
        sample = folder / "sample.mp4"
        subprocess.run(["ffmpeg", "-v", "error", "-f", "lavfi", "-i", "color=s=480x270:r=24", "-t", "60",
                        "-an", "-c:v", "libx264", "-preset", "ultrafast", str(sample)], check=True, creationflags=NO_WINDOW)
        srv.sample = sample.as_uri()
        srv.commands, srv.saved, srv.resolves, srv.streams = [], [], [], []
        srv.release, srv.answered, srv.loaded = threading.Event(), threading.Event(), threading.Event()
        srv.release.set()
        srv.stopping = threading.Event()
        srv.available = True
        threading.Thread(target=srv.serve_forever, daemon=True).start()
        try:
            exercise(Path(sys.argv[1]).resolve(strict=True), folder, srv)
        finally:
            srv.shutdown()
