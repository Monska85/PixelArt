// SPDX-License-Identifier: GPL-3.0-or-later

// Shared by the native test suites (test/test_*): a throwaway storage folder
// that undoes every simulator hook, file and color helpers, and the helpers to
// build protocol requests.
// Found through `-I$PROJECT_DIR/test/support` in [env:native_test].

#pragma once

#include <animation_storage.h>
#include <pixel_codec.h>
#include <pixelart_engine.h>
#include <sim.h>

#include <algorithm>

#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <system_error>

#include "firmware.h"
#include "power.h"
#include "protocol.h"
#include "settings.h"
#include "storage.h"

namespace pixelart_test
{

namespace fs = std::filesystem;

// The board files built from content/ by `make data`. Tests that assert what a stored file holds use FIXTURE_DATA.
inline const std::string REPO_DATA = std::string(PIXELART_PROJECT_DIR) + "/data";

// Board files kept for the tests, which no change to content/ touches.
inline const std::string FIXTURE_DATA = std::string(PIXELART_PROJECT_DIR) + "/test/fixtures/data";

inline std::string read_file(const fs::path &path)
{
  std::ifstream in(path, std::ios::binary);
  std::stringstream ss;
  ss << in.rdbuf();
  return ss.str();
}

// Channels of a recorded LED color.
inline uint8_t red(uint32_t c) { return c >> 16; }
inline uint8_t green(uint32_t c) { return c >> 8; }
inline uint8_t blue(uint32_t c) { return c; }

// A throwaway storage folder for one test. The destructor puts back the
// simulator hooks a test may have changed, so the next test starts clean.
struct TempData
{
  fs::path root;

  explicit TempData(const std::string &prefix)
  {
    root = fs::temp_directory_path() / ("pixelart-" + prefix + "-" + std::to_string(std::rand()));
    fs::remove_all(root);
    fs::create_directories(root / "animations");
    fs::create_directories(root / "playlists");
    sim::set_data_dir(root.string());
    storage::set_capacity(storage::DEFAULT_CAPACITY);
    firmware::sim_reset();
    power::sim_reset();
  }
  ~TempData()
  {
    storage::set_capacity(storage::DEFAULT_CAPACITY);
    storage::set_fail_writes(false);
    storage::set_read_all_failure(storage::ReadResult::Ok);
    storage::set_out_of_memory_reads_of("");
    storage::set_size_unreadable("");
    install::set_memory_probe(nullptr);
    install::sim_set_platform_memory(nullptr);
    pixelart::set_heap_probe(nullptr);
    settings::fail_brightness_saves(false);
    settings::fail_playlist_saves_after(-1);
    settings::fail_play_saves_after(-1);
    settings::fail_playlists_saves_after(-1);
    settings::fail_schedule_saves_after(-1);
    settings::fail_token_saves(false);
    settings::sim_forget_play_keys();
    power::sim_reset();
    std::error_code ignored; // a destructor must not throw
    fs::remove_all(root, ignored);
  }
  TempData(const TempData &) = delete;
  TempData &operator=(const TempData &) = delete;

