"""A warm yt-dlp for the gateway's YouTube / YouTube Music resolves (server/YtDlpWorker.h, perf audit P8).

Every resolve used to start `python -m yt_dlp …` afresh: the interpreter, `import yt_dlp`, option parsing,
the first YoutubeDL object and the YouTube extractor cost ~0.57 s of every play (measured 03.11.2026) before
YouTube was even asked. This process pays that
once and then runs one yt-dlp command line per job, exactly as `python -m yt_dlp <argv>` would:
`yt_dlp.main(argv)` with stdout and stderr captured as ONE stream (the per-process run's pipe), so the
gateway feeds the very same text to the very same parser (YtDlp.h parseYtDlpOutput). Options never carry
over from one command line to another, and the cookies file is read and written back per job as before.

One YoutubeDL across jobs (03.11.2026, the resolve p50): yt-dlp 2026.08 keeps the player JS (base.js, ~2.7 MB)
and the signature timestamp read from it only in the YouTube extractor's memory (_code_cache/_player_cache;
the disk cache for them is a TODO there), and each main() builds a new YoutubeDL with a new extractor - so
EVERY resolve downloaded base.js again (one more request to YouTube, a few hundred ms) and probed
`node --version` again. A job whose command line is an earlier job's with another URL now runs in that job's
YoutubeDL (ydl.download([url]), what main() runs, with main()'s exit codes): one base.js per player version
instead of one per resolve - fewer requests to YouTube, not more - and the same answer text. See _Session.
UMP_YTDLP_SESSION=0: every job is main(), as before.

Protocol (UTF-8 JSON, one object per line; every line this process writes carries "ump_ytdlp": 1):
  start   -> {"ump_ytdlp":1,"hello":true,"version":"2026.08.19","pid":…,"python":"3.13.14","warmMs":…}
             or {"ump_ytdlp":1,"hello":false,"error":"…"} and exit (no usable yt_dlp)
  stdin   <- {"id":N,"argv":["-q","--no-warnings",…,"https://music.youtube.com/watch?v=…"]}
  stdout  -> {"ump_ytdlp":1,"id":N,"rc":0,"out":"<everything yt-dlp printed>","ms":…,"restart":false}
             {"ump_ytdlp":1,"id":N,"stale":true}  - yt-dlp or this script changed on disk since the start:
             the job was NOT run, this process exits, the gateway runs the job the old way and starts a new
             worker (an upgraded yt-dlp is picked up at once, as a per-process run would)
  "restart": true - the job raised something yt-dlp itself does not catch: this process exits after the
             answer rather than carry whatever state that left behind.
EOF on stdin = the gateway is gone: exit. The gateway kills this process (and its node children) when a job
says nothing for its stall timeout, and retires it after a number of jobs.

No network at start: the warm-up only imports and builds objects (`--version` answers before any request).
"""
import os
import sys

# Never import from this script's own folder (tools/): python puts it first on sys.path, and a stray file
# there named like a stdlib or yt-dlp module must not shadow it. Only `os`/`sys` (already loaded) come before.
_HERE = os.path.normcase(os.path.dirname(os.path.abspath(__file__)))
sys.path[:] = [p for p in sys.path if os.path.normcase(os.path.abspath(p or os.curdir)) != _HERE]

import io  # noqa: E402
import json  # noqa: E402
import time  # noqa: E402
import traceback  # noqa: E402

# The protocol gets private copies of stdin/stdout. fd 0 then reads NUL and fd 1 writes into stderr, so
# nothing yt-dlp or a child process (node for the JS challenge) prints can ever land in the answer stream
# or read a job line - a per-process run had NUL as its stdin too.
_PROTO = os.fdopen(os.dup(1), "wb")
_JOBS = os.fdopen(os.dup(0), "rb")
_null_in = os.open(os.devnull, os.O_RDONLY)
os.dup2(_null_in, 0)
os.close(_null_in)
os.dup2(2, 1)
sys.stdin = open(os.devnull, "r")
sys.stdout = sys.stderr


def _send(obj):
    obj["ump_ytdlp"] = 1
    _PROTO.write((json.dumps(obj, ensure_ascii=True) + "\n").encode("ascii"))
    _PROTO.flush()


