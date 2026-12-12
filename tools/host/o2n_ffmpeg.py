"""Finds the ffmpeg and ffprobe installed on this computer, for the movie
re-encoder (tools/host/o2n_movies.py) and the engine's check
(tools/engine/o2n_engine.py ffmpeg_check).

The search, first match wins:
  1. O2N_FFMPEG (and O2N_FFPROBE): a path, or a name looked up on the PATH;
  2. ffmpeg on the PATH;
  3. the places Linux installs it when the app's PATH leaves them out (an
     AppImage started from a desktop menu gets the session's short PATH):
     /usr/local/bin, /usr/bin, /bin, /snap/bin, Homebrew on Linux, ~/.local/bin,
     ~/bin, /opt/ffmpeg*/bin, /opt/homebrew/bin.
An ffmpeg without the libvpx-vp9 encoder is passed over for a later one that
has it (a distribution's ffmpeg can lack it while a static build in
~/.local/bin has it, or the other way round). ffprobe is taken from beside
the chosen ffmpeg first (a snap's is /snap/bin/ffmpeg.ffprobe), then from
the same search.
"""
import glob
import os
import shutil
import subprocess
import sys

ENCODER = "libvpx-vp9"


def _exe(name):
    return name + ".exe" if os.name == "nt" else name


def _runnable(p):
    return bool(p) and os.path.isfile(p) and os.access(p, os.X_OK)


def _dirs():
    """Install folders to look in besides the PATH (Linux and macOS)."""
    if os.name == "nt":
        return []
    home = os.path.expanduser("~")
    out = ["/usr/local/bin", "/usr/bin", "/bin", "/snap/bin",
           "/home/linuxbrew/.linuxbrew/bin", os.path.join(home, ".linuxbrew", "bin"),
           os.path.join(home, ".local", "bin"), os.path.join(home, "bin"),
           "/opt/homebrew/bin"]
    out += sorted(glob.glob("/opt/ffmpeg*/bin"))
    return out


def _candidates(name, env):
    """Paths of `name`, in search order, each once."""
    seen, out = set(), []

    def add(p):
        if p and _runnable(p):
            real = os.path.realpath(p)
            if real not in seen:
                seen.add(real)
                out.append(os.path.abspath(p))

    forced = os.environ.get(env, "").strip()
    if forced:  # that one only
        forced = os.path.expanduser(forced)
        add(forced if os.sep in forced else shutil.which(forced))
        return out, True
    add(shutil.which(name))
    for d in _dirs():
        add(os.path.join(d, _exe(name)))
    return out, bool(forced)


def has_encoder(ffmpeg):
    """(True, None) when ffmpeg runs and has the VP9 encoder, else (False, why)."""
    try:
        r = subprocess.run([ffmpeg, "-hide_banner", "-encoders"], capture_output=True,
                           text=True, timeout=20, stdin=subprocess.DEVNULL)
    except (OSError, subprocess.SubprocessError) as e:
        return False, "%s does not run (%s)" % (ffmpeg, e)
    if ENCODER not in r.stdout:
        return False, "%s has no %s encoder" % (ffmpeg, ENCODER)
    return True, None


def ffprobe_for(ffmpeg=None):
    """The ffprobe beside ffmpeg (a path; None: none given), else the first
    the search finds; None without one."""
    if not ffmpeg:
        probes, _ = _candidates("ffprobe", "O2N_FFPROBE")
        return probes[0] if probes else None
    return _ffprobe_for(ffmpeg)


def _ffprobe_for(ffmpeg):
    if os.environ.get("O2N_FFPROBE", "").strip():
        probes, _ = _candidates("ffprobe", "O2N_FFPROBE")
        return probes[0] if probes else None
    d = os.path.dirname(ffmpeg)
    for n in (_exe("ffprobe"), "ffmpeg.ffprobe"):  # the second: a snap's
        p = os.path.join(d, n)
        if _runnable(p):
            return p
    probes, _ = _candidates("ffprobe", "O2N_FFPROBE")
    return probes[0] if probes else None


def find():
    """(ffmpeg, ffprobe, None) for the installed ffmpeg that encodes VP9,
    else (None, None, why)."""
    ffmpegs, forced = _candidates("ffmpeg", "O2N_FFMPEG")
    if not ffmpegs:
        return None, None, ("O2N_FFMPEG (%s) not found" % os.environ["O2N_FFMPEG"]
                            if forced else "not found")
    why = None
    for f in ffmpegs:
        ok, w = has_encoder(f)
        if not ok:
            why = why or w
            continue
        probe = _ffprobe_for(f)
        if not probe:
            why = why or "ffprobe not found (beside %s or on the PATH)" % f
            continue
        return f, probe, None
    return None, None, why


if __name__ == "__main__":
    ff, fp, why = find()
    if why:
        sys.exit("o2n_ffmpeg: " + why)
    print("ffmpeg  %s\nffprobe %s" % (ff, fp))
