/**
 * @file
 *
 * Whether a reference decoder can be reached, and what to do when it cannot.
 *
 * Every oracle in this library is pinned into one container image
 * (tools/oracle/containers/IMAGES) and reached through tools/oracle/
 * oracle-exec. This header is how a test binary asks the same question the
 * Python tools ask by importing oracle_env: *can I reach the reference this
 * comparison names, and is it the version the pin names.*
 *
 * It exists because of what was true before it. Twenty-one tests here reached
 * for an oracle and called GTEST_SKIP() when they could not find one. On this
 * machine none of them has ever fired, because Pillow, libjpeg, giflib and a
 * built bmplib are all present. On a machine without them they fire, gtest
 * prints SKIPPED, `make test` exits 0, and nothing in the headline output
 * separates "compared 151 fixtures against libjpeg" from "did not look".
 *
 *     An oracle can be correctly pinned and still absent, and absence is the
 *     failure mode that reads as success.
 *
 * The shape here is `compress`'s: **one sentinel test per reference per
 * file**, which fails when that reference is unreachable. The individual
 * comparisons may still skip, because the sentinel guarantees the run goes red
 * either way, and one failure naming the missing reference reads better than
 * eleven failures naming its consequences.
 *
 * The trap is why it is *per reference* and not per
 * file: `compress` had a file holding two references and one sentinel, which
 * asserted the wrong one, and sixteen tests could vanish with the suite green.
 * A sentinel's presence is not evidence it covers what the file claims.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#ifndef GIMG_TESTS_ORACLE_GATE_H
#define GIMG_TESTS_ORACLE_GATE_H

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

#ifndef _WIN32
#include <sys/wait.h>
#include <unistd.h>
#endif

#include "oracle_answers.h"

/* Deliberately not including <gtest/gtest.h>. The gtest spellings below live
 * inside a macro body, which is not expanded until a test file uses it, so
 * this header stays includable from jpeg_test_utils.cpp - a translation unit
 * compiled without the gtest include path, and the one that most needs
 * repo_root() to be the same function the sentinels use rather than a second
 * copy of it. */

namespace oracle_gate {

/** The repository root, or an empty string when it cannot be found.
 *
 * GIMG_IMAGE_ROOT first, which `make test` sets. Otherwise walk up from the
 * working directory looking for tools/oracle/oracle-exec, which covers running
 * a test binary by hand from build/linux/release/apps - the way most of this
 * library's tests are actually run while something is being fixed. */
inline std::string repo_root(void) {
  static std::string cached;
  static bool done = false;
  if (done) {
    return cached;
  }
  done = true;
  const char * env = std::getenv("GIMG_IMAGE_ROOT");
  if (env && env[0] != '\0') {
    cached = env;
    return cached;
  }
  std::string dir = ".";
  for (int up = 0; up < 8; ++up) {
    std::string probe = dir + "/tools/oracle/oracle-exec";
    if (std::FILE * f = std::fopen(probe.c_str(), "r")) {
      std::fclose(f);
      cached = dir;
      return cached;
    }
    dir += "/..";
  }
  return cached;
}

/** Is a run allowed to treat an unreachable reference as a skip?
 *
 * Default no. GIMG_ORACLE_REQUIRED=0 says yes, and is meant for a developer
 * who knows their machine has no container engine and wants the rest of the
 * suite anyway. It is deliberately not the default: the whole point of this
 * header is that the lenient answer used to be the only one. */
inline bool required(void) {
  const char * env = std::getenv("GIMG_ORACLE_REQUIRED");
  return !(env && env[0] == '0' && env[1] == '\0');
}

/** Ask oracle-exec whether `reference` resolves, and to what.
 *
 * Returns true and sets @p out to the provenance line on success; returns
 * false and sets @p out to the reason on failure. The answer is cached per
 * reference: resolving one costs a container start, and a test binary asks the
 * same question dozens of times.
 *
 * `--print` rather than running anything: it resolves the pin, checks the
 * version and prints the argv it would use, which is exactly the question
 * without the cost of the answer. */
inline bool resolve(const char * reference, std::string * out) {
  static std::string names[8];
  static std::string answers[8];
  static bool oks[8];
  static int count = 0;
  for (int i = 0; i < count; ++i) {
    if (names[i] == reference) {
      if (out) {
        *out = answers[i];
      }
      return oks[i];
    }
  }
  std::string root = repo_root();
  std::string answer;
  bool ok = false;
  const oracle_answers::Mode mode = oracle_answers::mode();
  const std::string store = oracle_answers::store_dir();
  if (mode == oracle_answers::Mode::replay) {
    /* Replay: the recording says whether the reference answered the run that
     * made it, and with which provenance line. A recording that holds nothing
     * for this reference is an unreachable reference, and so a failing
     * sentinel, the same as a missing image is in a live run. */
    std::string text;
    const std::string refusal = oracle_answers::replay_refusal(root);
    if (!refusal.empty()) {
      answer = "recorded answers cannot be used: " + refusal;
    } else if (!oracle_answers::read_file(store + "/provenance/" + reference, &text)) {
      answer = std::string("the recording in ") + store + " holds nothing for " +
          reference + ": the run that made it never reached that reference";
    } else {
      ok = text.compare(0, 3, "ok\n") == 0;
      text = text.substr(text.find('\n') + 1);
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
      }
      answer = ok ? text + " [replayed: recorded over tree " +
              oracle_answers::tree_of(root).digest.substr(0, 12) + ", this run's]"
                  : "unreachable when recorded: " + text;
    }
  } else if (root.empty()) {
    answer = "could not find the repository root, so tools/oracle/oracle-exec "
             "could not be run; set GIMG_IMAGE_ROOT";
  } else {
    /* stderr is folded into stdout here on purpose: when this fails the reason
     * is on stderr and it is the whole value of the call. The engine's own
     * banner lands there too, which is why the *answers* of an oracle are read
     * from a separate call that keeps the streams apart. */
    std::string cmd = "\"" + root + "/tools/oracle/oracle_env.py\" " +
        reference + " 2>&1";
    std::string text;
    if (std::FILE * pipe = popen(cmd.c_str(), "r")) {
      char buf[512];
      while (std::fgets(buf, static_cast<int>(sizeof(buf)), pipe)) {
        text += buf;
      }
      int status = pclose(pipe);
      ok = (status == 0);
      while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) {
        text.pop_back();
      }
      answer = text.empty() ? "oracle_env.py printed nothing" : text;
    } else {
      answer = "could not run tools/oracle/oracle_env.py";
    }
    if (mode == oracle_answers::Mode::record) {
      const std::string changed = oracle_answers::record_tree(root);
      if (!changed.empty()) {
        ok = false;
        answer = "not recorded: " + changed;
      }
      oracle_answers::write_file(store + "/provenance/" + reference,
          std::string(ok ? "ok\n" : "no\n") + answer + "\n");
    }
  }
  if (count < 8) {
    names[count] = reference;
    answers[count] = answer;
    oks[count] = ok;
    ++count;
  }
  if (out) {
    *out = answer;
  }
  return ok;
}