class _Capture(io.TextIOBase):
    """sys.stdout / sys.stderr during a job: both append to one list, in the order written - the merged
    pipe of a per-process run. Text only (no .buffer), no tty, so yt-dlp writes plain str without colours.
    `sink` may be swapped: a kept YoutubeDL holds on to the streams it was built with (_Session)."""

    def __init__(self, sink):
        super().__init__()
        self.sink = sink

    @property
    def encoding(self):
        return "utf-8"

    def writable(self):
        return True

    def isatty(self):
        return False

    def write(self, s):
        if not isinstance(s, str):
            s = bytes(s).decode("utf-8", "replace")
        self.sink.append(s)
        return len(s)

    def flush(self):
        pass


def _run(argv):
    """One `python -m yt_dlp <argv>`: (exit code, everything it printed, restart?)."""
    sink = []
    saved = sys.stdout, sys.stderr
    sys.stdout, sys.stderr = _Capture(sink), _Capture(sink)
    rc, restart = 0, False
    try:
        yt_dlp.main(list(argv))   # always ends in SystemExit, as on the command line
    except SystemExit as e:
        code = e.code
        if code is None:
            rc = 0
        elif isinstance(code, int):
            rc = code
        else:                     # sys.exit("ERROR: …"): python prints it and exits 1
            sys.stderr.write(str(code) + "\n")
            rc = 1
    except BaseException:         # what python would print as an uncaught traceback, exit 1
        sys.stderr.write(traceback.format_exc())
        rc, restart = 1, True
    finally:
        sys.stdout, sys.stderr = saved
    return rc, "".join(sink), restart


def _stamp(path):
    try:
        st = os.stat(path)
        return (st.st_mtime_ns, st.st_size)
    except OSError:
        return None


# ---- one YoutubeDL across jobs ------------------------------------------------------------------------------
_SESSION_ON = os.environ.get("UMP_YTDLP_SESSION", "1") != "0"
_SESSION_MAX_S = 2 * 3600          # a kept YoutubeDL is rebuilt after this long (cookies, caches, whatever)
_SESSION_IDLE_S = 60               # a YoutubeDL idle this long lets go of its connections (see _session_job)
_SESSIONS_MAX = 3                  # the fast audio set, the ordinary set, a clip
_SESSIONS = {}                     # the command line without its URL -> _Session
# The kept YoutubeDLs write here (they hold the streams they were built with); a job points both at its sink.
_S_OUT, _S_ERR = _Capture([]), _Capture([])


