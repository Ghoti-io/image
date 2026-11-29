#!/usr/bin/env python3
# SPDX-License-Identifier: LGPL-3.0-only
#
# Copyright (C) 2026 Corey Pennycuff
#
# This file is part of Ghoti.io Image.
#
# Ghoti.io Image is free software: you can redistribute it and/or modify it
# under the terms of the GNU Lesser General Public License version 3 as
# published by the Free Software Foundation.
"""Let the verifiers of `make test` read a build that runs somewhere else.

    tool-answers.py record STORE NAME TOOL -- ARGS...
    tool-answers.py answer STORE TOOLDIR [--launcher CMD] [--suffix .exe]
    tool-answers.py replay STORE NAME -- ARGS...
    tool-answers.py wrappers STORE OUTDIR MODE [TOOLDIR] [--suffix .exe]
    tool-answers.py selftest

Six of the verifiers run one of this library's own tools (resample_tool,
dump_ico_raster, dump_webp_raster) and compare what it wrote with a pinned
reference. `make test-run TEST_TOOL_DIR=DIR` hands them stand-ins from DIR
instead. This script is those stand-ins, for a build whose tools cannot run
on the machine the references run on (Windows programs on a host without
wine), in three steps:

  record   on a machine that runs both: run TOOL as asked and keep the
           question - every input file's bytes and every literal argument -
           in STORE. A native `make test-run` with record
           stand-ins collects every question the verifiers ask.
  answer   where the foreign build runs: ask each kept question of the
           foreign tool in TOOLDIR (under CMD, `wine` say), and keep its
           exit status, both streams and the files it wrote.
  replay   where the references run: answer each question the verifiers ask
           from STORE, writing the files the foreign tool wrote where this
           call asked for them. A question STORE holds no answer to fails
           (status 97, and the reason), never falls back to another tool.

An argument is classified the same way every time. Where each tool writes is
named (OUTPUTS below: dump_*'s first argument is the directory it writes,
resample_tool's ninth the file), because a verifier may hand a tool the path
it wrote last time, and the old bytes there are not part of the question.
Otherwise an existing regular file is an input (keyed by its bytes, not its
path, since every step runs in a different temporary directory), an existing
directory is where the tool writes, and anything else is literal. None of the three reads standard input, and
each is run with none. So a verifier that hands the tool other bytes
(an encoder on the foreign target that wrote one differently) asks a question
that was never answered, and its verifier fails rather than being told what
the tool said about the native bytes.

`wrappers` writes the stand-ins: OUTDIR/NAME[SUFFIX] for each tool, which call
this script in MODE (record, which needs TOOLDIR, or replay). `selftest` puts
all of it in front of a stand-in tool in a scratch directory and fails unless
an answer comes back whole, at the paths of the replaying call, and a question
about other bytes is refused (`make check-tool-answers`).
"""

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile

TOOLS = ("resample_tool", "dump_ico_raster", "dump_webp_raster")
# Where each tool writes, by argument index (0 is the first after the program):
# what the tools' own usage says.
OUTPUTS = {
    "resample_tool": {8: "outfile"},     # in w h channels bits dst_w dst_h filter OUT
    "dump_ico_raster": {0: "outdir"},    # OUTDIR file...
    "dump_webp_raster": {0: "outdir"},   # OUTDIR file...
}
MISS = 97


def sha(data):
    return hashlib.sha256(data).hexdigest()


def put_blob(store, data):
    name = sha(data)
    path = os.path.join(store, "blobs", name)
    if not os.path.exists(path):
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path + ".part", "wb") as f:
            f.write(data)
        os.replace(path + ".part", path)
    return name


def get_blob(store, name):
    with open(os.path.join(store, "blobs", name), "rb") as f:
        data = f.read()
    if sha(data) != name:
        raise OSError("blob %s is damaged" % name)
    return data


def classify(name, args):
    """[(kind, value)] for each argument; kind is in, outdir, outfile or lit."""
    out = []
    named = OUTPUTS.get(name, {})
    for i, a in enumerate(args):
        if i in named:
            out.append((named[i], None))
        elif os.path.isfile(a):
            with open(a, "rb") as f:
                out.append(("in", f.read()))
        elif os.path.isdir(a):
            out.append(("outdir", None))
        else:
            out.append(("lit", a))
    return out