/** True when `reference` is reachable and matches its pin. */
inline bool reachable(const char * reference) {
  std::string ignored;
  return resolve(reference, &ignored);
}

/** What to print beside a comparison's numbers, e.g.
 *  "oracle(container): Pillow 11.1.0". */
inline std::string provenance(const char * reference) {
  std::string line;
  resolve(reference, &line);
  return line;
}

using Call = oracle_answers::Call;

/** A path or word as the shell command of a live call spells it, or "" when
 * it holds a character double quotes would not keep literal. */
inline std::string quoted(const std::string & word) {
  for (char ch : word) {
    if (ch == '"' || ch == '$' || ch == '`' || ch == '\\' || ch == '\n') {
      return std::string();
    }
  }
  return "\"" + word + "\"";
}

/** Exit status of a std::system() result: the code, 128 + the signal, or -1. */
inline int exit_code(int status) {
  if (status == -1) {
    return -1;
  }
#ifdef _WIN32
  return status;
#else
  if (WIFEXITED(status)) {
    return WEXITSTATUS(status);
  }
  if (WIFSIGNALED(status)) {
    return 128 + WTERMSIG(status);
  }
  return -1;
#endif
}

/**
 * Ask a pinned reference one question: run @p c.argv against @p c.reference
 * through tools/oracle/oracle-exec, which declares @p c.scratch writable, with
 * standard input, output and error where the call says.
 *
 * Returns the command's exit status (0 when it succeeded), or -1 when it could
 * not be asked at all, with the reason in @p why. Every comparison against a
 * reference goes through here, which is what lets a recording stand in for the
 * reference on a target with no container engine (oracle_answers.h): in a
 * live run it is the shell command each caller used to build for itself.
 */
