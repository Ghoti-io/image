/**
 * @file
 *
 * Recorded reference answers (tests/oracle_answers.h): what a replaying run
 * is told is what the reference told the recording run, and only when it is
 * asked the same question about the same bytes.
 *
 * Everything here runs in a scratch tree of its own, with GIMG_IMAGE_ROOT
 * pointed at it, so no real reference is involved. On a POSIX host the first
 * test records through a stand-in for tools/oracle/oracle-exec (a shell script
 * that runs the command it is handed); the rest build their recording with
 * oracle_answers::record() directly, so they run on every target, Windows
 * under wine included, which is where a replay is used.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <gtest/gtest.h>
#include <string>
#include <system_error>
#include <vector>

#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include "../oracle_gate.h"

namespace {

namespace fs = std::filesystem;

void set_env(const char * name, const std::string & value) {
#ifdef _WIN32
  _putenv_s(name, value.c_str());
#else
  if (value.empty()) {
    unsetenv(name);
  } else {
    setenv(name, value.c_str(), 1);
  }
#endif
}

long process_id() {
#ifdef _WIN32
  return static_cast<long>(_getpid());
#else
  return static_cast<long>(getpid());
#endif
}

std::string slurp(const std::string & path) {
  std::string out;
  oracle_answers::read_file(path, &out);
  return out;
}

void spit(const std::string & path, const std::string & bytes) {
  ASSERT_TRUE(oracle_answers::write_file(path, bytes)) << path;
}

/** A tree of its own: ROOT/tools/oracle/oracle-exec (POSIX only), a reference
 * "program" ROOT/ref.sh, an input ROOT/in/fixture.bin, scratch ROOT/out. */
class OracleAnswers : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    std::error_code ec;
    root_ = (fs::temp_directory_path(ec) /
        ("gimg-oracle-answers-" + std::to_string(process_id())))
                .generic_string();
    fs::remove_all(root_, ec);
    fs::create_directories(root_ + "/tools/oracle", ec);
    fs::create_directories(root_ + "/tests/out/in", ec);
    fs::create_directories(root_ + "/tests/out/scratch", ec);
    fs::create_directories(root_ + "/tests/out/log", ec);
    // A file of the tree the recording is made over, which nothing names.
    spit(root_ + "/notes.txt", "a file of the tree\n");
    // Set before anything asks oracle_gate::repo_root(), which keeps its
    // first answer.
    set_env("GIMG_IMAGE_ROOT", root_);
    set_env("GIMG_ORACLE_RECORD", "");
    set_env("GIMG_ORACLE_REPLAY", "");
    set_env("GIMG_ORACLE_MISSES", "");
  }

  static void TearDownTestSuite() {
    std::error_code ec;
    fs::remove_all(root_, ec);
    set_env("GIMG_ORACLE_RECORD", "");
    set_env("GIMG_ORACLE_REPLAY", "");
  }

  void SetUp() override {
    oracle_answers::forget_trees();
    std::error_code ec;
    fs::remove_all(root_ + "/tests/out/store", ec);
    fs::remove_all(root_ + "/tests/out/scratch", ec);
    fs::create_directories(root_ + "/tests/out/scratch", ec);
    spit(root_ + "/tests/out/in/fixture.bin", std::string("fixture\0bytes", 13));
    spit(root_ + "/ref.sh", "#!/bin/sh\n"
        "# reads $1, writes $2/answer.bin, says so; logs that it ran\n"
        "echo ran >> \"" + root_ + "/tests/out/log/runs\"\n"
        "cat \"$1\" \"$1\" > \"$2/answer.bin\"\n"
        "printf 'read %s\\n' \"$1\"\n"
        "echo complaint >&2\n"
        "exit 3\n");
    set_env("GIMG_ORACLE_RECORD", "");
    set_env("GIMG_ORACLE_REPLAY", "");
  }

  oracle_gate::Call call() const {
    oracle_gate::Call c;
    c.reference = "stand-in";
    c.scratch = {root_ + "/tests/out/scratch"};
    c.argv = {"/bin/sh", root_ + "/ref.sh", root_ + "/tests/out/in/fixture.bin", root_ + "/tests/out/scratch"};
    c.stdout_path = root_ + "/tests/out/scratch/answers.txt";
    c.stderr_path = root_ + "/tests/out/scratch/errors.txt";
    return c;
  }

  /** What the stand-in reference would have done, kept as a recording. */
  void record_by_hand(const oracle_gate::Call & c) {
    const oracle_answers::Rooted r(root_);
    const std::string req = oracle_answers::request(c, r);
    const oracle_answers::Snapshot before =
        oracle_answers::snapshot(c.scratch, {c.stdout_path, c.stderr_path});
    const std::string fixture = slurp(root_ + "/tests/out/in/fixture.bin");
    spit(root_ + "/tests/out/scratch/answer.bin", fixture + fixture);
    set_env("GIMG_ORACLE_RECORD", root_ + "/tests/out/store");
    oracle_answers::record(c, r, req, 3, "read " + root_ + "/tests/out/in/fixture.bin\n",
        "complaint\n", before);
    EXPECT_EQ(oracle_answers::record_tree(root_), "");
    spit(root_ + "/tests/out/store/provenance/stand-in", "ok\noracle(container): stand-in 1.0\n");
    set_env("GIMG_ORACLE_RECORD", "");
    std::error_code ec;
    fs::remove(root_ + "/tests/out/scratch/answer.bin", ec);
  }

  static std::string root_;
};

