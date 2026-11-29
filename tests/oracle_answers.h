/**
 * @file
 *
 * Recorded reference answers, so that an oracle comparison can run where no
 * container engine is.
 *
 * Every comparison against a pinned reference asks it through
 * oracle_gate::run() (oracle_gate.h). Normally that starts the reference, and
 * this header is not involved. Two environment variables change that:
 *
 *   GIMG_ORACLE_RECORD=DIR   run each reference as usual, and also keep its
 *                            answer in DIR, keyed by what it was asked.
 *   GIMG_ORACLE_REPLAY=DIR   start nothing: answer each question from DIR,
 *                            and fail the question when DIR holds no answer
 *                            to exactly it.
 *
 * Replay is for a target that can run the test programs but cannot reach a
 * container engine: Windows under wine, whose `system()` hands a Unix program
 * to the desktop's file association, returns before it ends and reports
 * neither its status nor its output. The answers are recorded by a native run
 * of the same test programs over the same tree, and the foreign run replays
 * them. Nothing in a comparison changes: the foreign program still decodes,
 * encodes and compares; only the reference's half of the conversation comes
 * from disk.
 *
 * That is only the native verdict when the question is the same question, so
 * the key is everything the reference reads that could differ:
 *
 *   - the reference's name, every argument, the scratch directories, and the
 *     standard input, with the repository root written as @ROOT@ (the two
 *     runs have their trees at different paths);
 *   - the bytes of every argument and every line of standard input that names
 *     a file, and of every file under a directory the caller declares as an
 *     input (Call::inputs). That covers the reference's own program or script,
 *     the fixture it decodes, and - the case the key exists for - the file the
 *     library under test wrote and the reference reads back. A foreign encoder
 *     that wrote one byte differently asks a question nobody recorded, and the
 *     comparison fails with the inputs that differ named, rather than being
 *     told what the reference said about the native bytes.
 *
 * What the key does not hold is the rest of the tree, which the reference can
 * also read (it is mounted read-only): fixtures and scripts nobody names. So a
 * recording also keeps a digest of the tree its run used - every file under
 * the root but the library's own sources (src/, include/, which the key covers
 * through what the library wrote), what a run writes (build/, tests/out/,
 * tests/data/out/, __pycache__/) and version-control directories (any .git,
 * a fetched third-party tree's included) - with the list of files behind it,
 * and a
 * replay takes the same digest of its own tree and refuses a recording of any
 * other, naming the files that differ. A recording run whose tree changes
 * under it is refused the same way.
 *
 * The answer is the exit status, standard output and error (with the
 * recording's root rewritten to this run's), and every file the reference
 * created, changed or removed under its scratch directories.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#ifndef GIMG_TESTS_ORACLE_ANSWERS_H
#define GIMG_TESTS_ORACLE_ANSWERS_H

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace oracle_answers {

/** SHA-256 (FIPS 180-4), so a key or a blob name cannot collide by accident. */
class Sha256 {
 public:
  Sha256() { reset(); }

  void reset() {
    static const uint32_t init[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
        0xa54ff53au, 0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};
    std::memcpy(h_, init, sizeof(h_));
    used_ = 0;
    bits_ = 0;
  }

  void update(const void * data, size_t size) {
    const unsigned char * p = static_cast<const unsigned char *>(data);
    for (size_t i = 0; i < size; ++i) {
      block_[used_++] = p[i];
      if (used_ == 64u) {
        compress();
        used_ = 0;
      }
    }
    bits_ += static_cast<uint64_t>(size) * 8u;
  }

  void update(const std::string & s) { update(s.data(), s.size()); }