  void write(const std::string &path, const std::string &bytes) const
  {
    fs::create_directories((root / path).parent_path());
    std::ofstream(root / path, std::ios::binary) << bytes;
  }
};

inline std::string sha256_hex(const std::string &bytes)
{
  pixelart::Sha256 hash;
  hash.update(bytes.data(), bytes.size());
  return hash.hex_digest();
}

// A dot at the corner that shows `frames` frames of `ms` milliseconds. A
// `brightness` above 0 is written as the animation's brightness percentage.
inline std::string dot_animation(const char *color, int frames = 1, int ms = 100, int brightness = 0)
{
  std::string timeline;
  for (int i = 0; i < frames; i++)
    timeline += std::string(i ? "," : "") + R"({"show":["d"]})";
  return std::string(R"({"format":"pixelart/1","name":"dot","canvas":{"width":16,"height":16},"frame_ms":)") +
         std::to_string(ms) + (brightness ? ",\"brightness\":" + std::to_string(brightness) : std::string()) +
         R"(,"sprites":{"d":{"points":{")" + color + R"(":[[0,0]]}}},"timeline":[)" + timeline + "]}";
}

// A valid animation small in bytes that stores many sprite references: `frames` frames that each show the dot
// `refs` times (at most 32). 32 frames of 32 make 1,024 references, 16 KiB of storage on the host.
inline std::string many_refs_animation(int frames = 32, int refs = 32)
{
  std::string show;
  for (int i = 0; i < refs; i++)
    show += std::string(i ? "," : "") + "\"d\"";
  std::string timeline;
  for (int i = 0; i < frames; i++)
    timeline += std::string(i ? "," : "") + "{\"show\":[" + show + "]}";
  return R"({"format":"pixelart/1","name":"refs","canvas":{"width":16,"height":16},)"
         R"("sprites":{"d":{"points":{"#ff0000":[[0,0]]}}},"timeline":[)" +
         timeline + "]}";
}

// A heap of 16 KiB for the animation loader: the dot animations fit, many_refs_animation() does not.
inline pixelart::HeapInfo small_heap() { return {16 * 1024, 16 * 1024, true}; }

// A valid animation that stores many names and sprites: a palette of 256 colors c0 to c255, all used; 63 sprites
// s0 to s62 of 4 points, one of each of 4 colors (c0 to c251); a composite `all` of the 63 as parts; and a frame that
// shows `all` with a recolor of c252 to c253 and c254 to c255, then a loop of a frame that shows s0 and s1.
// Counts: 256 palette entries, 64 sprites, 252 points (4 in the largest), 63 parts, 3 items, 3 references and 2
// recolors.
inline std::string many_sprites_animation()
{
  std::string palette, sprites, parts;
  for (int i = 0; i < 256; i++)
  {
    char hex[8];
    std::snprintf(hex, sizeof hex, "#%02x%02x%02x", i, 255 - i, i / 2);
    palette += std::string(i ? "," : "") + "\"c" + std::to_string(i) + "\":\"" + hex + "\"";
  }
  for (int s = 0; s < 63; s++)
  {
    std::string groups;
    for (int j = 0; j < 4; j++)
      groups += std::string(j ? "," : "") + "\"c" + std::to_string(4 * s + j) + "\":[[" + std::to_string(j) + ",0]]";
    sprites += "\"s" + std::to_string(s) + "\":{\"points\":{" + groups + "}},";
    parts += std::string(s ? "," : "") + "\"s" + std::to_string(s) + "\"";
  }
  return R"({"format":"pixelart/1","name":"sprites","canvas":{"width":16,"height":16},"palette":{)" + palette +
         R"(},"sprites":{)" + sprites + R"("all":{"parts":[)" + parts +
         R"(]}},"timeline":[{"show":["all"],"recolor":{"c252":"c253","c254":"c255"}},)"
         R"({"loop":2,"steps":[{"show":["s0","s1"]}]}]})";
}

// A valid animation with the most points: one sprite of 4,096 red points, the positions 0 to 63 by 0 to 63, shown
// in one frame. Counts: 1 sprite, 4,096 points, all in the largest, 1 item and 1 reference.
inline std::string many_points_animation()
{
  std::string points;
  for (int y = 0; y < 64; y++)
    for (int x = 0; x < 64; x++)
      points += std::string(x || y ? "," : "") + "[" + std::to_string(x) + "," + std::to_string(y) + "]";
  return R"({"format":"pixelart/1","name":"points","canvas":{"width":16,"height":16},)"
         R"("sprites":{"p":{"points":{"#ff0000":[)" +
         points + R"(]}}},"timeline":[{"show":["p"]}]})";
}

} // namespace pixelart_test

