/**
 * @file
 *
 * Unit tests for GIMG_Stream (memory stream: read, peek, skip, seek, tell).
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ghoti.io/image/stream.h>
#include <gtest/gtest.h>
#include <vector>

#include "../failing_allocator.h"

TEST(StreamMemory, CreateAndRead) {
  const unsigned char data[] = {1, 2, 3, 4, 5};
  GIMG_Stream * s = nullptr;
  GIMG_Result r = gimg_stream_create_memory(data, sizeof(data), &s);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(s, nullptr);
  unsigned char buf[3];
  size_t n = 0;
  r = gimg_stream_read(s, buf, 3, &n);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(n, 3u);
  EXPECT_EQ(buf[0], 1);
  EXPECT_EQ(buf[1], 2);
  EXPECT_EQ(buf[2], 3);
  EXPECT_EQ(gimg_stream_tell(s), 3u);
  gimg_stream_destroy(s);
}

TEST(StreamMemory, PeekDoesNotConsume) {
  const unsigned char data[] = {10, 20};
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(data, 2, &s), GIMG_OK);
  unsigned char buf[2];
  size_t avail = 0;
  GIMG_Result r = gimg_stream_peek(s, buf, 2, &avail);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(avail, 2u);
  EXPECT_EQ(buf[0], 10);
  EXPECT_EQ(buf[1], 20);
  EXPECT_EQ(gimg_stream_tell(s), 0u);
  r = gimg_stream_read(s, buf, 1, &avail);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(gimg_stream_tell(s), 1u);
  gimg_stream_destroy(s);
}

TEST(StreamMemory, Skip) {
  const unsigned char data[] = {1, 2, 3, 4};
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(data, 4, &s), GIMG_OK);
  size_t skipped = 0;
  GIMG_Result r = gimg_stream_skip(s, 2, &skipped);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(skipped, 2u);
  EXPECT_EQ(gimg_stream_tell(s), 2u);
  unsigned char b;
  size_t n;
  r = gimg_stream_read(s, &b, 1, &n);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(b, 3);
  gimg_stream_destroy(s);
}

TEST(StreamMemory, SeekAndTell) {
  const unsigned char data[] = {1, 2, 3};
  GIMG_Stream * s = nullptr;
  EXPECT_EQ(gimg_stream_create_memory(data, 3, &s), GIMG_OK);
  GIMG_Result r = gimg_stream_seek(s, 2);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(gimg_stream_tell(s), 2u);
  EXPECT_EQ(gimg_stream_size(s), 3u);
  unsigned char b;
  size_t n;
  r = gimg_stream_read(s, &b, 1, &n);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(b, 3);
  gimg_stream_destroy(s);
}

TEST(StreamMemory, ANonSeekableStreamDoesNotKnowWhereItsEndIs) {
  // The length passed to the constructor is what the test harness happens to
  // have; a caller reading from a pipe has none to pass. A stream that
  // answered one anyway would let a decoder measure a file it cannot measure,
  // and the two BMP guards that exist for exactly that case - RLE and the
  // bitmap array, both of which need a length they cannot compute - would be
  // unreachable from any input.
  const unsigned char data[] = {1, 2, 3};
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_no_seek(data, sizeof(data), &s),
      GIMG_OK);
  EXPECT_EQ(gimg_stream_size(s), GIMG_STREAM_SIZE_UNKNOWN);
  EXPECT_EQ(gimg_stream_tell(s), (size_t)-1);
  EXPECT_EQ(gimg_stream_seek(s, 0u), GIMG_ERR_UNSUPPORTED);
  // Reading still works; it is the measuring that does not.
  unsigned char b = 0;
  size_t n = 0;
  EXPECT_EQ(gimg_stream_read(s, &b, 1u, &n), GIMG_OK);
  EXPECT_EQ(n, 1u);
  EXPECT_EQ(b, 1);
  gimg_stream_destroy(s);

  // A seekable stream of no bytes answers zero, which is a length. Zero and
  // "not known" are different answers and callers must not conflate them.
  GIMG_Stream * empty = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(data, 0u, &empty), GIMG_OK);
  EXPECT_EQ(gimg_stream_size(empty), 0u);
  gimg_stream_destroy(empty);

  EXPECT_EQ(gimg_stream_size(nullptr), GIMG_STREAM_SIZE_UNKNOWN);
}

TEST(StreamMemory, LimitsDefault) {
  GIMG_Limits lim = GIMG_LIMITS_INIT;
  gimg_limits_default(&lim);
  EXPECT_EQ(lim.max_decoded_pixels, 0u);
  EXPECT_EQ(lim.max_frame_count, 0u);
}

// A stream that has failed stays failed, and every call says so.
//
// GIMG_Stream keeps the first error it hit and each entry point checks it
// before doing anything - which is what stops a caller that ignores one
// return value from going on to read whatever happens to be in the buffer.
// Five of those checks had never run: nothing in the suite ever called a
// stream again after a failure, so every one of them was untested.
//
// A seek past the end is the cheapest way in, and it is also the only thing
// that sets the error without an allocator having to fail.
TEST(StreamMemory, AFailedStreamStaysFailedAndReportsNothingRead) {
  const unsigned char data[] = {1, 2, 3, 4, 5};
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory(data, sizeof(data), &s), GIMG_OK);

  // Control: before the failure every one of these works.
  unsigned char buf[3] = {0, 0, 0};
  size_t n = 99;
  ASSERT_EQ(gimg_stream_read(s, buf, 3, &n), GIMG_OK);
  ASSERT_EQ(n, 3u);
  ASSERT_EQ(gimg_stream_seek(s, 0), GIMG_OK);
  ASSERT_EQ(gimg_stream_peek(s, buf, 3, &n), GIMG_OK);
  ASSERT_EQ(n, 3u);
  ASSERT_EQ(gimg_stream_skip(s, 1, &n), GIMG_OK);
  ASSERT_EQ(n, 1u);
  ASSERT_EQ(gimg_stream_error(s), GIMG_OK);

  // Seeking past the end is an I/O error, and it sticks.
  ASSERT_EQ(gimg_stream_seek(s, sizeof(data) + 1u), GIMG_ERR_IO);
  ASSERT_EQ(gimg_stream_error(s), GIMG_ERR_IO)
      << "the error must be remembered, not just returned once";

  // Now every entry point reports it, and reports nothing transferred.
  n = 99;
  EXPECT_EQ(gimg_stream_read(s, buf, 3, &n), GIMG_ERR_IO);
  EXPECT_EQ(n, 0u) << "a failed read must not claim to have read anything";
  EXPECT_EQ(gimg_stream_read_exact(s, buf, 3), GIMG_ERR_IO);
  n = 99;
  EXPECT_EQ(gimg_stream_peek(s, buf, 3, &n), GIMG_ERR_IO);
  EXPECT_EQ(n, 0u);
  n = 99;
  EXPECT_EQ(gimg_stream_skip(s, 1, &n), GIMG_ERR_IO);
  EXPECT_EQ(n, 0u);
  EXPECT_EQ(gimg_stream_error(s), GIMG_ERR_IO) << "and it is still set";

  // Seeking somewhere legal does not clear it: there is no way to un-fail a
  // stream, which is the point of keeping the error at all.
  EXPECT_EQ(gimg_stream_seek(s, 0), GIMG_OK);
  EXPECT_EQ(gimg_stream_error(s), GIMG_ERR_IO);
  n = 99;
  EXPECT_EQ(gimg_stream_read(s, buf, 3, &n), GIMG_ERR_IO);
  EXPECT_EQ(n, 0u);

  gimg_stream_destroy(s);
}

// The same for an output stream, where writing is what a caller does next.
TEST(StreamMemory, AFailedOutputStreamRefusesToWrite) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);

  size_t n = 99;
  const unsigned char payload[] = {7, 8, 9};
  ASSERT_EQ(gimg_stream_write(s, payload, sizeof(payload), &n), GIMG_OK);
  ASSERT_EQ(n, 3u);

  // Writing nothing is not an error and writes nothing.  It is answered
  // before the buffer is even looked at, so a NULL buffer with a size of zero
  // is fine as well - which is what a caller passing an empty vector's data()
  // hands over.
  n = 99;
  EXPECT_EQ(gimg_stream_write(s, payload, 0, &n), GIMG_OK);
  EXPECT_EQ(n, 0u);
  n = 99;
  EXPECT_EQ(gimg_stream_write(s, nullptr, 0, &n), GIMG_OK);
  EXPECT_EQ(n, 0u);
  // What an output stream has written is what gimg_stream_output_buffer
  // reports, and what gimg_stream_size() answers.
  const void * written = nullptr;
  size_t written_size = 99;
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &written, &written_size));
  EXPECT_EQ(written_size, 3u) << "none of that changed the contents";
  EXPECT_EQ(gimg_stream_size(s), 3u);

  // Reading an output stream is the caller's mistake, GIMG_ERR_INVALID. It
  // answered an empty read until 2026-11, which told a reader handed the
  // wrong stream that the file was short; and a peek answered with the bytes
  // between the write position and the buffer's capacity, which nothing had
  // written.
  unsigned char buf[3] = {0, 0, 0};
  n = 99;
  EXPECT_EQ(gimg_stream_read(s, buf, 3, &n), GIMG_ERR_INVALID);
  EXPECT_EQ(n, 0u);
  n = 99;
  EXPECT_EQ(gimg_stream_peek(s, buf, 3, &n), GIMG_ERR_INVALID);
  EXPECT_EQ(n, 0u);
  EXPECT_EQ(gimg_stream_error(s), GIMG_OK) << "a refused call stores nothing";

  // A write that would end past SIZE_MAX cannot be held, and fails the
  // stream. (Until 2026-11 the cheap way in was a seek past the buffer's
  // capacity, which an output stream now takes as a file does.)
  ASSERT_EQ(gimg_stream_seek(s, (size_t)-1 - 1u), GIMG_OK);
  n = 99;
  ASSERT_EQ(gimg_stream_write(s, payload, sizeof(payload), &n), GIMG_ERR_OOM);
  EXPECT_EQ(n, 0u);
  ASSERT_EQ(gimg_stream_error(s), GIMG_ERR_OOM);

  ASSERT_EQ(gimg_stream_seek(s, 3u), GIMG_OK);
  n = 99;
  EXPECT_EQ(gimg_stream_write(s, payload, sizeof(payload), &n), GIMG_ERR_OOM);
  EXPECT_EQ(n, 0u) << "a failed write must not claim to have written anything";
  ASSERT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &written, &written_size));
  EXPECT_EQ(written_size, 3u)
      << "and it must not have written anything either";
  EXPECT_EQ(gimg_stream_size(s), 3u);

  gimg_stream_destroy(s);
}

namespace {

/** Every block it hands out is filled with 0xA5, so a byte nothing wrote
 * shows as one; a growth moves to a fresh poisoned block. Each block carries
 * its size in front of it, so a growth copies only what the old block held. */