  /** The digest as 64 lower-case hex digits. */
  std::string hex() {
    const uint64_t bits = bits_;
    const unsigned char one = 0x80u;
    update(&one, 1);
    const unsigned char zero = 0;
    while (used_ != 56u) {
      update(&zero, 1);
    }
    unsigned char len[8];
    for (int i = 0; i < 8; ++i) {
      len[i] = static_cast<unsigned char>(bits >> (56 - 8 * i));
    }
    update(len, 8);
    static const char digits[] = "0123456789abcdef";
    std::string out;
    for (uint32_t w : h_) {
      for (int s = 28; s >= 0; s -= 4) {
        out += digits[(w >> s) & 0xfu];
      }
    }
    reset();
    return out;
  }

 private:
  static uint32_t rotr(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }

  void compress() {
    static const uint32_t k[64] = {0x428a2f98u, 0x71374491u, 0xb5c0fbcfu,
        0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u,
        0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u,
        0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu,
        0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
        0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u,
        0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu,
        0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u,
        0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u,
        0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u, 0x748f82eeu, 0x78a5636fu,
        0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
        0xc67178f2u};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = (static_cast<uint32_t>(block_[4 * i]) << 24) |
          (static_cast<uint32_t>(block_[4 * i + 1]) << 16) |
          (static_cast<uint32_t>(block_[4 * i + 2]) << 8) |
          static_cast<uint32_t>(block_[4 * i + 3]);
    }
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h_[0], b = h_[1], c = h_[2], d = h_[3];
    uint32_t e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t s1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
      const uint32_t ch = (e & f) ^ (~e & g);
      const uint32_t t1 = h + s1 + ch + k[i] + w[i];
      const uint32_t s0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
      const uint32_t mj = (a & b) ^ (a & c) ^ (b & c);
      const uint32_t t2 = s0 + mj;
      h = g; g = f; f = e; e = d + t1;
      d = c; c = b; b = a; a = t1 + t2;
    }
    h_[0] += a; h_[1] += b; h_[2] += c; h_[3] += d;
    h_[4] += e; h_[5] += f; h_[6] += g; h_[7] += h;
  }

  uint32_t h_[8];
  unsigned char block_[64];
  size_t used_;
  uint64_t bits_;
};

inline std::string sha256(const std::string & bytes) {
  Sha256 s;
  s.update(bytes);
  return s.hex();
}

/** Read a whole file in binary; false when it cannot be opened. */
inline bool read_file(const std::string & path, std::string * out) {
  std::ifstream f(path, std::ios::binary);
  if (!f) {
    return false;
  }
  out->assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
  return !f.bad();
}

/** Write a whole file in binary, through a temporary and a rename. */
inline bool write_file(const std::string & path, const std::string & bytes) {
  std::error_code ec;
  const std::filesystem::path p(path);
  if (p.has_parent_path()) {
    std::filesystem::create_directories(p.parent_path(), ec);
  }
  const std::string tmp = path + ".part";
  {
    std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
    if (!f) {
      return false;
    }
    f.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    if (!f) {
      return false;
    }
  }
  std::filesystem::rename(tmp, path, ec);
  return !ec;
}

/** Replace every occurrence of @p from in @p s with @p to. */
inline std::string replace_all(std::string s, const std::string & from,
    const std::string & to) {
  if (from.empty()) {
    return s;
  }
  for (size_t at = s.find(from); at != std::string::npos;
       at = s.find(from, at + to.size())) {
    s.replace(at, from.size(), to);
  }
  return s;
}

/** Which of the three modes this process is in. */
enum class Mode { live, record, replay };

inline const char * env_or_null(const char * name) {
  const char * v = std::getenv(name);
  return (v && v[0] != '\0') ? v : nullptr;
}

inline Mode mode() {
  if (env_or_null("GIMG_ORACLE_REPLAY")) {
    return Mode::replay;
  }
  if (env_or_null("GIMG_ORACLE_RECORD")) {
    return Mode::record;
  }
  return Mode::live;
}

/** The recording directory of the current mode, or "" when live. */
inline std::string store_dir() {
  const char * v = env_or_null(mode() == Mode::replay ? "GIMG_ORACLE_REPLAY"
                                                       : "GIMG_ORACLE_RECORD");
  return v ? std::string(v) : std::string();
}