class _Session:
    """A YoutubeDL kept for every job whose command line differs from the first one's only in the URL.

    Each job is what main() would do with a fresh one: ydl.download([url]), main()'s exit codes for what it
    raises, the error state and the once-only message memory cleared first, the cookies file read again when
    someone else wrote it since this session last read or wrote it, and written back after the job (what
    YoutubeDL.close() does at the end of main()). Only a plain resolve gets one (exactly one URL; no update,
    cache wipe, extractor list, --load-info-json, ffmpeg location or impersonate list): anything else is main()."""

    def __init__(self, argv):
        self.ok = False
        self.ydl = None
        self.born = self.used = time.monotonic()
        self.cookiefile = None
        self.cookie_stamp = None
        po = yt_dlp.parse_options(list(argv))       # an option error raises SystemExit: main() reports it
        o = po.options
        if len(po.urls) != 1 or any(getattr(o, n, None) for n in (
                "update_self", "rm_cachedir", "load_info_filename", "list_impersonate_targets", "ffmpeg_location",
                "list_extractors", "list_extractor_descriptions", "ap_list_mso", "batchfile")):
            return
        # What _real_main does before its YoutubeDL (setproctitle aside).
        if _IN_CLI is not None:
            _IN_CLI.value = True
        if _PLUGIN_DIRS is not None and _LOAD_PLUGINS is not None:
            _PLUGIN_DIRS.value = o.plugin_dirs
            if _PLUGIN_DIRS.value:
                _LOAD_PLUGINS()
        saved = sys.stdout, sys.stderr
        sys.stdout, sys.stderr = _S_OUT, _S_ERR     # what the YoutubeDL keeps as its output streams
        try:
            self.ydl = yt_dlp.YoutubeDL(po.ydl_opts)
            self.ydl.__enter__()
        finally:
            sys.stdout, sys.stderr = saved
        try:
            po.parser.destroy()
        except Exception:  # noqa: BLE001 - a parser without destroy() is no reason to fail
            pass
        self.cookiefile = po.ydl_opts.get("cookiefile")
        self.cookie_stamp = _stamp(self.cookiefile) if self.cookiefile else None
        self.ok = True

    def stale(self):
        return time.monotonic() - self.born > _SESSION_MAX_S

    def run(self, url):
        """(exit code, restart?) - output goes to whatever _S_OUT/_S_ERR point at."""
        ydl = self.ydl
        rc, restart = 0, False
        try:
            # The cookies file as a fresh run would read it: someone else (another session, the saver
            # library's downloader, the owner) wrote it since this session last read or wrote it.
            if self.cookiefile and _stamp(self.cookiefile) != self.cookie_stamp:
                jar = ydl.cookiejar
                jar.clear()
                if os.path.exists(self.cookiefile):
                    jar.load()
                self.cookie_stamp = _stamp(self.cookiefile)
            ydl._download_retcode = 0
            ydl._num_downloads = 0
            ydl._printed_messages = set()
            rc = ydl.download([url])
        except _EXIT_1:                              # main(): _exit(1)
            rc = 1
        except _SAME_FILE as e:                      # main(): _exit(f'ERROR: {e}')
            sys.stderr.write(f"ERROR: {e}\n")
            rc = 1
        except _CANCELLED:                           # _real_main(): 'Aborting remaining downloads', 101
            ydl.to_screen("Aborting remaining downloads")
            rc = 101
        except SystemExit as e:                      # not raised by download(); answered as _run() would
            code = e.code
            if code is None:
                rc = 0
            elif isinstance(code, int):
                rc = code
            else:
                sys.stderr.write(str(code) + "\n")
                rc = 1
            restart = True
        except BaseException:                        # what python would print as an uncaught traceback, exit 1
            sys.stderr.write(traceback.format_exc())
            rc, restart = 1, True
        if not restart:
            try:
                ydl.save_cookies()                   # YoutubeDL.close() at the end of main() does this
            except BaseException:                    # main() would have died on it too
                sys.stderr.write(traceback.format_exc())
                rc, restart = 1, True
            if self.cookiefile:
                self.cookie_stamp = _stamp(self.cookiefile)
        return rc, restart

    def close_connections(self):
        """What YoutubeDL.close() does to its connections (a new director is made on the next request)."""
        ydl = self.ydl
        try:
            if ydl is not None and "_request_director" in ydl.__dict__:
                ydl._request_director.close()
                del ydl._request_director
        except Exception:  # noqa: BLE001
            pass

    def drop(self):
        """Let go of the YoutubeDL WITHOUT writing its cookies over the file (someone may have changed it)."""
        self.close_connections()
        self.ydl = None


def _session_job(argv):
    """(exit code, output, restart?) of the job in a kept YoutubeDL, or None: run it as main()."""
    if not _SESSION_ON or not _SESSION_API or not argv or not str(argv[-1]).startswith(("http://", "https://")):
        return None
    key = tuple(argv[:-1])
    sess = _SESSIONS.get(key)
    if sess is not None and sess.stale():
        _SESSIONS.pop(key).drop()
        sess = None
    # Kept connections (an HTTP handler that pools them - requests' - would reuse them from job to job) are
    # let go after a minute without a job: a long-idle one may be dead without a word, and the job has no retry.
    if sess is not None and time.monotonic() - sess.used > _SESSION_IDLE_S:
        sess.close_connections()
    sink = []
    saved = sys.stdout, sys.stderr
    _S_OUT.sink = _S_ERR.sink = sink
    sys.stdout, sys.stderr = _S_OUT, _S_ERR
    try:
        if sess is None:
            try:
                sess = _Session(argv)
            except BaseException:                    # an option error, a YoutubeDL that would not start: main()
                return None
            if not sess.ok:
                sess.drop()
                return None
            while len(_SESSIONS) >= _SESSIONS_MAX:   # the oldest one goes
                old = min(_SESSIONS, key=lambda k: _SESSIONS[k].born)
                _SESSIONS.pop(old).drop()
            _SESSIONS[key] = sess
        rc, restart = sess.run(argv[-1])
        sess.used = time.monotonic()
    finally:
        sys.stdout, sys.stderr = saved
        _S_OUT.sink = _S_ERR.sink = []
    if restart:
        _SESSIONS.pop(key, None)
        sess.drop()
    return rc, "".join(sink), restart