def question(store, name, args):
    """The question's key, keeping its inputs' bytes as blobs in STORE."""
    shape = []
    for (kind, value), a in zip(classify(name, args), args):
        if kind == "in":
            shape.append(["in", put_blob(store, value), os.path.basename(a)])
        elif kind == "lit":
            shape.append(["lit", value])
        else:
            shape.append([kind])
    q = {"tool": name, "args": shape}
    text = json.dumps(q, sort_keys=True)
    key = sha(text.encode())
    return key, q, text


def files_under(path):
    out = {}
    for base, _dirs, names in os.walk(path):
        for n in names:
            full = os.path.join(base, n)
            st = os.stat(full)
            out[os.path.relpath(full, path)] = (st.st_size, st.st_mtime_ns)
    return out


def written(args, kinds, before):
    """{"<arg index>/<relative path>" or "<arg index>": bytes} the tool wrote."""
    out = {}
    for i, (kind, a) in enumerate(zip(kinds, args)):
        if kind == "outdir":
            for rel, stamp in files_under(a).items():
                if before.get(i, {}).get(rel) != stamp:
                    with open(os.path.join(a, rel), "rb") as f:
                        out["%d/%s" % (i, rel)] = f.read()
        elif kind == "outfile" and os.path.isfile(a):
            with open(a, "rb") as f:
                out["%d" % i] = f.read()
    return out


def cmd_record(store, name, tool, args):
    key, _q, text = question(store, name, args)
    qpath = os.path.join(store, "questions", key + ".json")
    if not os.path.exists(qpath):
        os.makedirs(os.path.dirname(qpath), exist_ok=True)
        with open(qpath, "w", encoding="utf-8") as f:
            f.write(text + "\n")
    proc = subprocess.run([tool] + args, stdin=subprocess.DEVNULL,
                          capture_output=True)
    sys.stdout.buffer.write(proc.stdout)
    sys.stderr.buffer.write(proc.stderr)
    return proc.returncode


def placeholders(text, args):
    """Absolute paths of this call in TEXT, longest first, as @ARG<i>@."""
    order = sorted((i for i, a in enumerate(args) if os.path.isabs(a)),
                   key=lambda i: -len(args[i]))
    for i in order:
        text = text.replace(args[i].encode(), b"@ARG%d@" % i)
    return text


def unplaceholders(text, args):
    for i, a in enumerate(args):
        text = text.replace(b"@ARG%d@" % i, a.encode())
    return text


def cmd_answer(store, tooldir, launcher, suffix):
    qdir = os.path.join(store, "questions")
    adir = os.path.join(store, "answers")
    os.makedirs(adir, exist_ok=True)
    names = sorted(n for n in os.listdir(qdir) if n.endswith(".json"))
    if not names:
        sys.stderr.write("tool-answers: no questions in %s\n" % qdir)
        return 2
    failed = 0
    for n in names:
        with open(os.path.join(qdir, n), encoding="utf-8") as f:
            q = json.load(f)
        work = tempfile.mkdtemp(prefix="tool-answer-")
        try:
            args, kinds, before = [], [], {}
            for i, arg in enumerate(q["args"]):
                kind = arg[0]
                kinds.append(kind)
                if kind == "in":
                    d = os.path.join(work, "in%d" % i)
                    os.makedirs(d)
                    p = os.path.join(d, arg[2])
                    with open(p, "wb") as f:
                        f.write(get_blob(store, arg[1]))
                    args.append(p)
                elif kind == "outdir":
                    p = os.path.join(work, "out%d" % i)
                    os.makedirs(p)
                    before[i] = {}
                    args.append(p)
                elif kind == "outfile":
                    args.append(os.path.join(work, "file%d" % i))
                else:
                    args.append(arg[1])
            tool = os.path.join(tooldir, q["tool"] + suffix)
            proc = subprocess.run(launcher + [tool] + args,
                                  stdin=subprocess.DEVNULL, capture_output=True)
            files = {k: put_blob(store, v)
                     for k, v in written(args, kinds, before).items()}
            answer = {"status": proc.returncode,
                      "stdout": put_blob(store, placeholders(proc.stdout, args)),
                      "stderr": put_blob(store, placeholders(proc.stderr, args)),
                      "files": files}
            with open(os.path.join(adir, n), "w", encoding="utf-8") as f:
                json.dump(answer, f, sort_keys=True)
            if proc.returncode != 0:
                failed += 1
        finally:
            shutil.rmtree(work, ignore_errors=True)
    print("tool-answers: %d question(s) answered by %s, %d with a non-zero "
          "status (kept as answers: the verifier judges them)"
          % (len(names), tooldir, failed))
    return 0