/** Lexically normal, absolute, '/'-separated form of a path. */
inline std::string normal(const std::string & path) {
  std::error_code ec;
  std::filesystem::path p = std::filesystem::absolute(path, ec);
  if (ec) {
    p = std::filesystem::path(path);
  }
  return p.lexically_normal().generic_string();
}

/** Whether @p s is spelled as an absolute path: "/..." or, on Windows, "C:/...".
 * A relative word ("python3", "-o", a file name a list gives relative to a
 * directory) is never taken for a path, or it would be resolved against
 * whatever directory the test happened to run in. */
inline bool spelled_absolute(const std::string & s) {
  if (!s.empty() && (s[0] == '/' || s[0] == '\\')) {
    return true;
  }
  return s.size() > 2 && std::isalpha(static_cast<unsigned char>(s[0])) &&
      s[1] == ':' && (s[2] == '/' || s[2] == '\\');
}

/** Paths relative to the repository root, written so two trees compare. */
class Rooted {
 public:
  explicit Rooted(const std::string & root)
      : raw_(root), norm_(root.empty() ? std::string() : normal(root)) {
    while (raw_.size() > 1 && raw_.back() == '/') {
      raw_.pop_back();
    }
    while (norm_.size() > 1 && norm_.back() == '/') {
      norm_.pop_back();
    }
  }

  /** "@ROOT@/rel" for a path inside the root, the path itself otherwise. */
  std::string key(const std::string & path) const {
    if (norm_.empty() || !spelled_absolute(path)) {
      return path;
    }
    const std::string n = normal(path);
    if (n == norm_) {
      return "@ROOT@";
    }
    if (n.size() > norm_.size() && n.compare(0, norm_.size(), norm_) == 0 &&
        n[norm_.size()] == '/') {
      return "@ROOT@" + n.substr(norm_.size());
    }
    return path;
  }

  bool inside(const std::string & path) const {
    return key(path).compare(0, 6, "@ROOT@") == 0;
  }

  /** Text as recorded: this root, as the test spells it, becomes @ROOT@. */
  std::string to_recorded(const std::string & text) const {
    return replace_all(text, raw_, "@ROOT@");
  }

  /** Text as replayed: @ROOT@ becomes this run's root. */
  std::string from_recorded(const std::string & text) const {
    return replace_all(text, "@ROOT@", raw_);
  }

 private:
  std::string raw_;
  std::string norm_;
};

/** The tree a run used, as a recording names it. */
struct Tree {
  std::string digest;                         ///< SHA-256 of the manifest
  std::map<std::string, std::string> files;   ///< relative path -> SHA-256
};

/** Whether @p rel (relative to the root, '/'-separated) is outside the digest:
 * the library's sources, what a run writes, and version control. */
inline bool outside_tree(const std::string & rel) {
  static const char * const tops[] = {"build", "src", "include", ".git",
      "tests/out", "tests/data/out"};
  for (const char * t : tops) {
    const size_t n = std::strlen(t);
    if (rel.compare(0, n, t) == 0 && (rel.size() == n || rel[n] == '/')) {
      return true;
    }
  }
  // A directory of these names anywhere: Python's caches, and the version
  // control of a fetched third-party tree, which no reference reads and which
  // a copy of the tree may well leave out.
  for (const char * name : {"__pycache__", ".git"}) {
    const std::string n = name;
    if (rel == n || rel.compare(0, n.size() + 1, n + "/") == 0 ||
        rel.find("/" + n + "/") != std::string::npos ||
        (rel.size() > n.size() && rel.compare(rel.size() - n.size() - 1, n.size() + 1, "/" + n) == 0)) {
      return true;
    }
  }
  return false;
}

inline std::map<std::string, Tree> & tree_cache() {
  static std::map<std::string, Tree> done;
  return done;
}