constexpr size_t kPoisonHeader = 16u;
void * poison_malloc(void *, size_t n) {
  unsigned char * p = static_cast<unsigned char *>(malloc(kPoisonHeader + n));
  if (!p) {
    return nullptr;
  }
  memcpy(p, &n, sizeof n);
  memset(p + kPoisonHeader, 0xA5, n);
  return p + kPoisonHeader;
}
void poison_free(void *, void * p) {
  if (p) {
    free(static_cast<unsigned char *>(p) - kPoisonHeader);
  }
}
void * poison_calloc(void *, size_t n, size_t size) {
  if (size != 0u && n > (size_t)-1 / size) {
    return nullptr;
  }
  void * p = poison_malloc(nullptr, n * size);
  if (p) {
    memset(p, 0, n * size);
  }
  return p;
}
void * poison_realloc(void *, void * p, size_t n) {
  void * q = poison_malloc(nullptr, n);
  if (q && p) {
    size_t had = 0;
    memcpy(&had, static_cast<unsigned char *>(p) - kPoisonHeader, sizeof had);
    memcpy(q, p, had < n ? had : n);
  }
  if (q) {
    poison_free(nullptr, p);
  }
  return q;
}

GIMG_Allocator poison_allocator() {
  GIMG_Allocator a{};
  a.malloc_fn = poison_malloc;
  a.calloc_fn = poison_calloc;
  a.realloc_fn = poison_realloc;
  a.free_fn = poison_free;
  return a;
}

