// SPDX-License-Identifier: GPL-3.0-or-later

// Runs the firmware's playback on the simulator: animations and playlists
// read from storage, the fallbacks of docs/format/playlist-v1.md, and the LED
// output. Run with: pio test -e native_test (or make test)

#include <ArduinoJson.h>
#include <sim.h>
#include <unity.h>

#include <cstring>
#include <filesystem>
#include <sstream>
#include <string>

#include <pixelart_engine.h>

#include "app.h"
#include "pixel_art.h"
#include "settings.h"
#include "pixelart_test.h"

namespace fs = std::filesystem;
using pixelart_test::blue;
using pixelart_test::dot_animation;
using pixelart_test::FIXTURE_DATA;
using pixelart_test::green;
using pixelart_test::read_file;
using pixelart_test::red;
using pixelart_test::REPO_DATA;
using pixelart_test::TempData;

static std::string serial_text()
{
  std::string text;
  for (const sim::SerialLine &line : sim::serial())
    text += line.text + "\n";
  return text;
}

// The animation files of the repository's content, the source `make data` builds the stored animations from.
static size_t content_animation_files()
{
  size_t count = 0;
  const fs::path folder = fs::path(PIXELART_PROJECT_DIR) / "content" / "animations";
  for (const fs::directory_entry &entry : fs::directory_iterator(folder))
  {
    const std::string ext = entry.path().extension().string();
    if (entry.is_regular_file() && (ext == ".yaml" || ext == ".yml" || ext == ".json"))
      count++;
  }
  return count;
}

// The items of the repository's default playlist: every one shows at least one frame when it plays.
static size_t content_playlist_items()
{
  std::istringstream in(read_file(fs::path(PIXELART_PROJECT_DIR) / "content" / "playlists" / "default.yaml"));
  size_t count = 0;
  for (std::string line; std::getline(in, line);)
    if (line.rfind("  - animation:", 0) == 0)
      count++;
  return count;
}

void setUp()
{
  sim::reset();
  sim::set_data_dir(FIXTURE_DATA);
}

void tearDown() {}

void test_stored_animation_frames_and_timing()
{
  setup();
  TEST_ASSERT_TRUE(play_stored_animation("tree"));
  const auto &frames = sim::frames();
  TEST_ASSERT_EQUAL(17, frames.size());
  TEST_ASSERT_EQUAL_UINT64(0, frames[0].t_us);
  TEST_ASSERT_EQUAL_UINT64(500000, frames[1].t_us - frames[0].t_us);
}

void test_stored_animation_draws_its_sprite_colors_and_leaves_the_corner_off()
{
  setup();
  TEST_ASSERT_TRUE(play_stored_animation("tree"));
  const sim::Frame &f = sim::frames()[0];
  uint32_t star = f.at(7, 0);
  TEST_ASSERT_TRUE(red(star) > blue(star) * 4);
  TEST_ASSERT_TRUE(green(star) > blue(star) * 4);
  TEST_ASSERT_EQUAL_UINT32(0, f.at(0, 0));
}

void test_brightness_scales_led_output()
{
  setup();
  matrix.fillScreen(matrix.Color(255, 255, 255));
  matrix.show();
  uint32_t white = sim::frames().back().at(0, 0);
  TEST_ASSERT_EQUAL_UINT8((255 * (settings::DEFAULT_BRIGHTNESS + 1)) >> 8, red(white));
}

void test_effective_brightness_rule()
{
  // The rows are hand-computed from docs/format/pixelart-v1.md#brightness and shared with the web app tests.
  std::string text = read_file(std::string(PIXELART_PROJECT_DIR) + "/conformance/brightness.json");
  JsonDocument doc;
  TEST_ASSERT_FALSE_MESSAGE(deserializeJson(doc, text), "conformance/brightness.json is not valid JSON");
  JsonArrayConst rows = doc["rows"].as<JsonArrayConst>();
  TEST_ASSERT_TRUE_MESSAGE(rows.size() > 0, "conformance/brightness.json has no rows");
  for (JsonVariantConst row : rows)
  {
    const int board = row["board"].as<int>(), percent = row["percent"].as<int>();
    TEST_ASSERT_EQUAL_UINT8_MESSAGE(
        row["expected"].as<int>(), pixelart::effective_brightness((uint8_t)board, (uint8_t)percent),
        ("board " + std::to_string(board) + ", percent " + std::to_string(percent)).c_str());
  }
}

void test_animation_brightness_lowers_led_output()
{
  TempData data("animations");
  data.write("animations/a.json", dot_animation("#ffffff", 1, 100, 50));
  setup();
  play_stored_animation("a");
  TEST_ASSERT_EQUAL(1, sim::frames().size());
  TEST_ASSERT_EQUAL_UINT8(50, red(sim::frames()[0].at(0, 0)));
}