/** Take the next tree_of() afresh (a test that edits its own tree). */
inline void forget_trees() { tree_cache().clear(); }

/** The digest of the tree under @p root, taken once per process. */
inline const Tree & tree_of(const std::string & root) {
  std::map<std::string, Tree> & done = tree_cache();
  const auto it = done.find(root);
  if (it != done.end()) {
    return it->second;
  }
  Tree t;
  std::error_code ec;
  const std::filesystem::path base(root);
  std::filesystem::recursive_directory_iterator walk(root, ec), end;
  for (; !ec && walk != end; walk.increment(ec)) {
    const std::string rel = std::filesystem::relative(walk->path(), base, ec).generic_string();
    if (outside_tree(rel)) {
      if (walk->is_directory(ec)) {
        walk.disable_recursion_pending();
      }
      continue;
    }
    if (walk->is_regular_file(ec)) {
      std::string bytes;
      t.files[rel] = read_file(walk->path().string(), &bytes) ? sha256(bytes) : "unreadable";
    }
  }
  std::string manifest;
  for (const auto & kv : t.files) {
    manifest += kv.first + "\t" + kv.second + "\n";
  }
  t.digest = sha256(manifest);
  return done[root] = t;
}

inline std::string manifest_text(const Tree & t) {
  std::string out;
  for (const auto & kv : t.files) {
    out += kv.first + "\t" + kv.second + "\n";
  }
  return out;
}

/** The files in which two trees differ, at most @p limit of them named. */
inline std::string tree_difference(const std::string & recorded_manifest,
    const Tree & here, size_t limit = 12) {
  std::map<std::string, std::string> theirs;
  std::istringstream lines(recorded_manifest);
  std::string line;
  while (std::getline(lines, line)) {
    const size_t tab = line.find('\t');
    if (tab != std::string::npos) {
      theirs[line.substr(0, tab)] = line.substr(tab + 1);
    }
  }
  std::string out;
  size_t count = 0;
  auto note = [&](const std::string & what) {
    if (count++ < limit) {
      out += "\n    " + what;
    }
  };
  for (const auto & kv : here.files) {
    const auto t = theirs.find(kv.first);
    if (t == theirs.end()) {
      note(kv.first + ": only in this tree");
    } else if (t->second != kv.second) {
      note(kv.first + ": bytes differ");
    }
  }
  for (const auto & kv : theirs) {
    if (here.files.find(kv.first) == here.files.end()) {
      note(kv.first + ": only in the recorded tree");
    }
  }
  if (count > limit) {
    out += "\n    ... and " + std::to_string(count - limit) + " more";
  }
  return std::to_string(count) + " file(s) differ:" + out;
}

/** Why the recording in the store cannot answer questions about the tree at
 * @p root, or "" when it can. */
inline std::string replay_refusal(const std::string & root) {
  const std::string dir = store_dir();
  std::string recorded;
  if (root.empty()) {
    return "the repository root is not known; set GIMG_IMAGE_ROOT";
  }
  if (!read_file(dir + "/TREE", &recorded)) {
    return "no recording in " + dir + " (no TREE file)";
  }
  while (!recorded.empty() && (recorded.back() == '\n' || recorded.back() == '\r')) {
    recorded.pop_back();
  }
  const Tree & here = tree_of(root);
  if (recorded == here.digest) {
    return std::string();
  }
  std::string manifest;
  read_file(dir + "/TREE-MANIFEST", &manifest);
  return "the recording in " + dir + " was made over tree " + recorded.substr(0, 12) +
      " and this run's tree is " + here.digest.substr(0, 12) + ": " +
      tree_difference(manifest, here);
}

/** Record the tree a recording run used, once; refuse when it has changed
 * since the recording began (a test wrote into the tree). Returns "" or why. */