std::string OracleAnswers::root_;

#ifndef _WIN32
/* The whole path on a host that can record: the stand-in runs once, under
 * GIMG_ORACLE_RECORD, and the replay gives back its status, both streams and
 * the file it wrote, without running it again. */
TEST_F(OracleAnswers, ARecordedAnswerIsReplayedWithoutRunningTheReference) {
  spit(root_ + "/tools/oracle/oracle-exec", "#!/bin/sh\n"
      "while [ \"$1\" = --scratch ]; do shift 2; done\n"
      "shift; [ \"$1\" = -- ] && shift\n"
      "exec \"$@\"\n");
  fs::permissions(root_ + "/tools/oracle/oracle-exec", fs::perms::owner_all);
  std::error_code ec;
  fs::remove(root_ + "/tests/out/log/runs", ec);

  set_env("GIMG_ORACLE_RECORD", root_ + "/tests/out/store");
  const oracle_gate::Call c = call();
  ASSERT_EQ(oracle_gate::run(c), 3);
  const std::string answer = slurp(root_ + "/tests/out/scratch/answer.bin");
  ASSERT_EQ(answer.size(), 26u);
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/answers.txt"), "read " + root_ + "/tests/out/in/fixture.bin\n");
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/errors.txt"), "complaint\n");
  EXPECT_EQ(slurp(root_ + "/tests/out/log/runs"), "ran\n");
  // The provenance a sentinel would print is kept beside the answers.
  spit(root_ + "/tests/out/store/provenance/stand-in", "ok\noracle(container): stand-in 1.0\n");

  fs::remove(root_ + "/tests/out/scratch/answer.bin", ec);
  fs::remove(root_ + "/tests/out/scratch/answers.txt", ec);
  fs::remove(root_ + "/tests/out/scratch/errors.txt", ec);
  set_env("GIMG_ORACLE_RECORD", "");
  set_env("GIMG_ORACLE_REPLAY", root_ + "/tests/out/store");
  std::string why;
  EXPECT_EQ(oracle_gate::run(c, &why), 3) << why;
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/answer.bin"), answer);
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/answers.txt"), "read " + root_ + "/tests/out/in/fixture.bin\n");
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/errors.txt"), "complaint\n");
  EXPECT_EQ(slurp(root_ + "/tests/out/log/runs"), "ran\n") << "the replay ran the reference";
  // The recording does not hold this tree's path: it holds @ROOT@.
  bool any_root = false;
  for (const auto & e : fs::recursive_directory_iterator(root_ + "/tests/out/store/blobs")) {
    if (slurp(e.path().generic_string()).find(root_) != std::string::npos) {
      any_root = true;
    }
  }
  EXPECT_FALSE(any_root);
}
#endif

/* Replay alone: the files the reference wrote come back, its standard output
 * comes back with @ROOT@ as this run's root, and the status is its status. */
