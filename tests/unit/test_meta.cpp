/**
 * @file
 *
 * Unit tests for metadata common and raw.
 *
 * Copyright 2026 by Corey Pennycuff
 */

#include <cstdint>
#include <cstring>
#include <ghoti.io/image/meta.h>
#include <gtest/gtest.h>
#include <string>

TEST(MetaCommon, CreateSetGetOrientation) {
  GIMG_Meta_Common * m = nullptr;
  GIMG_Result r = gimg_meta_common_create(&m);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(gimg_meta_common_orientation(m), GIMG_ORIENTATION_UNKNOWN);
  ASSERT_EQ(GIMG_OK,
      gimg_meta_common_set_orientation(m, GIMG_ORIENTATION_ROTATE_90_CW));
  EXPECT_EQ(gimg_meta_common_orientation(m), GIMG_ORIENTATION_ROTATE_90_CW);
  gimg_meta_common_destroy(m);
}

TEST(MetaCommon, SetGetDpi) {
  GIMG_Meta_Common * m = nullptr;
  EXPECT_EQ(gimg_meta_common_create(&m), GIMG_OK);
  ASSERT_EQ(GIMG_OK, gimg_meta_common_set_dpi(m, 300, 150));
  uint32_t x = 0, y = 0;
  ASSERT_EQ(GIMG_OK, gimg_meta_common_dpi(m, &x, &y));
  EXPECT_EQ(x, 300u);
  EXPECT_EQ(y, 150u);
  gimg_meta_common_destroy(m);
}

TEST(MetaCommon, SetGetDescription) {
  GIMG_Meta_Common * m = nullptr;
  GIMG_Result r = gimg_meta_common_create(&m);
  ASSERT_EQ(r, GIMG_OK);
  ASSERT_NE(m, nullptr);
  EXPECT_EQ(gimg_meta_common_description(m), nullptr);
  r = gimg_meta_common_set_description(m, "Hello");
  ASSERT_EQ(r, GIMG_OK);
  const char * desc = gimg_meta_common_description(m);
  ASSERT_NE(desc, nullptr);
  EXPECT_STREQ(desc, "Hello");
  r = gimg_meta_common_set_description(m, nullptr);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(gimg_meta_common_description(m), nullptr);
  gimg_meta_common_destroy(m);
}

TEST(MetaRaw, AttachAndGet) {
  GIMG_Meta_Raw * raw = nullptr;
  GIMG_Result r = gimg_meta_raw_create(&raw);
  ASSERT_EQ(r, GIMG_OK);
  const unsigned char data[] = {1, 2, 3};
  r = gimg_meta_raw_attach(raw, "fmt", 42, data, sizeof(data));
  ASSERT_EQ(r, GIMG_OK);
  size_t size = 0;
  r = gimg_meta_raw_get(raw, "fmt", 42, nullptr, &size);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(size, 3u);
  unsigned char buf[4];
  size = sizeof(buf);
  r = gimg_meta_raw_get(raw, "fmt", 42, buf, &size);
  ASSERT_EQ(r, GIMG_OK);
  EXPECT_EQ(size, 3u);
  EXPECT_EQ(buf[0], 1);
  EXPECT_EQ(buf[1], 2);
  EXPECT_EQ(buf[2], 3);
  gimg_meta_raw_destroy(raw);
}

TEST(MetaRaw, GetNotFound) {
  GIMG_Meta_Raw * raw = nullptr;
  EXPECT_EQ(gimg_meta_raw_create(&raw), GIMG_OK);
  size_t size = 0;
  GIMG_Result r = gimg_meta_raw_get(raw, "x", 1, nullptr, &size);
  EXPECT_EQ(r, GIMG_ERR_UNSUPPORTED);
  gimg_meta_raw_destroy(raw);
}

/**
 * Every block of one id is reachable: a file may hold several segments of
 * one kind (a JPEG's JFXX segments, each with a thumbnail), and until
 * 2026-11-30 gimg_meta_raw_get() was the only way in, answering the first.
 * Blocks of another tag or another format id between them are not counted,
 * and index 0 is what gimg_meta_raw_get() answers.
 */
TEST(MetaRaw, CountAndGetAtReachEveryBlockOfAnId) {
  GIMG_Meta_Raw * raw = nullptr;
  ASSERT_EQ(gimg_meta_raw_create(&raw), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "fmt", 7, "one", 3), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "fmt", 8, "other tag", 9), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "oth", 7, "other format", 12), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "fmt", 7, "second", 6), GIMG_OK);
  ASSERT_EQ(gimg_meta_raw_attach(raw, "fmt", 7, nullptr, 0), GIMG_OK);
  EXPECT_EQ(gimg_meta_raw_count(raw, "fmt", 7), 3u);
  EXPECT_EQ(gimg_meta_raw_count(raw, "fmt", 8), 1u);
  EXPECT_EQ(gimg_meta_raw_count(raw, "oth", 7), 1u);
  EXPECT_EQ(gimg_meta_raw_count(raw, "fmt", 9), 0u);
  EXPECT_EQ(gimg_meta_raw_count(nullptr, "fmt", 7), 0u);
  EXPECT_EQ(gimg_meta_raw_count(raw, nullptr, 7), 0u);

  const char * want[] = {"one", "second", ""};
  for (size_t i = 0; i < 3; i++) {
    size_t n = 0;
    ASSERT_EQ(gimg_meta_raw_get_at(raw, "fmt", 7, i, nullptr, &n), GIMG_OK) << i;
    EXPECT_EQ(n, std::strlen(want[i])) << i;
    char buf[16] = {0};
    n = sizeof(buf);
    ASSERT_EQ(gimg_meta_raw_get_at(raw, "fmt", 7, i, buf, &n), GIMG_OK) << i;
    EXPECT_EQ(std::string(buf, n), want[i]) << i;
  }
  size_t n = 0;
  EXPECT_EQ(gimg_meta_raw_get_at(raw, "fmt", 7, 3, nullptr, &n),
      GIMG_ERR_UNSUPPORTED);
  EXPECT_EQ(gimg_meta_raw_get_at(raw, "fmt", 7, SIZE_MAX, nullptr, &n),
      GIMG_ERR_UNSUPPORTED);
  // A buffer too small for the block at that index: its length, nothing
  // written.
  char small[3] = {'x', 'x', 'x'};
  n = sizeof(small);
  EXPECT_EQ(gimg_meta_raw_get_at(raw, "fmt", 7, 1, small, &n), GIMG_ERR_LIMIT);
  EXPECT_EQ(n, 6u);
  EXPECT_EQ(small[0], 'x');
  // Index 0 is gimg_meta_raw_get()'s answer.
  char first[8] = {0};
  n = sizeof(first);
  ASSERT_EQ(gimg_meta_raw_get(raw, "fmt", 7, first, &n), GIMG_OK);
  EXPECT_EQ(std::string(first, n), "one");
  // Removing the id removes every block of it.
  ASSERT_EQ(gimg_meta_raw_remove(raw, "fmt", 7), GIMG_OK);
  EXPECT_EQ(gimg_meta_raw_count(raw, "fmt", 7), 0u);
  EXPECT_EQ(gimg_meta_raw_count(raw, "fmt", 8), 1u);
  gimg_meta_raw_destroy(raw);
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