inline std::string record_tree(const std::string & root) {
  const std::string dir = store_dir();
  const Tree & here = tree_of(root);
  std::string recorded;
  if (read_file(dir + "/TREE", &recorded)) {
    while (!recorded.empty() && (recorded.back() == '\n' || recorded.back() == '\r')) {
      recorded.pop_back();
    }
    if (recorded == here.digest) {
      return std::string();
    }
    std::string manifest;
    read_file(dir + "/TREE-MANIFEST", &manifest);
    const std::string why = "the tree changed during the recording run: " +
        tree_difference(manifest, here);
    write_file(dir + "/TREE-CONFLICT", why + "\n");
    return why;
  }
  write_file(dir + "/TREE-MANIFEST", manifest_text(here));
  write_file(dir + "/TREE", here.digest + "\n");
  return std::string();
}

/** One question to a reference, as oracle_gate::run() is handed it. */
struct Call {
  std::string reference;             ///< a name in tools/oracle/containers/IMAGES
  std::vector<std::string> scratch;  ///< directories the reference writes
  std::vector<std::string> argv;     ///< the command run against the reference
  std::vector<std::string> inputs;   ///< directories (or files) it reads that no
                                     ///< argument or stdin line names as a file
  std::string stdin_path;            ///< fed on standard input, or ""
  std::string stdout_path;           ///< standard output goes here, or "" for ours
  std::string stderr_path;           ///< standard error goes here, or "" to drop it
};

/** Every regular file under @p dir, by '/'-separated path relative to it. */
inline std::vector<std::string> files_under(const std::string & dir) {
  std::vector<std::string> out;
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec)) {
    return out;
  }
  const std::filesystem::path base(dir);
  std::filesystem::recursive_directory_iterator it(dir, ec), end;
  for (; !ec && it != end; it.increment(ec)) {
    if (it->is_regular_file(ec)) {
      out.push_back(std::filesystem::relative(it->path(), base, ec).generic_string());
    }
  }
  std::sort(out.begin(), out.end());
  return out;
}

inline bool is_file(const std::string & path) {
  std::error_code ec;
  return spelled_absolute(path) && std::filesystem::is_regular_file(path, ec);
}

/** The canonical text of a question; its SHA-256 is the key. Inputs that
 * differ are listed one per line so a miss can name them. */
inline std::string request(const Call & c, const Rooted & r) {
  std::ostringstream out;
  out << "reference " << c.reference << "\n";
  for (const std::string & s : c.scratch) {
    out << "scratch " << r.key(s) << "\n";
  }
  std::vector<std::string> named;
  for (const std::string & a : c.argv) {
    out << "arg " << r.key(a) << "\n";
    if (is_file(a) && r.inside(a)) {
      named.push_back(a);
    }
  }
  if (!c.stdin_path.empty()) {
    std::string in;
    if (!read_file(c.stdin_path, &in)) {
      out << "stdin unreadable " << r.key(c.stdin_path) << "\n";
    } else {
      std::string norm;
      std::istringstream lines(in);
      std::string line;
      while (std::getline(lines, line)) {
        const std::string k = r.key(line);
        norm += k + "\n";
        if (is_file(line) && r.inside(line)) {
          named.push_back(line);
        }
      }
      out << "stdin " << sha256(norm) << "\n";
    }
  }
  for (const std::string & d : c.inputs) {
    if (is_file(d)) {
      named.push_back(d);
      continue;
    }
    const std::vector<std::string> under = files_under(d);
    out << "input-dir " << r.key(d) << " " << under.size() << "\n";
    for (const std::string & rel : under) {
      named.push_back(d + "/" + rel);
    }
  }
  std::map<std::string, std::string> hashed;
  for (const std::string & f : named) {
    std::string bytes;
    hashed[r.key(f)] = read_file(f, &bytes) ? sha256(bytes) : "unreadable";
  }
  for (const auto & kv : hashed) {
    out << "input " << kv.first << " " << kv.second << "\n";
  }
  return out.str();
}

/** Every file under the scratch directories with its size and time, for
 * finding what a reference changed. */
