#!/usr/bin/env python3
"""Checks the rules of tools/shaders/uam/changes.json against real shaders:
compiles every GLSL source of shader pack work folders with an older and a
newer uam and compares the modules. A source whose module differs while the
rules keep it (o2n_shbuild.py would pack the older module) is a miss; a
miss means the rule of the new change is too narrow. Sources the rules pick
whose module stays the same only cost compile time.

usage: python3 -I tools/shaders/o2n_uamcheck.py [-j N] [--limit N] <older uam> <newer uam>
                                                <work dir> [...]

The older uam's version comes from its --o2n-id, else from the binaries of
changes.json and <newer uam>.history. The uam runs as o2n_shbuild.py runs it
(UAM_RA_RETRIES, setarch -R), without register caps. Each work dir is one
o2n_shbuild.py made (glsl/<key>.glsl.gz with glsl/<key>.json); the second
version's sources (<work dir>/b) are checked too. --limit checks at most N
sources per work dir (the largest last), for a quick look. Nothing in the
work dirs is changed. Exit status 1 when there is a miss."""
import collections
import concurrent.futures as cf
import gzip
import hashlib
import json
import os
import sys
import tempfile
import types

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import o2n_shbuild as sb  # noqa: E402


def sources(work):
    """{sha1: (stage, glsl bytes, first key)} of a work dir and its second version."""
    out = {}
    for w in (work, os.path.join(work, "b")):
        gd = os.path.join(w, "glsl")
        if not os.path.isdir(gd):
            continue
        for name in sorted(os.listdir(gd)):
            if not name.endswith(".glsl.gz"):
                continue
            key = name[:-8]
            try:
                with open(os.path.join(gd, key + ".json")) as f:
                    stage = json.load(f)["stage"]
                with open(os.path.join(gd, name), "rb") as f:
                    data = gzip.decompress(f.read())
            except (OSError, ValueError, KeyError):
                continue
            if stage in sb.UAM_STAGE:
                out.setdefault(hashlib.sha1(data).hexdigest(), (stage, data, key))
    return out


def compiler(uam, tmp):
    opts = types.SimpleNamespace(tools={"uam": sb.file_hash([uam]),
                                        "uam_id": sb.uam_source_id(uam)},
                                 uam=uam, work=tmp, timeout=3600, maxregs={}, mem=None,
                                 batch_jobs=0)
    return sb.Compiler(opts)


def main():
    args = sys.argv[1:]
    jobs, limit = sb.default_jobs(), 0
    while args[:1] in (["-j"], ["--limit"]) and len(args) > 1:
        if args[0] == "-j":
            jobs = int(args[1])
        else:
            limit = int(args[1])
        args = args[2:]
    if len(args) < 3:
        sys.exit(__doc__)
    old_uam, new_uam, works = args[0], args[1], args[2:]
    new = compiler(new_uam, None)
    if not new.uam_id:
        sys.exit("%s prints no source id (--o2n-id): build it with "
                 "scripts/build-shader-tools.sh" % new_uam)
    ch = new.changes
    old_hash = sb.file_hash([old_uam])
    old_id = ch.id_of(old_hash, sb.uam_source_id(old_uam))
    if not old_id:
        sys.exit("%s (binary %s): its version is not known (changes.json binaries, %s.history)"
                 % (old_uam, old_hash, new_uam))
    steps = ch.steps(old_id)
    if steps is None:
        sys.exit("from %s to %s a change has no rule (or a version is not listed): every "
                 "shader is compiled again, nothing to check" % (old_id, new.uam_id))
    print("o2n_uamcheck: %s -> %s, %d change(s)" % (old_id, new.uam_id, len(steps)), flush=True)
    missed_all = 0
    with tempfile.TemporaryDirectory(prefix="o2n-uamcheck-") as tmp:
        old = compiler(old_uam, tmp)

        def one(item):
            sha, (stage, data, key) = item
            src = os.path.join(tmp, sha + ".glsl")
            with open(src, "wb") as f:
                f.write(data)
            try:
                mods = []
                for c, tag in ((old, "old"), (new, "new")):
                    dst = os.path.join(tmp, "%s.%s.dksh" % (sha, tag))
                    rc, _ = c.run(stage, dst, src)
                    mod = None
                    if rc == 0:
                        with open(dst, "rb") as f:
                            mod = f.read()
                    mods.append((rc, mod, dst))
                (orc, omod, odst), (nrc, nmod, _ndst) = mods
                if orc != 0:
                    return key, "old failed"
                memo = {"rc": 0, "uam": old_hash, "uam_id": old_id}
                kept = ch.keeps(memo, data, odst)
                differs = nrc != 0 or nmod != omod
                if differs and kept:
                    return key, "missed"
                if differs:
                    return key, "picked, differs"
                return key, "kept, same" if kept else "picked, same"
            finally:
                for p in (src, os.path.join(tmp, sha + ".old.dksh"),
                          os.path.join(tmp, sha + ".new.dksh")):
                    if os.path.exists(p):
                        os.unlink(p)

        for work in works:
            items = sorted(sources(work).items(), key=lambda kv: len(kv[1][1]))
            if limit:
                items = items[:limit]
            count = collections.Counter()
            missed = []
            with cf.ThreadPoolExecutor(jobs) as ex:
                for key, what in ex.map(one, items):
                    count[what] += 1
                    if what == "missed":
                        missed.append(key)
            print("%s: %d sources: %s" % (work, len(items), ", ".join(
                "%s %d" % (w, count[w]) for w in ("kept, same", "picked, differs",
                                                   "picked, same", "old failed", "missed"))),
                  flush=True)
            if missed:
                print("  missed (the module differs, the rules keep it): %s" %
                      " ".join(sorted(missed)[:50]), flush=True)
            missed_all += len(missed)
    return 1 if missed_all else 0


if __name__ == "__main__":
    sys.exit(main())