std::vector<uint8_t> contents(const GIMG_Stream * s) {
  const void * data = nullptr;
  size_t size = 0;
  EXPECT_EQ(GIMG_OK, gimg_stream_output_buffer(s, &data, &size));
  const uint8_t * p = static_cast<const uint8_t *>(data);
  return p ? std::vector<uint8_t>(p, p + size) : std::vector<uint8_t>();
}

void put(GIMG_Stream * s, const char * text) {
  size_t n = 0;
  ASSERT_EQ(gimg_stream_write(s, text, strlen(text), &n), GIMG_OK);
  ASSERT_EQ(n, strlen(text));
}

/** The writes every stream kind below is put through: two, a seek past the
 * end and a write there, a seek back and a patch, and a seek past the end with
 * no write after it. */
void write_with_a_gap_and_a_patch(GIMG_Stream * s) {
  put(s, "AB");
  ASSERT_EQ(gimg_stream_seek(s, 10u), GIMG_OK);
  EXPECT_EQ(gimg_stream_tell(s), 10u);
  put(s, "C");
  ASSERT_EQ(gimg_stream_seek(s, 1u), GIMG_OK);
  put(s, "x");
  ASSERT_EQ(gimg_stream_seek(s, 40u), GIMG_OK);
}

const std::vector<uint8_t> kGapAndPatch = {
    'A', 'x', 0, 0, 0, 0, 0, 0, 0, 0, 'C'};

} // namespace