def cmd_replay(store, name, args):
    kinds = [k for k, _v in classify(name, args)]
    key, _q, _text = question(store, name, args)
    apath = os.path.join(store, "answers", key + ".json")
    if not os.path.exists(apath):
        asked = os.path.exists(os.path.join(store, "questions", key + ".json"))
        sys.stderr.write(
            "tool-answers: no answer to this question of %s (%s): %s\n"
            % (name, key,
               "it was recorded but never answered" if asked else
               "the recording run never asked it - an input's bytes differ "
               "from every recorded question's, or the verifier asked "
               "something new"))
        return MISS
    with open(apath, encoding="utf-8") as f:
        answer = json.load(f)
    for where, blob in answer["files"].items():
        index, _sep, rel = where.partition("/")
        i = int(index)
        if kinds[i] == "outdir" and rel:
            dest = os.path.join(args[i], rel)
        elif kinds[i] == "outfile" and not rel:
            dest = args[i]
        else:
            sys.stderr.write("tool-answers: answer %s does not fit this call\n" % key)
            return MISS
        os.makedirs(os.path.dirname(dest) or ".", exist_ok=True)
        with open(dest, "wb") as f:
            f.write(get_blob(store, blob))
    sys.stdout.buffer.write(unplaceholders(get_blob(store, answer["stdout"]), args))
    sys.stderr.buffer.write(unplaceholders(get_blob(store, answer["stderr"]), args))
    return answer["status"]


def cmd_wrappers(store, outdir, mode, tooldir, suffix):
    me = os.path.abspath(__file__)
    os.makedirs(outdir, exist_ok=True)
    for name in TOOLS:
        if mode == "record":
            body = 'exec python3 %s record %s %s %s -- "$@"\n' % (
                q(me), q(store), name, q(os.path.join(tooldir, name + suffix)))
        else:
            body = 'exec python3 %s replay %s %s -- "$@"\n' % (q(me), q(store), name)
        path = os.path.join(outdir, name + suffix)
        with open(path, "w", encoding="utf-8") as f:
            f.write("#!/bin/sh\n" + body)
        os.chmod(path, 0o755)
    return 0


