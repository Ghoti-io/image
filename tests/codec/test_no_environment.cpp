/*
 * SPDX-License-Identifier: LGPL-3.0-only
 *
 * Copyright (C) 2026 Corey Pennycuff
 *
 * This file is part of Ghoti.io Image.
 *
 * Ghoti.io Image is free software: you can redistribute it and/or modify it
 * under the terms of the GNU Lesser General Public License version 3 as
 * published by the Free Software Foundation.
 *
 * Ghoti.io Image is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU Lesser General Public
 * License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

/**
 * @file
 *
 * The library reads nothing from the environment, in any build.
 *
 * What a load, decode or save does is decided by its arguments.  The JPEG
 * decoder's zero-fill switch was an environment variable until it became
 * GIMG_Decode_Options.jpeg_zero_fill_truncated_scans; the encoder's
 * coefficient and scan dumps read their output paths from environment
 * variables in builds that compiled them in, which is a library writing files
 * where the process environment says.  This reads every source file, so a
 * call in a preprocessor branch the default build does not take is found too.
 */

#include <algorithm>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <gtest/gtest.h>
#include <iterator>
#include <string>
#include <sys/stat.h>
#include <vector>

namespace {

/** src/ beside tests/data. */
std::string src_dir() {
  return std::string(GIMG_TEST_DATA_ROOT) + "/../../src";
}

void collect(const std::string & dir, std::vector<std::string> * out) {
  DIR * d = opendir(dir.c_str());
  if (!d) {
    return;
  }
  while (struct dirent * e = readdir(d)) {
    const std::string n = e->d_name;
    if (n == "." || n == "..") {
      continue;
    }
    const std::string path = dir + "/" + n;
    struct stat st;
    if (stat(path.c_str(), &st) != 0) {
      continue;
    }
    if (S_ISDIR(st.st_mode)) {
      collect(path, out);
    }
    else if (n.size() > 2 &&
        (n.compare(n.size() - 2, 2, ".c") == 0 ||
            n.compare(n.size() - 2, 2, ".h") == 0)) {
      out->push_back(path);
    }
  }
  closedir(d);
}

} // namespace

TEST(NoEnvironment, NoSourceFileReadsTheEnvironment) {
  std::vector<std::string> files;
  collect(src_dir(), &files);
  // The control: the walk found the library, including the JPEG codec.
  ASSERT_GT(files.size(), 100u);
  bool saw_jpeg_save = false;
  std::vector<std::string> found;
  for (const std::string & f : files) {
    saw_jpeg_save = saw_jpeg_save ||
        (f.size() >= 11 && f.compare(f.size() - 11, 11, "jpeg_save.c") == 0);
    std::ifstream in(f, std::ios::binary);
    const std::string text(
        (std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    for (const char * name : {"getenv", "secure_getenv", "environ"}) {
      size_t at = 0;
      while ((at = text.find(name, at)) != std::string::npos) {
        const size_t end = at + std::strlen(name);
        const auto word = [](char c) {
          return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_';
        };
        const bool alone = (at == 0 || !word(text[at - 1])) &&
            (end >= text.size() || !word(text[end]));
        if (alone) {
          const size_t line = 1u +
              (size_t)std::count(text.begin(), text.begin() + (long)at, '\n');
          found.push_back(f + ":" + std::to_string(line) + ": " + name);
        }
        at = end;
      }
    }
  }
  EXPECT_TRUE(saw_jpeg_save);
  std::string list;
  for (const std::string & s : found) {
    list += "\n  " + s;
  }
  EXPECT_TRUE(found.empty()) << "the library reads the environment:" << list;
}

int main(int argc, char ** argv) {
  ::testing::InitGoogleTest(&argc, argv);
  return RUN_ALL_TESTS();
}