void test_animation_brightness_lowers_the_background()
{
  TempData data("animations");
  data.write("animations/a.json",
             R"({"format":"pixelart/1","name":"bg","canvas":{"width":16,"height":16},"brightness":50,)"
             R"("background":"#ffffff","sprites":{"d":{"points":{"#ff0000":[[0,0]]}}},"timeline":[{"show":["d"]}]})");
  setup();
  play_stored_animation("a");
  TEST_ASSERT_EQUAL(1, sim::frames().size());
  TEST_ASSERT_EQUAL_UINT8(50, red(sim::frames()[0].at(15, 15)));
  TEST_ASSERT_EQUAL_UINT8(50, green(sim::frames()[0].at(15, 15)));
}

void test_no_animations_image_ignores_the_animation_brightness()
{
  TempData data("animations");
  data.write("animations/a.json", dot_animation("#ffffff", 1, 100, 50));
  setup();
  play_stored_animation("a");
  TEST_ASSERT_EQUAL_UINT8(50, matrix.getBrightness());
  fs::remove(data.root / "animations" / "a.json");
  play_from_storage();
  TEST_ASSERT_EQUAL_UINT8(settings::brightness(), matrix.getBrightness());
  TEST_ASSERT_TRUE(sim::frames().back().at(7, 11) != 0);
}

void test_repository_playlist_plays_every_animation()
{
  sim::set_data_dir(REPO_DATA);
  setup();
  play_from_storage();
  TEST_ASSERT_EQUAL(content_animation_files(), stored_animations().size());
  // The exact frames are checked by the simulator comparison and the conformance cases.
  TEST_ASSERT_TRUE(content_playlist_items() > 0);
  TEST_ASSERT_TRUE(sim::frames().size() >= content_playlist_items());
  TEST_ASSERT_EQUAL_STRING("", serial_text().c_str());
}

void test_playlist_order_and_repeat()
{
  TempData data("animations");
  data.write("animations/a.json", dot_animation("#ff0000"));
  data.write("animations/b.json", dot_animation("#00ff00"));
  data.write("playlists/default.json", R"({"format":"pixelart-playlist/1","canvas":{"width":16,"height":16},)"
                                       R"("items":[{"animation":"b","repeat":2},{"animation":"a","enabled":false},)"
                                       R"({"animation":"a"}]})");
  setup();
  play_from_storage();
  const auto &frames = sim::frames();
  TEST_ASSERT_EQUAL(3, frames.size());
  TEST_ASSERT_TRUE(green(frames[0].at(0, 0)) > 0 && red(frames[0].at(0, 0)) == 0);
  TEST_ASSERT_TRUE(green(frames[1].at(0, 0)) > 0);
  TEST_ASSERT_TRUE(red(frames[2].at(0, 0)) > 0 && green(frames[2].at(0, 0)) == 0);
}

void test_without_playlist_plays_all_in_alphabetical_order()
{
  TempData data("animations");
  data.write("animations/b.json", dot_animation("#00ff00"));
  data.write("animations/a.json", dot_animation("#ff0000"));
  setup();
  play_from_storage();
  const auto &frames = sim::frames();
  TEST_ASSERT_EQUAL(2, frames.size());
  TEST_ASSERT_TRUE(red(frames[0].at(0, 0)) > 0);
  TEST_ASSERT_TRUE(green(frames[1].at(0, 0)) > 0);
}

void test_invalid_playlist_falls_back_and_is_reported()
{
  TempData data("animations");
  data.write("animations/a.json", dot_animation("#ff0000"));
  data.write("playlists/default.json", R"({"format":"pixelart-playlist/1","items":[]})");
  setup();
  play_from_storage();
  TEST_ASSERT_EQUAL(1, sim::frames().size());
  TEST_ASSERT_NOT_NULL(strstr(serial_text().c_str(), "/playlists/default.json"));
}

void test_broken_animation_is_skipped_and_reported_once()
{
  TempData data("animations");
  data.write("animations/a.json", dot_animation("#ff0000"));
  data.write("animations/bad.json", dot_animation("gren"));
  data.write("playlists/default.json", R"({"format":"pixelart-playlist/1","canvas":{"width":16,"height":16},)"
                                       R"("items":[{"animation":"bad"},{"animation":"a"}]})");
  setup();
  play_from_storage();
  play_from_storage();
  TEST_ASSERT_EQUAL(2, sim::frames().size());
  std::string text = serial_text();
  const char *first = strstr(text.c_str(), "unknown_color");
  TEST_ASSERT_NOT_NULL(first);
  TEST_ASSERT_NULL(strstr(first + 1, "unknown_color"));
}

void test_empty_storage_shows_the_no_animations_image()
{
  TempData data("animations");
  setup();
  play_from_storage();
  const auto &frames = sim::frames();
  TEST_ASSERT_EQUAL(1, frames.size());
  TEST_ASSERT_EQUAL_UINT64(2000000, sim::now_us() - frames[0].t_us);
  TEST_ASSERT_TRUE(frames[0].at(7, 11) != 0);
}

// The memory cost of docs/format/pixelart-v1.md#memory-cost, counted by hand: 41 nodes (the root object and its 5
// keys; 2 texts; the canvas object, 2 keys and 2 numbers; the sprites object, its key, the sprite object, its key,
// the points object, its key, the list and 2 points of 3 nodes; the timeline list; the first frame: object, key,
// list and 2 names; the loop: object, 2 keys, the number, the list, and a frame of object, key, list and name),
// 3 references, 3 timeline items and 2 points: 8 x 41 + 16 x 3 + 28 x 3 + 3 x 2 = 466.
void test_memory_cost_counts_nodes_references_items_and_points()
{
  const std::string json = R"({"format":"pixelart/1","name":"dot","canvas":{"width":16,"height":16},)"
                           R"("sprites":{"d":{"points":{"#ff0000":[[0,0],[1,0]]}}},)"
                           R"("timeline":[{"show":["d","d"]},{"loop":2,"steps":[{"show":["d"]}]}]})";
  pixelart::Animation animation;
  std::vector<pixelart::Diagnostic> diagnostics;
  TEST_ASSERT_TRUE(animation.load(json.data(), json.size(), diagnostics));
  TEST_ASSERT_EQUAL(466, animation.memory_cost());
  TEST_ASSERT_TRUE(diagnostics.empty());
}

void test_loader_refuses_an_animation_whose_storage_does_not_fit()
{
  const std::string heavy = pixelart_test::many_refs_animation();
  const std::string dot = dot_animation("#ff0000");
  std::vector<pixelart::Diagnostic> diagnostics;
  pixelart::Animation animation;
  TEST_ASSERT_TRUE(animation.load(heavy.data(), heavy.size(), diagnostics)); // memory is not measured

  pixelart::set_heap_probe(pixelart_test::small_heap);
  diagnostics.clear();
  const bool loaded = animation.load(heavy.data(), heavy.size(), diagnostics);
  const bool dot_loaded = pixelart::Animation().load(dot.data(), dot.size(), diagnostics);
  pixelart::set_heap_probe(nullptr);
  TEST_ASSERT_FALSE(loaded);
  TEST_ASSERT_FALSE(animation.loaded());
  TEST_ASSERT_EQUAL(1, diagnostics.size());
  TEST_ASSERT_EQUAL_STRING("out_of_memory", diagnostics[0].code.c_str());
  TEST_ASSERT_TRUE(diagnostics[0].severity == pixelart::Severity::Error);
  TEST_ASSERT_TRUE(dot_loaded);
}

void test_stored_animation_that_does_not_fit_is_skipped_and_reported()
{
  TempData data("animations");
  data.write("animations/a.json", dot_animation("#ff0000"));
  data.write("animations/heavy.json", pixelart_test::many_refs_animation());
  data.write("playlists/default.json", R"({"format":"pixelart-playlist/1","canvas":{"width":16,"height":16},)"
                                       R"("items":[{"animation":"heavy"},{"animation":"a"}]})");
  setup();
  pixelart::set_heap_probe(pixelart_test::small_heap);
  play_from_storage();
  TEST_ASSERT_EQUAL(1, sim::frames().size());
  TEST_ASSERT_NOT_NULL(strstr(serial_text().c_str(), "/animations/heavy.json: out_of_memory"));
}

int main(int, char **)
{
  UNITY_BEGIN();
  RUN_TEST(test_memory_cost_counts_nodes_references_items_and_points);
  RUN_TEST(test_loader_refuses_an_animation_whose_storage_does_not_fit);
  RUN_TEST(test_stored_animation_that_does_not_fit_is_skipped_and_reported);
  RUN_TEST(test_stored_animation_frames_and_timing);
  RUN_TEST(test_stored_animation_draws_its_sprite_colors_and_leaves_the_corner_off);
  RUN_TEST(test_brightness_scales_led_output);
  RUN_TEST(test_effective_brightness_rule);
  RUN_TEST(test_animation_brightness_lowers_led_output);
  RUN_TEST(test_animation_brightness_lowers_the_background);
  RUN_TEST(test_no_animations_image_ignores_the_animation_brightness);
  RUN_TEST(test_repository_playlist_plays_every_animation);
  RUN_TEST(test_playlist_order_and_repeat);
  RUN_TEST(test_without_playlist_plays_all_in_alphabetical_order);
  RUN_TEST(test_invalid_playlist_falls_back_and_is_reported);
  RUN_TEST(test_broken_animation_is_skipped_and_reported_once);
  RUN_TEST(test_empty_storage_shows_the_no_animations_image);
  return UNITY_END();
}
