// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <cstddef>

namespace pixelart
{

// The board's file system (LittleFS) allocates blocks of this many bytes.
constexpr size_t FILE_BLOCK_SIZE = 4096;
// A LittleFS block address.
constexpr size_t FILE_POINTER_SIZE = 4;

// The bytes a file of `size` bytes takes on the board's file system, in whole blocks: 0 for an empty file, else the
// fewest blocks that hold it. A file is a CTZ skip-list: block n, for n of 1 or more, starts with ctz(n) + 1 pointers,
// so k blocks hold k * FILE_BLOCK_SIZE - FILE_POINTER_SIZE * (2(k - 1) - popcount(k - 1)) bytes (littlefs DESIGN.md,
// CTZ skip-lists). 8,188 bytes take 2 blocks, 8,189 take 3. The same count is in tools/pixelart.py (file_blocks) and in
// web/src/queue/plan.ts (blocksOf).
constexpr size_t file_space(size_t size)
{
  if (size == 0)
    return 0;
  size_t blocks = 1;
  for (;;)
  {
    size_t links = blocks - 1, ones = 0;
    for (size_t bits = links; bits != 0; bits &= bits - 1)
      ++ones;
    if (blocks * FILE_BLOCK_SIZE - FILE_POINTER_SIZE * (2 * links - ones) >= size)
      return blocks * FILE_BLOCK_SIZE;
    ++blocks;
  }
}

static_assert(file_space(1) == 4096 && file_space(4096) == 4096 && file_space(4097) == 8192, "one block, then two");
static_assert(file_space(8188) == 8192 && file_space(8189) == 12288 && file_space(8192) == 12288,
              "the pointer of the second block");

} // namespace pixelart