TEST_F(OracleAnswers, AReplayWritesWhatTheReferenceWrote) {
  const oracle_gate::Call c = call();
  record_by_hand(c);
  set_env("GIMG_ORACLE_REPLAY", root_ + "/tests/out/store");
  std::string why;
  EXPECT_EQ(oracle_gate::run(c, &why), 3) << why;
  const std::string fixture = slurp(root_ + "/tests/out/in/fixture.bin");
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/answer.bin"), fixture + fixture);
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/answers.txt"), "read " + root_ + "/tests/out/in/fixture.bin\n");
  EXPECT_EQ(slurp(root_ + "/tests/out/scratch/errors.txt"), "complaint\n");
  std::string line;
  EXPECT_TRUE(oracle_gate::resolve("stand-in", &line)) << line;
  EXPECT_NE(line.find("stand-in 1.0"), std::string::npos) << line;
  EXPECT_NE(line.find("replayed"), std::string::npos) << line;
}

/* The case the key exists for: the replaying run hands the reference other
 * bytes (an encoder that wrote one byte differently). It is not told what the
 * reference said about the recorded bytes; it is told it has no answer, and
 * which input differs. */
TEST_F(OracleAnswers, OtherBytesAreAQuestionNobodyRecorded) {
  const oracle_gate::Call c = call();
  record_by_hand(c);
  std::string fixture = slurp(root_ + "/tests/out/in/fixture.bin");
  fixture[0] ^= 1;
  spit(root_ + "/tests/out/in/fixture.bin", fixture);
  set_env("GIMG_ORACLE_REPLAY", root_ + "/tests/out/store");
  std::string why;
  EXPECT_EQ(oracle_gate::run(c, &why), -1);
  EXPECT_NE(why.find("@ROOT@/tests/out/in/fixture.bin: bytes differ"), std::string::npos) << why;
  EXPECT_FALSE(fs::exists(root_ + "/tests/out/scratch/answer.bin"));
  // The control: the recorded bytes back, the same call is answered.
  fixture[0] ^= 1;
  spit(root_ + "/tests/out/in/fixture.bin", fixture);
  EXPECT_EQ(oracle_gate::run(c, &why), 3) << why;
}

/* A file a list names on standard input is an input too, and so is a file
 * under a directory the call declares. */
TEST_F(OracleAnswers, InputsNamedOnStandardInputOrDeclaredAreInTheKey) {
  oracle_gate::Call c = call();
  c.argv = {"/bin/sh", root_ + "/ref.sh", root_ + "/tests/out/scratch"};
  spit(root_ + "/tests/out/scratch/list", root_ + "/tests/out/in/fixture.bin\nrelative-name\n");
  c.stdin_path = root_ + "/tests/out/scratch/list";
  const oracle_answers::Rooted r(root_);
  const std::string a = oracle_answers::request(c, r);
  EXPECT_NE(a.find("input @ROOT@/tests/out/in/fixture.bin "), std::string::npos) << a;
  c.stdin_path.clear();
  c.inputs = {root_ + "/tests/out/in"};
  const std::string b = oracle_answers::request(c, r);
  EXPECT_NE(b.find("input @ROOT@/tests/out/in/fixture.bin "), std::string::npos) << b;
  EXPECT_NE(b.find("input-dir @ROOT@/tests/out/in 1"), std::string::npos) << b;
  // A relative word is not resolved against the working directory.
  EXPECT_EQ(r.key("relative-name"), "relative-name");
  EXPECT_EQ(r.key("python3"), "python3");
}

/* Two trees at different paths ask the same question. */
TEST_F(OracleAnswers, TheKeyDoesNotDependOnWhereTheTreeIs) {
  const std::string other = root_ + "/elsewhere";
  std::error_code ec;
  fs::create_directories(other + "/tests/out/in", ec);
  fs::create_directories(other + "/tests/out/scratch", ec);
  spit(other + "/tests/out/in/fixture.bin", slurp(root_ + "/tests/out/in/fixture.bin"));
  spit(other + "/ref.sh", slurp(root_ + "/ref.sh"));
  oracle_gate::Call here = call();
  oracle_gate::Call there = here;
  there.scratch = {other + "/tests/out/scratch"};
  there.argv = {"/bin/sh", other + "/ref.sh", other + "/tests/out/in/fixture.bin", other + "/tests/out/scratch"};
  there.stdout_path = other + "/tests/out/scratch/answers.txt";
  there.stderr_path = other + "/tests/out/scratch/errors.txt";
  // Paths spelled with ".." are the same paths.
  here.argv[2] = root_ + "/tests/out/scratch/../in/fixture.bin";
  EXPECT_EQ(oracle_answers::request(here, oracle_answers::Rooted(root_)),
      oracle_answers::request(there, oracle_answers::Rooted(other)));
  fs::remove_all(other, ec);
}

