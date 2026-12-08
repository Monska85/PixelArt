// SPDX-License-Identifier: GPL-3.0-or-later

// Engine for pixelart/1 animation files: parsing, validation and playback.
// The format is specified in docs/format/pixelart-v1.md. The engine has no
// Arduino dependency, so the firmware, the simulator and the tests share it.

#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace pixelart
{

constexpr int CANVAS_WIDTH = 16;
constexpr int CANVAS_HEIGHT = 16;

// Limits from docs/format/pixelart-v1.md#limits
constexpr size_t MAX_FILE_SIZE = 64 * 1024;
constexpr size_t MAX_PALETTE = 256;
constexpr size_t MAX_COLORS = 256;
constexpr size_t MAX_SPRITES = 64;
constexpr size_t MAX_POINTS = 4096;
// Pixels drawn in one frame, counting every part of composite sprites. Keeps the
// render time of a frame bounded whatever the nesting of composites.
constexpr size_t MAX_DRAWN_POINTS = 4096;
// Diagnostics kept per load, so an invalid file cannot exhaust memory.
constexpr size_t MAX_DIAGNOSTICS = 32;
constexpr int MAX_COMPOSITE_DEPTH = 4;
constexpr int MAX_LOOP_DEPTH = 4;
constexpr size_t MAX_TIMELINE_ITEMS = 1024;
constexpr size_t MAX_SHOW = 32;
constexpr size_t MAX_PARTS = 64;
constexpr int MAX_COUNT = 10000;
constexpr int MIN_MS = 20;
constexpr int MAX_MS = 60000;
constexpr int MIN_COORD = -128;
constexpr int MAX_COORD = 127;
constexpr int DEFAULT_FRAME_MS = 500;
constexpr int MIN_BRIGHTNESS_PERCENT = 1;
constexpr int MAX_BRIGHTNESS_PERCENT = 100;
constexpr int DEFAULT_BRIGHTNESS_PERCENT = 100;

// Memory cost of docs/format/pixelart-v1.md#memory-cost: the bytes an ESP32 needs to parse a file and keep the
// animation it holds. Each JSON node (value or object key, as written) takes a slot of the parsed document, and
// every `show` entry, timeline item and point is stored by the engine.
constexpr size_t COST_PER_NODE = 8;
constexpr size_t COST_PER_REF = 16;
constexpr size_t COST_PER_ITEM = 28;
constexpr size_t COST_PER_POINT = 3;
// Release budget for the memory cost. An animation above it gets the warning MEMORY_BUDGET_WARNING, and the release
// check (`make validate`, `tools/pixelart.py build`) refuses it, so a release only holds animations that load on the
// smallest board. Calibrated on an ESP32-C3: keep equal to MEMORY_BUDGET in web/src/engine/types.ts and
// tools/pixelart.py, and to the boundary cases memory_budget_* in conformance/valid/.
constexpr size_t MEMORY_BUDGET = 40 * 1024;
constexpr const char *MEMORY_BUDGET_WARNING = "memory_budget";

// Heap the board can give the loader, as the platform measures it. An exhausted heap is measured too: both sizes 0
// with `measured` true.
struct HeapInfo
{
  size_t free;    // free bytes
  size_t largest; // largest block that can be allocated
  bool measured;  // false where the platform does not measure its heap (the simulator)
};
using HeapProbe = HeapInfo (*)();

// Sets the probe the animation loader asks before it stores anything; nullptr: memory is not measured. When the probe
// measures the heap, the loader refuses an animation whose storage does not fit next to LOAD_HEAP_RESERVE with the
// error `out_of_memory`, instead of failing an allocation.
void set_heap_probe(HeapProbe probe);

// Heap that stays free after the loader has reserved what an animation stores: the loader's own small allocations
// (names, messages) and the rest of the board. Calibrated on an ESP32-C3.
constexpr size_t LOAD_HEAP_RESERVE = 8 * 1024;
// Heap bookkeeping of one allocation, rounded up, in the loader's memory check.
constexpr size_t HEAP_BLOCK_OVERHEAD = 16;
// One entry of a name set or map of the loader (the palette, the used palette names, the sprite names): the tree
// node, its key and the heap bookkeeping, and a name too long for the string's own buffer.
constexpr size_t NAME_ENTRY_BYTES = 96;

// Brightness the LEDs receive for a board brightness (0 to 255) and an
// animation's percentage (1 to 100). Rule of docs/format/pixelart-v1.md#brightness:
// an animation never switches the matrix off, only a board brightness of 0 does.
constexpr uint8_t effective_brightness(uint8_t board, uint8_t percent)
{
  if (board == 0)
    return 0;
  const unsigned value = (board * (unsigned)percent + 50) / 100;
  return value == 0 ? 1 : (uint8_t)value;
}

enum class Severity
{
  Error,
  Warning
};

// One validation finding. `code` is one of the error or warning codes of the
// specification, `where` points at the place in the file (for example
// "sprites.tree.points[3]").
struct Diagnostic
{
  Severity severity;
  std::string code;
  std::string where;
  std::string message;
};

// The error of a load that lacked free memory, to read or parse the file or to keep what it holds: the file may
// load at another moment.
constexpr char OUT_OF_MEMORY_CODE[] = "out_of_memory";

// Whether a failed load reported OUT_OF_MEMORY_CODE among its errors.
inline bool ran_out_of_memory(const std::vector<Diagnostic> &diagnostics)
{
  for (const Diagnostic &d : diagnostics)
    if (d.severity == Severity::Error && d.code == OUT_OF_MEMORY_CODE)
      return true;
  return false;
}

// Color as 0xRRGGBB. 0 means off.
using Rgb = uint32_t;

// One rendered frame: the color of every pixel and how long it is shown.
struct Frame
{
  Rgb pixels[CANVAS_HEIGHT][CANVAS_WIDTH];
  uint16_t ms;
};

class Animation
{
public:
  // Parses and validates a pixelart/1 JSON document. Returns false if there is
  // any error; diagnostics then holds every error and warning found. A failed
  // load leaves the animation empty.
  bool load(const char *json, size_t length, std::vector<Diagnostic> &diagnostics);

  bool loaded() const { return loaded_; }
  // Percentage of the board brightness, 1 to 100.
  uint8_t brightness() const { return brightness_; }
  // Memory cost of the loaded file (docs/format/pixelart-v1.md#memory-cost), 0 before a load.
  size_t memory_cost() const { return memory_cost_; }

private:
  friend class Player;
  friend class Loader;
  friend class FrameIndex;           // frame numbers of power protection, power_rules.cpp
  friend struct AnimationTestAccess; // the native tests of the loader's memory check, test/support/pixelart_test.h

  struct Pos
  {
    int8_t x = 0, y = 0;
  };

  struct Point
  {
    int8_t x, y;
    uint8_t color;
  };

  struct Part
  {
    uint8_t sprite;
    bool has_at;
    Pos at;
  };

  struct Sprite
  {
    std::string name;
    Pos at;
    bool has_pivot = false;
    Pos pivot;
    std::vector<Point> points;
    std::vector<Part> parts;
    int16_t min_x = 0, min_y = 0, max_x = 0, max_y = 0; // bounding box, sprite coordinates
    uint32_t drawn_points = 0;                          // pixels drawn, counting every part of composites
  };

  struct Ref
  {
    uint8_t sprite = 0;
    bool has_at = false;
    Pos at;
    Pos move;
    bool wrap = false;
    int16_t rotate = 0, spin = 0;
    uint8_t flip = 0; // FLIP_X | FLIP_Y
    bool has_pivot = false;
    Pos pivot;
  };

  struct Recolor
  {
    uint8_t from, to;
  };

  // A timeline item. For a frame, [first, first + size) indexes refs_ and
  // count is `repeat`. For a loop, it indexes children_ and count is `loop`.
  struct Item
  {
    bool is_loop = false;
    uint16_t count = 1;
    uint16_t ms = DEFAULT_FRAME_MS;
    uint32_t first = 0, size = 0;
    uint32_t recolor_first = 0, recolor_size = 0;
  };

  static constexpr uint8_t FLIP_X = 1, FLIP_Y = 2;

  // Position of a part inside its composite: its own `at` in the composite,
  // else the part sprite's home position.
  Pos part_position(const Part &part) const { return part.has_at ? part.at : sprites_[part.sprite].at; }

  void clear() { *this = Animation(); }

  bool loaded_ = false;
  uint8_t brightness_ = DEFAULT_BRIGHTNESS_PERCENT;
  size_t memory_cost_ = 0;
  bool has_background_ = false;
  uint8_t background_ = 0;
  std::vector<Rgb> colors_; // distinct colors, indexed by Point::color
  std::vector<Sprite> sprites_;
  std::vector<Ref> refs_;
  std::vector<Recolor> recolors_;
  std::vector<Item> items_;
  std::vector<uint32_t> children_; // item indexes, grouped by parent
  uint32_t root_first_ = 0, root_size_ = 0;
};

// One enabled entry of a playlist.
struct PlaylistItem
{
  std::string animation; // animation ID: its file name without extension
  uint16_t repeat;
};

constexpr size_t MAX_PLAYLIST_FILE_SIZE = 16 * 1024;
constexpr size_t MAX_PLAYLIST_ITEMS = 256;
constexpr int MAX_PLAYLIST_REPEAT = 1000;

// A pixelart-playlist/1 document (docs/format/playlist-v1.md).
class Playlist
{
public:
  // Parses and validates a playlist. Returns false on any error. Disabled
  // items are dropped, so items() lists exactly what to play, in order.
  bool load(const char *json, size_t length, std::vector<Diagnostic> &diagnostics);

  const std::vector<PlaylistItem> &items() const { return items_; }

private:
  std::vector<PlaylistItem> items_;
};

// True if `id` is a valid animation, playlist or schedule ID (file name without extension).
bool is_valid_id(const char *id);

// Limits from docs/format/schedule-v1.md#limits. MAX_SCHEDULE_PLAYLISTS also bounds the `playlists` setting.
constexpr size_t MAX_SCHEDULE_FILE_SIZE = 16 * 1024;
constexpr size_t MAX_SCHEDULE_ENTRIES = 64;
constexpr size_t MAX_SCHEDULE_PLAYLISTS = 8;
constexpr size_t MAX_SCHEDULE_WINDOWS_PER_ENTRY = 8;
constexpr size_t MAX_SCHEDULE_WINDOWS = 64;
constexpr int MIN_SCHEDULE_YEAR = 2000;
constexpr int MAX_SCHEDULE_YEAR = 2999;
// Limit from docs/format/play-v1.md#limits. The playlists of a play file are bounded by MAX_SCHEDULE_PLAYLISTS.
constexpr size_t MAX_PLAY_FILE_SIZE = 1024;

// A local date of the Gregorian calendar.
struct LocalDate
{
  uint16_t year = 0;
  uint8_t month = 0;
  uint8_t day = 0;
};

inline bool operator==(const LocalDate &a, const LocalDate &b)
{
  return a.year == b.year && a.month == b.month && a.day == b.day;
}
inline bool operator!=(const LocalDate &a, const LocalDate &b) { return !(a == b); }

// True for a real date with a year from MIN_SCHEDULE_YEAR to MAX_SCHEDULE_YEAR.
bool is_schedule_date(const LocalDate &date);

// One end of a schedule entry. A part that is absent is 0.
struct ScheduleEnd
{
  uint16_t year = 0;
  uint8_t month = 0;
  uint8_t day = 0;
};

// A pixelart-schedule/1 or /2 document, parsed into a compact form: each
// playlist ID is kept once, and the entries refer to it by index.
class Schedule
{
public:
  // Parses and validates a schedule. Returns false on any error; a failed load leaves the schedule empty.
  bool load(const char *json, size_t length, std::vector<Diagnostic> &diagnostics,
            const char *expected_format = "pixelart-schedule/1");

  std::vector<std::string> fallback() const { return names(fallback_, fallback_count_); }
  size_t entry_count() const { return entries_.size(); }
  const ScheduleEnd &from(size_t entry) const { return entries_[entry].from; }
  const ScheduleEnd &to(size_t entry) const { return entries_[entry].to; }
  std::vector<std::string> playlists(size_t entry) const
  {
    return names(entries_[entry].playlists, entries_[entry].count);
  }
  std::vector<std::string> playlists_at(size_t entry, uint16_t minute) const;
  bool timed() const { return !windows_.empty(); }
  bool is_v2() const { return v2_; }
  size_t window_count() const { return windows_.size(); }
  size_t window_count(size_t entry) const { return entries_[entry].window_count; }
  std::vector<std::string> window_playlists(size_t entry, size_t window) const
  {
    return names(windows_[entries_[entry].first_window + window].playlists,
                 windows_[entries_[entry].first_window + window].count);
  }
  std::vector<std::string> window_playlists(size_t window) const
  {
    return names(windows_[window].playlists, windows_[window].count);
  }

  // Index of the entry that wins on `date` by the rules of docs/format/schedule-v1.md#which-entry-wins,
  // or -1 when no entry matches. A tie goes to the first tied entry in the file. Looks at each entry once.
  int winner(const LocalDate &date) const;

private:
  struct Entry
  {
    ScheduleEnd from, to;
    uint8_t parts = 0; // PART_* bits, the same on both ends
    uint8_t count = 0;
    uint8_t first_window = 0;
    uint8_t window_count = 0;
    uint16_t playlists[MAX_SCHEDULE_PLAYLISTS] = {};
  };

  struct Window
  {
    uint16_t from = 0, to = 0;
    uint8_t count = 0;
    uint16_t playlists[MAX_SCHEDULE_PLAYLISTS] = {};
  };

  struct Loader; // the parsing of load(), in schedule.cpp

  std::vector<std::string> names(const uint16_t *indexes, size_t count) const;

  std::vector<std::string> ids_; // every playlist ID the file names, once
  std::vector<Entry> entries_;
  std::vector<Window> windows_;
  bool v2_ = false;
  uint8_t fallback_count_ = 0;
  uint16_t fallback_[MAX_SCHEDULE_PLAYLISTS] = {};
};

// The playlist the board plays when its choice has no list left to play (docs/format/playlist-v1.md).
constexpr const char *DEFAULT_PLAYLIST_ID = "default";
// The schedule the board's own rule uses when nothing else chooses one.
constexpr const char *DEFAULT_SCHEDULE_ID = "default";

// What the release says Automatic plays (docs/format/play-v1.md): a schedule, or 1 to MAX_SCHEDULE_PLAYLISTS
// playlists, or nothing. The IDs are valid and a list holds none twice.
struct ServerChoice
{
  std::string schedule;               // the schedule it names, empty when it names playlists or nothing
  std::vector<std::string> playlists; // the playlists it names, empty when it names a schedule or nothing

  bool is_none() const { return schedule.empty() && playlists.empty(); }
  bool operator==(const ServerChoice &other) const
  {
    return schedule == other.schedule && playlists == other.playlists;
  }
  bool operator!=(const ServerChoice &other) const { return !(*this == other); }
};

// The rules of docs/format/playlist-v1.md#how-the-board-chooses-what-to-play.
enum class PlayMode : uint8_t
{
  Auto,
  Playlists,
  Schedule
};

enum class PlaySource : uint8_t
{
  Server,
  Playlists,
  Schedule,
  Fallback
};

enum class PlayReason : uint8_t
{
  Playlists,
  Schedule,
  Fallback,
  NoTime,
  NoSchedule
};

// `server`, `playlists`, `schedule` or `fallback`.
const char *play_source_name(PlaySource source);

// `playlists`, `schedule`, `fallback`, `no_time` or `no_schedule`.
const char *play_reason_name(PlayReason reason);

struct PlayChoice
{
  PlaySource source = PlaySource::Fallback;
  PlayReason reason = PlayReason::NoSchedule;
  std::string schedule; // the schedule the list comes from, empty when none
  int entry = -1;       // the winning entry, -1 when none won
  bool schedule_v2 = false;
  bool timed = false;
  std::vector<std::string> playlists;
  int playing = -1; // index in `playlists` of the first playable playlist, -1: every animation plays
};

// The valid stored schedule `id`, or null. The result stays valid until the next call, so the board keeps one
// schedule in memory at a time.
using ScheduleLookup = std::function<const Schedule *(const std::string &id)>;

// What the board plays. `user`, `user_schedule` and `mode` are the settings `playlists`, `schedule` and `play`;
// `server` is the server choice; `schedule_by_id` finds a valid stored schedule and is called at most twice (the
// named schedule, then `default`), never again for a `default` it did not find; `date` is the local date or null
// while the time is not known; `playable` says whether the board can play a playlist. Resolves one date: never
// loops over days or years.
PlayChoice choose_playlists(PlayMode mode, const std::vector<std::string> &user, const std::string &user_schedule,
                            const ServerChoice &server, const ScheduleLookup &schedule_by_id, const LocalDate *date,
                            const std::function<bool(const std::string &)> &playable, int minute = -1);

// Plays an animation frame by frame. The animation must outlive the player.
class Player
{
public:
  explicit Player(const Animation &animation);

  // Starts again from the first frame.
  void restart();

  // Renders the next frame. Returns false when the timeline is over.
  bool next(Frame &frame);

  // The timeline item and the repetition of the frame next() rendered last. False before the first frame and
  // after the end.
  bool position(uint32_t &item, uint32_t &repetition) const;

  // Renders repetition `repetition` of the timeline item `item`, which must be a frame. False, with `frame`
  // unchanged, when it is not one or has fewer repetitions.
  bool render_at(uint32_t item, uint32_t repetition, Frame &frame) const;

private:
  struct Level
  {
    uint32_t first, size, pos;
    uint16_t done, total;
  };

  struct Transform;
  void render(const Animation::Item &item, uint32_t k, Frame &frame) const;

  // Calls plot(x, y, color) for every point of a sprite, in the sprite's own
  // coordinates. Parts of a composite are shifted by their position in it.
  // Depth is bounded by MAX_COMPOSITE_DEPTH, checked at load.
  template <typename Plot> static void walk(const Animation &a, const Animation::Sprite &s, int dx, int dy, Plot &&plot)
  {
    for (const Animation::Point &p : s.points)
      plot(p.x + dx, p.y + dy, p.color);
    for (const Animation::Part &part : s.parts)
    {
      const Animation::Pos at = a.part_position(part);
      walk(a, a.sprites_[part.sprite], dx + at.x, dy + at.y, plot);
    }
  }

  const Animation &animation_;
  std::vector<Level> stack_;
  const Animation::Item *frame_ = nullptr;
  uint32_t repetition_ = 0;
};

} // namespace pixelart