def cmd_selftest():
    """Record, answer and replay through a stand-in tool; 0 when all held."""
    problems = []
    with tempfile.TemporaryDirectory(prefix="tool-answers-selftest-") as top:
        tools = os.path.join(top, "tools")
        os.makedirs(tools)
        # dump_ico_raster's shape: an output directory, then input files.
        fake = os.path.join(tools, "dump_ico_raster")
        with open(fake, "w", encoding="utf-8") as f:
            f.write('#!/bin/sh\nout=$1; shift\nfor p in "$@"; do\n'
                    '  wc -c < "$p" > "$out/$(basename "$p").len"\n'
                    '  echo "read $p into $out"\ndone\n'
                    'echo complaint >&2\nexit 4\n')
        os.chmod(fake, 0o755)
        store = os.path.join(top, "store")
        runs = {}
        for side in ("native", "replay"):
            d = os.path.join(top, side)
            os.makedirs(os.path.join(d, "out"))
            with open(os.path.join(d, "x.ico"), "wb") as f:
                f.write(b"twelve bytes")
            runs[side] = d
        cmd_wrappers(store, os.path.join(top, "rec"), "record", tools, "")
        cmd_wrappers(store, os.path.join(top, "rep"), "replay", "", "")

        def call(wrap, d):
            return subprocess.run(
                [os.path.join(top, wrap, "dump_ico_raster"), os.path.join(d, "out"),
                 os.path.join(d, "x.ico")], capture_output=True)

        native = call("rec", runs["native"])
        if native.returncode != 4:
            problems.append("record: the tool's status was not passed through")
        devnull = open(os.devnull, "w")
        saved = sys.stdout
        sys.stdout = devnull
        try:
            cmd_answer(store, tools, [], "")
        finally:
            sys.stdout = saved
            devnull.close()
        d = runs["replay"]
        got = call("rep", d)
        want = "read %s into %s\n" % (os.path.join(d, "x.ico"), os.path.join(d, "out"))
        if got.returncode != 4:
            problems.append("replay: status %d, not the tool's 4" % got.returncode)
        if got.stdout.decode() != want:
            problems.append("replay: stdout %r, not %r" % (got.stdout, want))
        if got.stderr.decode() != "complaint\n":
            problems.append("replay: stderr %r" % got.stderr)
        lenfile = os.path.join(d, "out", "x.ico.len")
        if not os.path.isfile(lenfile) or open(lenfile).read().strip() != "12":
            problems.append("replay: the file the tool wrote did not come back")
        with open(os.path.join(d, "x.ico"), "wb") as f:
            f.write(b"twelve byteS")
        other = call("rep", d)
        if other.returncode != MISS or b"no answer" not in other.stderr:
            problems.append("replay: other bytes were answered (status %d)" % other.returncode)

        # resample_tool's shape: its ninth argument is the file it writes, and
        # what is already there - the last call's output - is not part of the
        # question.
        fake = os.path.join(tools, "resample_tool")
        with open(fake, "w", encoding="utf-8") as f:
            f.write('#!/bin/sh\ncat "$1" "$1" > "$9"\n')
        os.chmod(fake, 0o755)

        def resample(wrap, d, stale):
            out = os.path.join(d, "out.raw")
            with open(out, "wb") as f:
                f.write(stale)
            with open(os.path.join(d, "in.raw"), "wb") as f:
                f.write(b"pixels")
            p = subprocess.run(
                [os.path.join(top, wrap, "resample_tool"), os.path.join(d, "in.raw"),
                 "2", "3", "1", "8", "4", "6", "0", out], capture_output=True)
            with open(out, "rb") as f:
                return p.returncode, f.read()

        if resample("rec", runs["native"], b"native leftover")[1] != b"pixelspixels":
            problems.append("record: resample_tool's output was not written")
        devnull = open(os.devnull, "w")
        sys.stdout = devnull
        try:
            cmd_answer(store, tools, [], "")
        finally:
            sys.stdout = saved
            devnull.close()
        rc, got_out = resample("rep", runs["replay"], b"another run's leftover")
        if rc != 0 or got_out != b"pixelspixels":
            problems.append("replay: an output path holding other bytes changed the "
                            "question (status %d)" % rc)
    for p in problems:
        sys.stderr.write("tool-answers selftest: %s\n" % p)
    if not problems:
        print("tool-answers: a recorded question is answered whole at the replaying "
              "call's paths, and one about other bytes is refused.")
    return 1 if problems else 0


def q(s):
    return "'" + s.replace("'", "'\\''") + "'"


def main(argv):
    if len(argv) == 2 and argv[1] == "selftest":
        return cmd_selftest()
    if len(argv) < 3:
        sys.stderr.write(__doc__.split("\n\n")[1] + "\n")
        return 2
    mode, store = argv[1], os.path.abspath(argv[2])
    rest = argv[3:]
    suffix = ""
    if "--suffix" in rest:
        i = rest.index("--suffix")
        suffix = rest[i + 1]
        del rest[i:i + 2]
    if mode in ("record", "replay"):
        if "--" not in rest:
            sys.stderr.write("tool-answers: %s needs -- before the tool's arguments\n" % mode)
            return 2
        sep = rest.index("--")
        head, args = rest[:sep], rest[sep + 1:]
        if mode == "record" and len(head) == 2:
            return cmd_record(store, head[0], head[1], args)
        if mode == "replay" and len(head) == 1:
            return cmd_replay(store, head[0], args)
    elif mode == "answer" and rest:
        launcher = []
        if "--launcher" in rest:
            i = rest.index("--launcher")
            launcher = rest[i + 1].split()
            del rest[i:i + 2]
        return cmd_answer(store, rest[0], launcher, suffix)
    elif mode == "wrappers" and len(rest) >= 2:
        return cmd_wrappers(store, os.path.abspath(rest[0]), rest[1],
                            os.path.abspath(rest[2]) if len(rest) > 2 else "",
                            suffix)
    sys.stderr.write("tool-answers: bad arguments; see the top of this file\n")
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv))
