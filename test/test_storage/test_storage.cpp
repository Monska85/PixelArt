// SPDX-License-Identifier: GPL-3.0-or-later

// The storage layer on the simulator: the file rules the board's file system
// imposes, and the listing and reading calls the protocol builds on.
// Run with: pio test -e native_test (or make test)

#include <file_space.h>
#include <sim.h>
#include <unity.h>

#include <string>

#include "storage.h"
#include "pixelart_test.h"

namespace fs = std::filesystem;
using pixelart_test::TempData;

void setUp() {}
void tearDown() {}

static void test_simulator_refuses_to_read_or_rename_a_file_a_writer_holds_open()
{
  sim::reset();
  TempData data("open-file");
  storage::Writer writer;
  TEST_ASSERT_TRUE(writer.open("/animations/held.json"));
  TEST_ASSERT_TRUE(writer.write("abc", 3));
  storage::Buffer out;
  TEST_ASSERT_TRUE(storage::read("/animations/held.json", out, 100) == storage::ReadResult::Unreadable);
  storage::Reader file;
  TEST_ASSERT_TRUE(file.open("/animations/held.json") == storage::ReadResult::Unreadable);
  TEST_ASSERT_FALSE(storage::rename("/animations/held.json", "/animations/moved.json"));

  writer.close();
  TEST_ASSERT_TRUE(file.open("/animations/held.json") == storage::ReadResult::Ok);
  TEST_ASSERT_TRUE(storage::read("/animations/held.json", out, 100) == storage::ReadResult::Ok);
  TEST_ASSERT_EQUAL(3, out.size);
  TEST_ASSERT_TRUE(storage::rename("/animations/held.json", "/animations/moved.json"));
}

static void test_list_is_sorted_and_skips_folders()
{
  sim::reset();
  TempData data("list");
  data.write("animations/b.json", "{}");
  data.write("animations/a.json", "{}");
  data.write("animations/sub/c.json", "{}");
  std::vector<std::string> names = storage::list("/animations");
  TEST_ASSERT_EQUAL(2, names.size());
  TEST_ASSERT_EQUAL_STRING("a.json", names[0].c_str());
  TEST_ASSERT_EQUAL_STRING("b.json", names[1].c_str());
  TEST_ASSERT_TRUE(storage::list("/missing").empty());
}

static void test_reader_read_all_reports_what_storage_read_reports()
{
  sim::reset();
  TempData data("read-all");
  data.write("animations/a.json", "abcd");

  storage::Reader file;
  TEST_ASSERT_TRUE(file.open("/animations/a.json") == storage::ReadResult::Ok);
  TEST_ASSERT_EQUAL(4, file.size());
  storage::Buffer out;
  TEST_ASSERT_TRUE(file.read_all(out, 100) == storage::ReadResult::Ok);
  TEST_ASSERT_EQUAL(4, out.size);
  TEST_ASSERT_EQUAL_MEMORY("abcd", out.data.get(), 4);
  TEST_ASSERT_TRUE(file.read_all(out, 3) == storage::ReadResult::TooLarge);

  storage::Reader missing;
  TEST_ASSERT_TRUE(missing.open("/animations/none.json") == storage::ReadResult::Missing);
}

static void test_exists_size_and_remove_of_a_missing_file()
{
  sim::reset();
  TempData data("missing");
  size_t size = 99;
  TEST_ASSERT_FALSE(storage::exists("/animations/none.json"));
  TEST_ASSERT_FALSE(storage::file_size("/animations/none.json", size));
  TEST_ASSERT_TRUE(storage::remove("/animations/none.json"));

  data.write("animations/a.json", "abc");
  TEST_ASSERT_TRUE(storage::exists("/animations/a.json"));
  TEST_ASSERT_TRUE(storage::file_size("/animations/a.json", size));
  TEST_ASSERT_EQUAL(3, size);
  TEST_ASSERT_TRUE(storage::remove("/animations/a.json"));
  TEST_ASSERT_FALSE(storage::exists("/animations/a.json"));
}

static void test_a_folder_is_missing_for_read_and_open_and_is_not_removed()
{
  sim::reset();
  TempData data("folder");
  fs::create_directories(data.root / "animations" / "x.json");
  storage::Buffer out;
  TEST_ASSERT_TRUE(storage::read("/animations/x.json", out, 100) == storage::ReadResult::Missing);
  storage::Reader file;
  TEST_ASSERT_TRUE(file.open("/animations/x.json") == storage::ReadResult::Missing);
  TEST_ASSERT_FALSE(storage::exists("/animations/x.json"));
  TEST_ASSERT_FALSE(storage::remove("/animations/x.json"));
  TEST_ASSERT_TRUE(fs::is_directory(data.root / "animations" / "x.json"));
}

static void test_a_file_takes_whole_blocks_with_its_skip_list_pointers()
{
  // Block 1 holds 1 pointer (4,092 bytes), block 2 holds 2 (4,088), block 3 holds 1 (4,092), block 4 holds 3 (4,084).
  const size_t boundaries[][2] = {{0, 0},     {1, 1},     {4096, 1},  {4097, 2},  {8188, 2},  {8189, 3}, {8192, 3},
                                  {12276, 3}, {12277, 4}, {16368, 4}, {16369, 5}, {20452, 5}, {20453, 6}};
  for (const auto &b : boundaries)
    TEST_ASSERT_EQUAL_MESSAGE(b[1] * storage::BLOCK_SIZE, pixelart::file_space(b[0]), std::to_string(b[0]).c_str());
}

static void test_used_space_counts_the_blocks_of_every_file()
{
  sim::reset();
  TempData data("used");
  data.write("animations/a.json", std::string(8188, 'x'));
  data.write("animations/b.json", std::string(8189, 'x'));
  data.write("playlists/p.json", "");
  // 2 blocks, 3 blocks and none for the empty file.
  TEST_ASSERT_EQUAL(5 * storage::BLOCK_SIZE, storage::used_bytes());
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_simulator_refuses_to_read_or_rename_a_file_a_writer_holds_open);
  RUN_TEST(test_list_is_sorted_and_skips_folders);
  RUN_TEST(test_reader_read_all_reports_what_storage_read_reports);
  RUN_TEST(test_exists_size_and_remove_of_a_missing_file);
  RUN_TEST(test_a_folder_is_missing_for_read_and_open_and_is_not_removed);
  RUN_TEST(test_a_file_takes_whole_blocks_with_its_skip_list_pointers);
  RUN_TEST(test_used_space_counts_the_blocks_of_every_file);
  return UNITY_END();
}