t0 = time.monotonic()
try:
    import yt_dlp  # noqa: E402
    from yt_dlp.version import __version__ as _VERSION  # noqa: E402
    if not callable(getattr(yt_dlp, "main", None)):
        raise ImportError("yt_dlp.main is missing (yt-dlp too old?)")
except BaseException as e:  # noqa: BLE001 - whatever stops the import is the answer
    _send({"hello": False, "error": f"{type(e).__name__}: {e}"})
    sys.exit(3)

# What _Session needs from yt_dlp; a yt-dlp without it runs every job as main().
_IN_CLI = getattr(yt_dlp, "IN_CLI", None)
_PLUGIN_DIRS = getattr(yt_dlp, "plugin_dirs", None)
_LOAD_PLUGINS = getattr(yt_dlp, "_load_all_plugins", None)
_EXIT_1 = tuple(c for c in (getattr(yt_dlp, n, None) for n in ("CookieLoadError", "DownloadError", "UnsafeExecExpansionError"))
                if isinstance(c, type))
_SAME_FILE = getattr(yt_dlp, "SameFileError", None)
_CANCELLED = getattr(yt_dlp, "DownloadCancelled", None)
_SESSION_API = (len(_EXIT_1) == 3 and isinstance(_SAME_FILE, type) and isinstance(_CANCELLED, type)
                and callable(getattr(yt_dlp, "parse_options", None)) and isinstance(getattr(yt_dlp, "YoutubeDL", None), type))

# Upgraded yt-dlp (pip replaces version.py) or an edited worker = this process is stale.
_WATCH = [os.path.join(os.path.dirname(os.path.abspath(yt_dlp.__file__)), "version.py"), os.path.abspath(__file__)]
_STAMPS = {p: _stamp(p) for p in _WATCH}

# Warm-up, no network: option parsing, a YoutubeDL object and the YouTube extractor - the code every job
# runs first. Printed output is dropped; a failure here only means a colder first job.
_run(["--version"])
try:
    _sink = []
    _saved = sys.stdout, sys.stderr
    sys.stdout, sys.stderr = _Capture(_sink), _Capture(_sink)
    try:
        with yt_dlp.YoutubeDL({"quiet": True, "no_warnings": True, "proxy": ""}) as _ydl:
            _ydl.get_info_extractor("Youtube")
    finally:
        sys.stdout, sys.stderr = _saved
except BaseException:  # noqa: BLE001
    pass

_send({"hello": True, "version": _VERSION, "pid": os.getpid(), "python": sys.version.split()[0],
       "warmMs": int((time.monotonic() - t0) * 1000), "session": bool(_SESSION_ON and _SESSION_API)})

while True:
    line = _JOBS.readline()
    if not line:
        break                                  # the gateway closed our stdin: it is gone
    try:
        job = json.loads(line.decode("utf-8"))
        jid = job["id"]
        argv = [str(a) for a in job["argv"]]
    except Exception as e:  # noqa: BLE001 - the gateway treats any answer without its id as a broken worker
        _send({"id": None, "error": f"bad job line: {e}"})
        continue
    if any(_stamp(p) != s for p, s in _STAMPS.items()):
        _send({"id": jid, "stale": True})
        break
    t = time.monotonic()
    done = _session_job(argv)
    kept = done is not None
    rc, out, restart = done if kept else _run(argv)
    _send({"id": jid, "rc": rc, "out": out, "ms": int((time.monotonic() - t) * 1000), "restart": restart,
           "session": kept})
    if restart:
        break