/* A recording keeps a digest of the tree its run used; a replay over a tree
 * that differs in a file nobody names is refused, for every question and for
 * the sentinel, with the file named. The library's sources and what a run
 * writes are outside the digest. */
TEST_F(OracleAnswers, AnotherTreesRecordingIsRefused) {
  const oracle_gate::Call c = call();
  record_by_hand(c);
  set_env("GIMG_ORACLE_REPLAY", root_ + "/tests/out/store");
  // Outside the digest: the library's sources, what a run writes, and a
  // fetched tree's version control, which a copy of the tree may leave out.
  spit(root_ + "/src/codec.c", "edited\n");
  spit(root_ + "/tests/out/other-output.bin", "written\n");
  spit(root_ + "/third_party/fetched/.git/HEAD", "ref: refs/heads/main\n");
  oracle_answers::forget_trees();
  std::string why;
  EXPECT_EQ(oracle_gate::run(c, &why), 3) << why;
  // Inside it: an unnamed file of the tree.
  spit(root_ + "/notes.txt", "a file of another tree\n");
  oracle_answers::forget_trees();
  EXPECT_EQ(oracle_gate::run(c, &why), -1);
  EXPECT_NE(why.find("was made over tree"), std::string::npos) << why;
  EXPECT_NE(why.find("notes.txt: bytes differ"), std::string::npos) << why;
  EXPECT_FALSE(oracle_gate::resolve("stand-in-other-tree", &why));
  EXPECT_NE(why.find("was made over tree"), std::string::npos) << why;
  // A recording run whose tree changes under it is refused too.
  set_env("GIMG_ORACLE_REPLAY", "");
  set_env("GIMG_ORACLE_RECORD", root_ + "/tests/out/store");
  const std::string changed = oracle_answers::record_tree(root_);
  EXPECT_NE(changed.find("the tree changed during the recording run"), std::string::npos) << changed;
  EXPECT_NE(changed.find("notes.txt: bytes differ"), std::string::npos) << changed;
  set_env("GIMG_ORACLE_RECORD", "");
  spit(root_ + "/notes.txt", "a file of the tree\n");
  std::error_code ec;
  fs::remove_all(root_ + "/src", ec);
  fs::remove_all(root_ + "/third_party", ec);
}

/* A reference the recording run never reached is unreachable in the replay:
 * the sentinel that names it fails rather than skipping. */
TEST_F(OracleAnswers, AReferenceTheRecordingNeverReachedIsUnreachable) {
  record_by_hand(call());
  set_env("GIMG_ORACLE_REPLAY", root_ + "/tests/out/store");
  std::string why;
  EXPECT_FALSE(oracle_gate::resolve("never-recorded", &why));
  EXPECT_NE(why.find("holds nothing for never-recorded"), std::string::npos) << why;
  spit(root_ + "/tests/out/store/provenance/was-down", "no\nthe image is not built\n");
  EXPECT_FALSE(oracle_gate::resolve("was-down", &why));
  EXPECT_NE(why.find("unreachable when recorded"), std::string::npos) << why;
}

/* A damaged recording is not an answer. */
TEST_F(OracleAnswers, ADamagedBlobIsNotAnAnswer) {
  const oracle_gate::Call c = call();
  record_by_hand(c);
  for (const auto & e : fs::directory_iterator(root_ + "/tests/out/store/blobs")) {
    spit(e.path().generic_string(), "tampered");
  }
  set_env("GIMG_ORACLE_REPLAY", root_ + "/tests/out/store");
  std::string why;
  EXPECT_EQ(oracle_gate::run(c, &why), -1);
  EXPECT_NE(why.find("missing or damaged"), std::string::npos) << why;
}

/* SHA-256 itself, against FIPS 180-4's examples. */
TEST(OracleAnswersHash, Sha256MatchesTheStandardsExamples) {
  EXPECT_EQ(oracle_answers::sha256(""),
      "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  EXPECT_EQ(oracle_answers::sha256("abc"),
      "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  EXPECT_EQ(oracle_answers::sha256(
                "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
      "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
  EXPECT_EQ(oracle_answers::sha256(std::string(1000000, 'a')),
      "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

}  // namespace

int main(int argc, char ** argv) {
  testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