struct Snapshot {
  std::map<std::string, std::pair<uintmax_t, std::filesystem::file_time_type>> files;
};

inline Snapshot snapshot(const std::vector<std::string> & scratch,
    const std::vector<std::string> & skip) {
  Snapshot s;
  std::error_code ec;
  for (size_t i = 0; i < scratch.size(); ++i) {
    for (const std::string & rel : files_under(scratch[i])) {
      const std::string full = scratch[i] + "/" + rel;
      bool skipped = false;
      for (const std::string & k : skip) {
        if (!k.empty() && normal(k) == normal(full)) {
          skipped = true;
        }
      }
      if (skipped) {
        continue;
      }
      const uintmax_t size = std::filesystem::file_size(full, ec);
      const auto when = std::filesystem::last_write_time(full, ec);
      s.files[std::to_string(i) + "\t" + rel] = {size, when};
    }
  }
  return s;
}

/** Keep @p bytes under the store's blobs/ and return its name. */
inline std::string put_blob(const std::string & dir, const std::string & bytes) {
  const std::string name = sha256(bytes);
  const std::string path = dir + "/blobs/" + name;
  if (!is_file(path)) {
    write_file(path, bytes);
  }
  return name;
}

inline bool get_blob(const std::string & dir, const std::string & name,
    std::string * bytes) {
  return read_file(dir + "/blobs/" + name, bytes) && sha256(*bytes) == name;
}

/**
 * Keep the answer to @p c. @p before is the snapshot taken before the
 * reference ran; @p out and @p err are what it printed, as this run's text.
 */
inline void record(const Call & c, const Rooted & r, const std::string & req,
    int status, const std::string & out, const std::string & err,
    const Snapshot & before) {
  const std::string dir = store_dir();
  const std::string key = sha256(req);
  std::ostringstream a;
  a << "status " << status << "\n";
  a << "stdout " << put_blob(dir, r.to_recorded(out)) << "\n";
  a << "stderr " << put_blob(dir, r.to_recorded(err)) << "\n";
  const Snapshot after = snapshot(c.scratch, {c.stdout_path, c.stderr_path});
  for (const auto & kv : after.files) {
    const auto was = before.files.find(kv.first);
    if (was != before.files.end() && was->second == kv.second) {
      continue;
    }
    const size_t tab = kv.first.find('\t');
    const std::string rel = kv.first.substr(tab + 1);
    const size_t index = static_cast<size_t>(std::stoul(kv.first.substr(0, tab)));
    std::string bytes;
    if (!read_file(c.scratch[index] + "/" + rel, &bytes)) {
      continue;
    }
    a << "file " << kv.first << "\t" << put_blob(dir, bytes) << "\n";
  }
  for (const auto & kv : before.files) {
    if (after.files.find(kv.first) == after.files.end()) {
      a << "gone " << kv.first << "\n";
    }
  }
  write_file(dir + "/answers/" + key + ".req", req);
  write_file(dir + "/answers/" + key, a.str());
}

/** What a replayed question came back with. */
struct Replayed {
  bool found = false;
  int status = -1;
  std::string out;
  std::string err;
  std::string why;  ///< when not found: which question, and what differed
};

/** Lines of the form "input PATH HASH" in a request, by PATH. */
inline std::map<std::string, std::string> inputs_of(const std::string & req) {
  std::map<std::string, std::string> out;
  std::istringstream lines(req);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.compare(0, 6, "input ") == 0) {
      const size_t sp = line.rfind(' ');
      out[line.substr(6, sp - 6)] = line.substr(sp + 1);
    }
  }
  return out;
}

/** Everything in a request but its input hashes: the question's shape. */
inline std::string shape_of(const std::string & req) {
  std::string out;
  std::istringstream lines(req);
  std::string line;
  while (std::getline(lines, line)) {
    if (line.compare(0, 6, "input ") != 0) {
      out += line + "\n";
    }
  }
  return out;
}