// gimg_stream_size() of an output stream is what it holds. Until 2026-11 it
// was the capacity of the buffer behind it: 4096 after one byte.
TEST(StreamOutput, SizeIsTheHighWaterMarkOfTheWrites) {
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output(&s), GIMG_OK);
  EXPECT_EQ(gimg_stream_size(s), 0u);
  put(s, "A");
  EXPECT_EQ(gimg_stream_size(s), 1u);
  put(s, "BCD");
  EXPECT_EQ(gimg_stream_size(s), 4u);
  EXPECT_EQ(gimg_stream_tell(s), 4u);
  // Back to the start: the size stays, and so does what output_buffer hands
  // back (until 2026-11 it was the write position, so this cut the file to
  // nothing).
  ASSERT_EQ(gimg_stream_seek(s, 0u), GIMG_OK);
  EXPECT_EQ(gimg_stream_size(s), 4u);
  EXPECT_EQ(contents(s), (std::vector<uint8_t>{'A', 'B', 'C', 'D'}));
  // Past the end with no write: the size is unchanged, as a file's is.
  ASSERT_EQ(gimg_stream_seek(s, 9000u), GIMG_OK);
  EXPECT_EQ(gimg_stream_tell(s), 9000u);
  EXPECT_EQ(gimg_stream_size(s), 4u);
  EXPECT_EQ(contents(s).size(), 4u);
  gimg_stream_destroy(s);
}

// A gap left by a write past the end reads as zeros, as a file's does. Until
// 2026-11 it held whatever the buffer did, and a seek past the buffer's
// capacity - a number the caller cannot see - was an error while one short of
// it was not. The allocator poisons every block, so a byte nothing wrote
// shows.
TEST(StreamOutput, AGapPastTheEndReadsAsZeros) {
  GIMG_Allocator a = poison_allocator();
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_memory_output_with_allocator(&a, &s), GIMG_OK);
  write_with_a_gap_and_a_patch(s);
  EXPECT_EQ(gimg_stream_size(s), kGapAndPatch.size());
  EXPECT_EQ(contents(s), kGapAndPatch);

  // A gap that crosses a growth of the buffer, which starts at 4096 bytes.
  ASSERT_EQ(gimg_stream_seek(s, 5000u), GIMG_OK);
  put(s, "D");
  EXPECT_EQ(gimg_stream_size(s), 5001u);
  const std::vector<uint8_t> got = contents(s);
  ASSERT_EQ(got.size(), 5001u);
  EXPECT_TRUE(std::equal(kGapAndPatch.begin(), kGapAndPatch.end(), got.begin()));
  size_t nonzero = 0;
  for (size_t i = kGapAndPatch.size(); i < 5000u; i++) {
    nonzero += got[i] != 0u;
  }
  EXPECT_EQ(nonzero, 0u) << "every byte of the gap is zero";
  EXPECT_EQ(got[5000], 'D');
  gimg_stream_destroy(s);
}

// A zero-filled gap is taken through the stream's allocator like any growth,
// and a refusal leaves the stream holding what it held, failed, with nothing
// leaked.
TEST(StreamOutput, AGapUnderEveryAllocationFailureLeaksNothing) {
  bool completed = false;
  for (long fail_at = 1; fail_at < 20 && !completed; fail_at++) {
    SCOPED_TRACE(fail_at);
    gimg_test::Failing f;
    gimg_test::init(f);
    f.fail_at = fail_at;
    GIMG_Stream * s = nullptr;
    GIMG_Result r = gimg_stream_create_memory_output_with_allocator(&f.a, &s);
    if (r != GIMG_OK) {
      EXPECT_EQ(r, GIMG_ERR_OOM);
      EXPECT_EQ(f.outstanding, 0);
      continue;
    }
    size_t n = 0;
    const char ab[] = "AB";
    r = gimg_stream_write(s, ab, 2u, &n);
    size_t held = r == GIMG_OK ? 2u : 0u;
    if (r == GIMG_OK) {
      ASSERT_EQ(gimg_stream_seek(s, 6000u), GIMG_OK);
      r = gimg_stream_write(s, ab, 1u, &n);
      if (r == GIMG_OK) {
        held = 6001u;
        completed = true;
      }
    }
    if (r != GIMG_OK) {
      EXPECT_EQ(r, GIMG_ERR_OOM);
      EXPECT_EQ(gimg_stream_error(s), GIMG_ERR_OOM);
    }
    EXPECT_EQ(gimg_stream_size(s), held);
    EXPECT_EQ(contents(s).size(), held);
    gimg_stream_destroy(s);
    EXPECT_EQ(f.outstanding, 0);
  }
  EXPECT_TRUE(completed) << "the sweep reached a run with no failure";
}