namespace pixelart
{

// Reads what a loaded animation stores, for the tests of the loader's memory check.
struct AnimationTestAccess
{
  // What `animation` stores, counted as count_storage() counts it; `palette` stays 0, as the animation keeps no
  // names.
  static StorageCounts stored(const Animation &animation)
  {
    StorageCounts c;
    c.sprites = animation.sprites_.size();
    for (const Animation::Sprite &sprite : animation.sprites_)
    {
      c.points += sprite.points.size();
      c.largest_points = std::max(c.largest_points, sprite.points.size());
      c.parts += sprite.parts.size();
    }
    c.items = animation.items_.size();
    c.refs = animation.refs_.size();
    c.recolors = animation.recolors_.size();
    return c;
  }

  static size_t children(const Animation &animation) { return animation.children_.size(); }

  // The heap the loader's check asks for the storage counted in `c`, worked out by hand from what it stores: every
  // array, the item indexes twice (the animation's and the loader's temporary lists), the colors at their limit,
  // the bookkeeping of two arrays per sprite and 8 more, a name entry per palette entry, per used palette name
  // and per sprite, and the duplicate point check's 2 byte key per point of the largest sprite in one more block.
  static size_t needed(const StorageCounts &c)
  {
    return c.refs * sizeof(Animation::Ref) + c.items * sizeof(Animation::Item) + 2 * c.items * sizeof(uint32_t) +
           c.sprites * sizeof(Animation::Sprite) + c.recolors * sizeof(Animation::Recolor) +
           c.points * sizeof(Animation::Point) + c.parts * sizeof(Animation::Part) + MAX_COLORS * sizeof(Rgb) +
           (2 * c.sprites + 8) * HEAP_BLOCK_OVERHEAD + (2 * c.palette + c.sprites) * NAME_ENTRY_BYTES +
           c.largest_points * sizeof(uint16_t) + HEAP_BLOCK_OVERHEAD;
  }

  // The largest array of that storage, which needs one free block.
  static size_t largest(const StorageCounts &c)
  {
    return std::max({c.refs * sizeof(Animation::Ref), c.items * sizeof(Animation::Item), c.items * sizeof(uint32_t),
                     c.sprites * sizeof(Animation::Sprite), c.recolors * sizeof(Animation::Recolor),
                     c.largest_points * sizeof(Animation::Point), MAX_COLORS * sizeof(Rgb)});
  }
};

} // namespace pixelart

namespace pixelart_test
{

// A 147 byte animation, the one the upload tests send.
inline const std::string DOT =
    R"({"format":"pixelart/1","name":"Dot","canvas":{"width":16,"height":16},"sprites":{"dot":{"points":[[7,7,"#ff0000"]]}},"timeline":[{"show":["dot"]}]})";

// `@PR <crc32> <json>`, without the newline.
inline std::string protocol_frame(const std::string &json)
{
  char head[16];
  snprintf(head, sizeof(head), "@PR %08x ", (unsigned)pixelart::crc32(json.data(), json.size()));
  return head + json;
}

// A framed request line with `seq` and the given JSON fields.
inline std::string request(unsigned seq, const std::string &fields)
{
  return protocol_frame("{\"seq\":" + std::to_string(seq) + "," + fields + "}") + "\n";
}

// put_begin of `bytes` as a file of `kind` and `id`.
inline std::string put_begin(unsigned seq, const char *kind, const char *id, const std::string &bytes)
{
  return request(seq, std::string(R"("cmd":"put_begin","kind":")") + kind + R"(","id":")" + id + R"(","size":)" +
                          std::to_string(bytes.size()) + R"(,"sha256":")" + sha256_hex(bytes) + "\"");
}

// put_chunk of `bytes` at offset 0.
inline std::string put_chunk(unsigned seq, const std::string &bytes)
{
  return request(seq, R"("cmd":"put_chunk","offset":0,"data":")" + pixelart::base64_encode(bytes.data(), bytes.size()) +
                          "\"");
}

} // namespace pixelart_test