inline int run(const Call & c, std::string * why = nullptr) {
  std::string ignored;
  std::string & reason = why ? *why : ignored;
  const std::string root = repo_root();
  if (root.empty()) {
    reason = "could not find the repository root; set GIMG_IMAGE_ROOT";
    return -1;
  }
  const oracle_answers::Mode mode = oracle_answers::mode();
  const oracle_answers::Rooted rooted(root);

  auto deliver = [&c](const std::string & out, const std::string & err) {
    if (!c.stdout_path.empty()) {
      oracle_answers::write_file(c.stdout_path, out);
    } else {
      std::cout << out << std::flush;
    }
    if (!c.stderr_path.empty()) {
      oracle_answers::write_file(c.stderr_path, err);
    }
  };

  if (mode == oracle_answers::Mode::replay) {
    const std::string refusal = oracle_answers::replay_refusal(root);
    if (!refusal.empty()) {
      reason = "recorded answers cannot be used: " + refusal;
      return -1;
    }
    const oracle_answers::Replayed got =
        oracle_answers::replay(c, rooted, oracle_answers::request(c, rooted));
    if (!got.found) {
      reason = got.why;
      std::fprintf(stderr, "oracle replay: %s\n", got.why.c_str());
      return -1;
    }
    deliver(got.out, got.err);
    return got.status;
  }

  std::string cmd = quoted(root + "/tools/oracle/oracle-exec");
  for (const std::string & s : c.scratch) {
    cmd += " --scratch " + quoted(s);
  }
  cmd += " " + c.reference + " --";
  for (const std::string & a : c.argv) {
    const std::string q = quoted(a);
    if (q.empty()) {
      reason = "an argument holds a character the shell would not keep: " + a;
      return -1;
    }
    cmd += " " + q;
  }
  if (!c.stdin_path.empty()) {
    cmd += " < " + quoted(c.stdin_path);
  }
#ifdef _WIN32
  const std::string null_device = "NUL";
#else
  const std::string null_device = "/dev/null";
#endif

  if (mode == oracle_answers::Mode::live) {
    if (!c.stdout_path.empty()) {
      cmd += " > " + quoted(c.stdout_path);
    }
    cmd += " 2> " + (c.stderr_path.empty() ? null_device : quoted(c.stderr_path));
    std::fflush(stdout);
    return exit_code(std::system(cmd.c_str()));
  }

  /* Record: the same command, with its output caught so it can be kept, then
   * handed on to where the call wanted it. The question is taken before the
   * reference runs, because it may overwrite a file it was asked about. */
  const std::string store = oracle_answers::store_dir();
  const std::string changed = oracle_answers::record_tree(root);
  if (!changed.empty()) {
    reason = "not recorded: " + changed;
    return -1;
  }
  const std::string req = oracle_answers::request(c, rooted);
  const oracle_answers::Snapshot before =
      oracle_answers::snapshot(c.scratch, {c.stdout_path, c.stderr_path});
  static int serial = 0;
#ifdef _WIN32
  const long pid = 0;
#else
  const long pid = static_cast<long>(getpid());
#endif
  const std::string tmp = store + "/tmp/" + std::to_string(pid) + "-" +
      std::to_string(serial++);
  oracle_answers::write_file(tmp + ".out", std::string());
  cmd += " > " + quoted(tmp + ".out") + " 2> " + quoted(tmp + ".err");
  std::fflush(stdout);
  const int status = exit_code(std::system(cmd.c_str()));
  std::string out;
  std::string err;
  oracle_answers::read_file(tmp + ".out", &out);
  oracle_answers::read_file(tmp + ".err", &err);
  std::remove((tmp + ".out").c_str());
  std::remove((tmp + ".err").c_str());
  oracle_answers::record(c, rooted, req, status, out, err, before);
  deliver(out, err);
  return status;
}

} // namespace oracle_gate

/**
 * Define the sentinel for one reference in one test file.
 *
 * `ORACLE_SENTINEL(JpegLoad, pillow)` defines
 * JpegLoad.PillowOracleIsReachable, which fails - not skips - when Pillow
 * cannot be reached at the version tools/oracle/containers/IMAGES pins.
 *
 * The opt-out is printed at the point of failure rather than being a thing to
 * know, and it is per gate rather than a global boolean: the decision to drop a
 * check should land in the command that was typed, so it shows up in shell
 * history and CI configuration rather than in an environment nobody prints.
 */
#define ORACLE_SENTINEL(suite, reference)                                     \
  TEST(suite, reference##OracleIsReachable) {                                 \
    std::string why;                                                          \
    if (oracle_gate::resolve(#reference, &why)) {                             \
      SUCCEED() << why;                                                       \
      return;                                                                 \
    }                                                                         \
    if (!oracle_gate::required()) {                                           \
      GTEST_SKIP() << "GIMG_ORACLE_REQUIRED=0, and the " #reference           \
                      " reference is unreachable: " << why;                   \
    }                                                                         \
    FAIL() << "The " #reference " reference is unreachable, so every "        \
              "comparison in this file that names it compared nothing:\n  "   \
           << why                                                             \
           << "\n\nBuild it with `make oracle-build`. To run the rest of "    \
              "this suite without it, drop this one gate:\n"                  \
              "  --gtest_filter=-" #suite "." #reference                      \
              "OracleIsReachable\n"                                           \
              "or, for every oracle in the suite, GIMG_ORACLE_REQUIRED=0.";   \
  }

#endif // GIMG_TESTS_ORACLE_GATE_H