namespace {

GIMG_Result file_write(void * ctx, const void * b, size_t n, size_t * out) {
  *out = fwrite(b, 1, n, static_cast<FILE *>(ctx));
  return *out == n ? GIMG_OK : GIMG_ERR_IO;
}
GIMG_Result file_seek(void * ctx, size_t offset) {
  return fseek(static_cast<FILE *>(ctx), (long)offset, SEEK_SET) == 0
      ? GIMG_OK
      : GIMG_ERR_IO;
}
size_t file_size(void * ctx) {
  FILE * f = static_cast<FILE *>(ctx);
  const long here = ftell(f);
  if (here < 0 || fseek(f, 0, SEEK_END) != 0) {
    return GIMG_STREAM_SIZE_UNKNOWN;
  }
  const long end = ftell(f);
  if (fseek(f, here, SEEK_SET) != 0 || end < 0) {
    return GIMG_STREAM_SIZE_UNKNOWN;
  }
  return (size_t)end;
}

} // namespace

// Every other kind of stream against the same rules. A sink of the caller's
// over a POSIX file - the file kind, since this library opens none itself -
// gets its size and its gaps from the file, and agrees with the memory output
// stream byte for byte. One with no size callback does not know its size.
// output_buffer refuses either with GIMG_ERR_INVALID, writing nothing: the
// bytes are the caller's, not in a buffer of the library's (until 2026-11 it
// answered the byte count with a NULL buffer, then NULL and 0). An input memory stream's size is the length it
// was given, a seek to its end reads nothing, and one past its end names
// bytes it does not hold.
TEST(StreamOutput, EveryStreamKindFollowsTheSameRules) {
  FILE * file = tmpfile();
  ASSERT_NE(file, nullptr);
  GIMG_Stream_Callbacks cb = GIMG_STREAM_CALLBACKS_INIT;
  cb.write = file_write;
  cb.seek = file_seek;
  cb.size = file_size;
  cb.ctx = file;
  GIMG_Stream * s = nullptr;
  ASSERT_EQ(gimg_stream_create_callbacks(&cb, &s), GIMG_OK);
  write_with_a_gap_and_a_patch(s);
  EXPECT_EQ(gimg_stream_size(s), kGapAndPatch.size());
  EXPECT_EQ(gimg_stream_tell(s), 40u);
  const void * data = (const void *)0x1;
  size_t size = 99;
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_stream_output_buffer(s, &data, &size));
  EXPECT_EQ(data, (const void *)0x1);
  EXPECT_EQ(size, 99u);
  gimg_stream_destroy(s);
  ASSERT_EQ(fflush(file), 0);
  ASSERT_EQ(fseek(file, 0, SEEK_SET), 0);
  std::vector<uint8_t> on_disk(64);
  on_disk.resize(fread(on_disk.data(), 1, on_disk.size(), file));
  fclose(file);
  EXPECT_EQ(on_disk, kGapAndPatch);

  cb.size = nullptr;
  cb.seek = nullptr;
  file = tmpfile();
  ASSERT_NE(file, nullptr);
  cb.ctx = file;
  ASSERT_EQ(gimg_stream_create_callbacks(&cb, &s), GIMG_OK);
  put(s, "AB");
  EXPECT_EQ(gimg_stream_size(s), GIMG_STREAM_SIZE_UNKNOWN);
  EXPECT_EQ(gimg_stream_seek(s, 10u), GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(GIMG_ERR_INVALID, gimg_stream_output_buffer(s, &data, &size));
  EXPECT_EQ(size, 99u);
  gimg_stream_destroy(s);
  fclose(file);

  const unsigned char in[] = {1, 2, 3};
  ASSERT_EQ(gimg_stream_create_memory(in, sizeof in, &s), GIMG_OK);
  EXPECT_EQ(gimg_stream_size(s), 3u);
  ASSERT_EQ(gimg_stream_seek(s, 3u), GIMG_OK);
  unsigned char b = 0;
  size_t n = 99;
  EXPECT_EQ(gimg_stream_read(s, &b, 1u, &n), GIMG_OK);
  EXPECT_EQ(n, 0u) << "the end reads nothing";
  EXPECT_EQ(gimg_stream_size(s), 3u);
  EXPECT_EQ(gimg_stream_seek(s, 4u), GIMG_ERR_IO);
  gimg_stream_destroy(s);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