/** Name what makes @p req different from the recorded questions of the same
 * shape, so a miss says which bytes the two runs disagreed about. */
inline std::string explain_miss(const std::string & dir, const std::string & req) {
  const std::string shape = shape_of(req);
  const std::map<std::string, std::string> mine = inputs_of(req);
  std::string best;
  size_t best_count = static_cast<size_t>(-1);
  std::error_code ec;
  std::filesystem::directory_iterator it(dir + "/answers", ec), end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::string p = it->path().generic_string();
    if (p.size() < 4 || p.compare(p.size() - 4, 4, ".req") != 0) {
      continue;
    }
    std::string other;
    if (!read_file(p, &other) || shape_of(other) != shape) {
      continue;
    }
    const std::map<std::string, std::string> theirs = inputs_of(other);
    std::string diff;
    size_t count = 0;
    for (const auto & kv : mine) {
      const auto t = theirs.find(kv.first);
      if (t == theirs.end()) {
        diff += "\n    " + kv.first + ": not an input of the recorded question";
        ++count;
      } else if (t->second != kv.second) {
        diff += "\n    " + kv.first + ": bytes differ from the recorded run's";
        ++count;
      }
    }
    for (const auto & kv : theirs) {
      if (mine.find(kv.first) == mine.end()) {
        diff += "\n    " + kv.first + ": an input of the recorded question, not of this one";
        ++count;
      }
    }
    if (count < best_count) {
      best_count = count;
      best = diff;
    }
  }
  if (best_count == static_cast<size_t>(-1)) {
    return "nothing of that shape was recorded (the recording run never asked "
           "this reference this question)";
  }
  return "the recording run asked the same question about other bytes:" + best;
}

/** Answer @p c from the recording, writing the files it changed. */
inline Replayed replay(const Call & c, const Rooted & r, const std::string & req) {
  Replayed got;
  const std::string dir = store_dir();
  const std::string key = sha256(req);
  std::string meta;
  if (!read_file(dir + "/answers/" + key, &meta)) {
    got.why = "no recorded answer to this question of " + c.reference + " (key " +
        key + "): " + explain_miss(dir, req);
    const char * misses = env_or_null("GIMG_ORACLE_MISSES");
    if (misses) {
      write_file(std::string(misses) + "/" + key + ".req", req);
    }
    return got;
  }
  std::istringstream lines(meta);
  std::string line;
  while (std::getline(lines, line)) {
    const size_t sp = line.find(' ');
    const std::string what = line.substr(0, sp);
    const std::string rest = sp == std::string::npos ? std::string() : line.substr(sp + 1);
    std::string bytes;
    if (what == "status") {
      got.status = std::stoi(rest);
    } else if (what == "stdout" || what == "stderr") {
      if (!get_blob(dir, rest, &bytes)) {
        got.why = "the recording's blob " + rest + " is missing or damaged";
        return got;
      }
      (what == "stdout" ? got.out : got.err) = r.from_recorded(bytes);
    } else if (what == "file" || what == "gone") {
      const size_t t1 = rest.find('\t');
      const size_t index = static_cast<size_t>(std::stoul(rest.substr(0, t1)));
      if (index >= c.scratch.size()) {
        got.why = "the recording names a scratch directory this question does not have";
        return got;
      }
      if (what == "gone") {
        std::error_code ec;
        std::filesystem::remove(c.scratch[index] + "/" + rest.substr(t1 + 1), ec);
        continue;
      }
      const size_t t2 = rest.find('\t', t1 + 1);
      const std::string rel = rest.substr(t1 + 1, t2 - t1 - 1);
      if (!get_blob(dir, rest.substr(t2 + 1), &bytes) ||
          !write_file(c.scratch[index] + "/" + rel, bytes)) {
        got.why = "could not write the recorded " + rel;
        return got;
      }
    }
  }
  got.found = true;
  return got;
}

}  // namespace oracle_answers

#endif  // GIMG_TESTS_ORACLE_ANSWERS_H
