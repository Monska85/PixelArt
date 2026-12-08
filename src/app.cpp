// SPDX-License-Identifier: GPL-3.0-or-later

#include "app.h"

#include <server_choice.h>

#include <algorithm>
#include <cstring>
#include <set>
#include <utility>

#include "firmware.h"
#include "pixel_art.h"
#include "platform.h"
#include "power.h"
#include "protocol.h"
#include "settings.h"
#include "storage.h"
#include "task_sync.h"
#include "update_icon.h"
#include "updates.h"

namespace
{

const char *JSON_SUFFIX = ".json";
const char *BUSY_CODE = "busy";
constexpr uint32_t NO_ANIMATIONS_MS = 2000;
// How long the player waits before it tries again when an update connection holds the memory.
constexpr uint32_t BUSY_RETRY_MS = 200;
// How long a playlist that played nothing for lack of memory is left out of the choice before it is tried again.
constexpr uint64_t MEMORY_RETRY_US = 60 * 1000000ULL;
// Distinct problems remembered by report_once; beyond this they are not
// printed again, so the memory used stays bounded.
constexpr size_t MAX_REPORTED = 64;
// A frame this far behind its schedule starts a new schedule instead of
// catching up with a burst of frames.
constexpr uint64_t MAX_LAG_US = 1000000;

// What the board plays: the list of docs/format/playlist-v1.md#how-the-board-chooses-what-to-play and what it
// was chosen from.
struct Choice
{
  bool made = false;
  pixelart::PlayMode mode = pixelart::PlayMode::Auto;
  pixelart::PlayChoice play;
  pixelart::ServerChoice server; // the server choice it was made with, whatever the list was chosen from
  // The list comes from a schedule: the choice depends on the local date, which it was made for.
  bool dated = false;
  bool date_known = false;
  pixelart::LocalDate date;
  bool minute_known = false;
  uint16_t minute = 0;
};

Choice newest;            // the latest choice, the one `status` reports
Choice applied;           // the choice the player plays
bool choose_again = true; // a setting, a file or the time changed since `newest` was made
bool in_pass = false;     // play_from_storage() runs: the end of an animation may change the list
bool leave_list = false;  // the list changed: play_from_storage() returns after the current animation

// Where the player is in `applied`. A new list, or a request to restart it, starts again from reset().
struct Place
{
  bool restart_list = false; // a playlist was stored or deleted: the list starts again
  size_t index = 0;          // the playlist of `applied` the player is at, at most its size
  int current = -1;          // the playlist of `applied` that plays, -1 before one starts
  size_t item = 0;           // the item of that playlist that plays next
  bool pass_played = false;  // an animation of the list played in this pass

  void reset() { *this = Place(); }
};
Place place;

// Playlists that played nothing since the last event, so the next choice falls back past them. Each ID is in
// it once, so it holds at most the distinct playlists a choice can list. A new list keeps it: the fallback is
// chosen past these playlists.
std::vector<std::string> skipped;

void skip(const std::string &id)
{
  if (std::find(skipped.begin(), skipped.end(), id) == skipped.end())
    skipped.push_back(id);
}

// Playlists that played nothing only for lack of memory, which depends on the moment: the choice leaves them out
// until MEMORY_RETRY_US after the first of them, then tries them again. An event tries them again at once. Each ID
// is in it once, as in `skipped`.
std::vector<std::string> memory_skipped;
uint64_t memory_retry_us = 0; // when memory_skipped is tried again

// A memory retry leaves the list that plays for the playlists it tries again. When they play nothing again and the
// board falls back to the list it left, the list goes on from its place instead of starting again.
bool memory_retried = false; // the newest choice comes from a memory retry: the next new list may leave `resume`
bool resume_saved = false;   // `resume` holds the list a memory retry left and the place it was at
Choice resume;
Place resume_place;

void skip_for_memory(const std::string &id)
{
  if (memory_skipped.empty())
    memory_retry_us = platform::now_us() + MEMORY_RETRY_US;
  if (std::find(memory_skipped.begin(), memory_skipped.end(), id) == memory_skipped.end())
    memory_skipped.push_back(id);
}

bool is_skipped(const std::string &id)
{
  return std::find(skipped.begin(), skipped.end(), id) != skipped.end() ||
         std::find(memory_skipped.begin(), memory_skipped.end(), id) != memory_skipped.end();
}

// An event: every skipped playlist is tried again at the next choice, and a list left by a memory retry starts
// again from its first playlist, as every new list does.
void clear_skipped()
{
  skipped.clear();
  memory_skipped.clear();
  memory_retried = false;
  resume_saved = false;
}

// Deadline of the frame being waited for. Each frame's deadline follows the
// previous one, so a command that delays one frame does not shift the frames
// after it, and the schedule does not drift.
uint64_t deadline_us = 0;
bool has_deadline = false;

// Starts a new schedule at the next wait: the first frame of an animation.
void restart_schedule() { has_deadline = false; }

void show_update_icon();

// Waits for the end of a frame of `ms` milliseconds, handling protocol
// commands meanwhile. A command that runs long delays this frame only.
void wait(uint32_t ms)
{
  uint64_t now = platform::now_us();
  if (!has_deadline || now > deadline_us + MAX_LAG_US)
    deadline_us = now;
  has_deadline = true;
  deadline_us += (uint64_t)ms * 1000;
  for (;;)
  {
    protocol::poll();
    updates::poll();
    if (updates::firmware_installing())
    {
      show_update_icon();
      return; // the animation's schedule is gone
    }
    now = platform::now_us();
    if (now >= deadline_us)
      return;
    platform::wait_us(deadline_us - now);
  }
}

// Sets the brightness the LEDs receive for an animation's percentage and power scale, and returns it.
uint8_t apply_brightness(uint8_t percent, uint8_t power_scale = pixelart::POWER_FULL_SCALE)
{
  const uint8_t target =
      pixelart::power_brightness(pixelart::effective_brightness(settings::brightness(), percent), power_scale);
  if (matrix.getBrightness() != target)
    matrix.setBrightness(target);
  return target;
}

bool restart_pending()
{
#ifdef PIXELART_SIM
  return firmware::sim_restart_requested(); // the simulated board does not restart by itself
#else
  return false;
#endif
}

// The update icon is shown again this often, so the network task, which writes the firmware to flash only
// after a frame, never waits long. The picture is drawn only when it changes.
constexpr uint64_t ICON_FRAME_US = 25000;

// Shows the update icon, at the brightness of the board's setting, for as long as a firmware installs.
// The animation stops. It resumes with a new schedule when the installation fails; when it succeeds the
// board restarts and this does not return.
void show_update_icon()
{
  power::icon_started(); // no animation frame is on the matrix meanwhile
  int drawn_progress = -1;
  int drawn_brightness = -1;
  while (updates::firmware_installing() && !restart_pending())
  {
    apply_brightness(100);
    const uint8_t progress = updates::firmware_progress();
    if (progress != drawn_progress || matrix.getBrightness() != drawn_brightness)
    {
      for (int y = 0; y < update_icon::SIZE; y++)
        for (int x = 0; x < update_icon::SIZE; x++)
        {
          const uint32_t c = update_icon::pixel(x, y, progress);
          matrix.drawPixel(x, y, Adafruit_NeoMatrix::Color(c >> 16, c >> 8, c));
        }
      matrix.show();
      drawn_progress = progress;
      drawn_brightness = matrix.getBrightness();
    }
    task_sync::frame_shown();
    // platform::wait_us returns after about a millisecond on the board, so wait out the whole period.
    const uint64_t period_end = platform::now_us() + ICON_FRAME_US;
    for (;;)
    {
      protocol::poll();
      updates::poll();
      const uint64_t now = platform::now_us();
      if (now >= period_end || !updates::firmware_installing() || restart_pending())
        break;
      platform::wait_us(period_end - now);
    }
  }
  power::icon_ended();
  restart_schedule();
}

// Reports each problem once per boot, so a broken file does not flood the
// serial port on every pass of the playlist.
void report_once(const std::string &file, const std::vector<pixelart::Diagnostic> &diagnostics)
{
  static std::set<std::string> reported;
  for (const pixelart::Diagnostic &d : diagnostics)
  {
    if (d.severity != pixelart::Severity::Error || reported.size() >= MAX_REPORTED)
      continue;
    std::string line = file + ": " + d.code + (d.where.empty() ? "" : " at " + d.where) + ": " + d.message;
    if (reported.insert(line).second)
      Serial.printf("pixelart: %s\n", line.c_str());
  }
}

// Whether a load failed only because an update connection holds the memory: nothing is wrong with the file.
bool is_busy(const std::vector<pixelart::Diagnostic> &diagnostics)
{
  return !diagnostics.empty() && diagnostics.front().code == BUSY_CODE;
}

// Reads a file for the engine, turning read failures into diagnostics.
bool read_for_engine(const std::string &file, size_t max_size, storage::Buffer &buffer,
                     std::vector<pixelart::Diagnostic> &diagnostics)
{
  switch (storage::read(file, buffer, max_size))
  {
  case storage::ReadResult::Ok:
    return true;
  case storage::ReadResult::Missing:
    diagnostics.push_back({pixelart::Severity::Error, "missing_file", "", "the file does not exist"});
    return false;
  case storage::ReadResult::TooLarge:
    diagnostics.push_back({pixelart::Severity::Error, "limit_exceeded", "",
                           "file larger than " + std::to_string(max_size / 1024) + " KiB"});
    return false;
  case storage::ReadResult::OutOfMemory:
    diagnostics.push_back(
        {pixelart::Severity::Error, pixelart::OUT_OF_MEMORY_CODE, "", "not enough free memory to read the file"});
    return false;
  case storage::ReadResult::Unreadable:
    diagnostics.push_back({pixelart::Severity::Error, "unreadable", "", "the file exists but could not be read"});
    return false;
  }
  return false;
}

std::vector<std::string> json_names(const char *folder)
{
  std::vector<std::string> names;
  const size_t suffix = strlen(JSON_SUFFIX);
  for (const std::string &name : storage::list(folder))
    if (name.size() > suffix && name.compare(name.size() - suffix, suffix, JSON_SUFFIX) == 0)
    {
      std::string id = name.substr(0, name.size() - suffix);
      if (pixelart::is_valid_id(id.c_str()))
        names.push_back(id);
    }
  return names;
}

// Draws a frame of an animation: repetition `repetition` of its timeline item `item`.
void draw(const pixelart::Frame &frame, uint8_t percent, uint32_t item, uint32_t repetition)
{
  const uint8_t brightness = apply_brightness(percent, power::current_scale());
  matrix.fillScreen(0);
  for (int y = 0; y < pixelart::CANVAS_HEIGHT; y++)
    for (int x = 0; x < pixelart::CANVAS_WIDTH; x++)
    {
      pixelart::Rgb c = frame.pixels[y][x];
      if (c)
        matrix.drawPixel(x, y, Adafruit_NeoMatrix::Color(c >> 16, c >> 8, c));
    }
  power::frame_shown(item, repetition, brightness); // before show(): a brownout during it finds this frame
  matrix.show();
  task_sync::frame_shown();
  firmware::first_frame_shown();
  wait(frame.ms);
}

// A dim question mark, shown when the board has nothing to play.
void show_no_animations()
{
  static const uint8_t QUESTION_MARK[][2] = {{6, 4}, {7, 3}, {8, 3}, {9, 4}, {9, 5}, {8, 6}, {7, 7}, {7, 8}, {7, 11}};
  power::animation_stopped();
  apply_brightness(pixelart::DEFAULT_BRIGHTNESS_PERCENT);
  restart_schedule();
  matrix.fillScreen(0);
  for (const auto &p : QUESTION_MARK)
    matrix.drawPixel(p[0], p[1], Adafruit_NeoMatrix::Color(96, 96, 96));
  matrix.show();
  task_sync::frame_shown();
  firmware::first_frame_shown();
  wait(NO_ANIMATIONS_MS);
}

} // namespace

pixelart::Frame &frame_buffer()
{
  static pixelart::Frame frame; // 1 KiB: kept off the loop task's small stack
  return frame;
}

std::string animation_file(const std::string &id) { return std::string(ANIMATIONS_FOLDER) + "/" + id + JSON_SUFFIX; }

std::string playlist_file(const std::string &name) { return std::string(PLAYLISTS_FOLDER) + "/" + name + JSON_SUFFIX; }

std::string schedule_file(const std::string &id) { return std::string(SCHEDULES_FOLDER) + "/" + id + JSON_SUFFIX; }
std::string schedule_v2_file(const std::string &id)
{
  return std::string(SCHEDULES_V2_FOLDER) + "/" + id + JSON_SUFFIX;
}

std::string play_file(const std::string &id) { return std::string(PLAY_FOLDER) + "/" + id + JSON_SUFFIX; }

std::vector<std::string> stored_animations() { return json_names(ANIMATIONS_FOLDER); }

std::vector<std::string> stored_playlists() { return json_names(PLAYLISTS_FOLDER); }

std::vector<std::string> stored_schedules() { return json_names(SCHEDULES_FOLDER); }
std::vector<std::string> stored_schedules_v2() { return json_names(SCHEDULES_V2_FOLDER); }

std::vector<std::string> stored_play_files() { return json_names(PLAY_FOLDER); }

bool load_stored_animation(const std::string &id, pixelart::Animation &animation,
                           std::vector<pixelart::Diagnostic> &diagnostics)
{
  task_sync::HeapLock lock(task_sync::Owner::Loop);
  if (!lock.held())
  {
    diagnostics.push_back({pixelart::Severity::Error, BUSY_CODE, "", "an update holds the memory"});
    return false;
  }
  storage::Buffer buffer;
  if (!read_for_engine(animation_file(id), pixelart::MAX_FILE_SIZE, buffer, diagnostics))
    return false;
  return animation.load(buffer.data.get(), buffer.size, diagnostics);
}

bool load_stored_playlist(const std::string &name, pixelart::Playlist &playlist,
                          std::vector<pixelart::Diagnostic> &diagnostics, task_sync::Wait wait)
{
  task_sync::HeapLock lock(task_sync::Owner::Loop, wait);
  if (!lock.held())
  {
    diagnostics.push_back({pixelart::Severity::Error, BUSY_CODE, "", "an update holds the memory"});
    return false;
  }
  storage::Buffer buffer;
  if (!read_for_engine(playlist_file(name), pixelart::MAX_PLAYLIST_FILE_SIZE, buffer, diagnostics))
    return false;
  return playlist.load(buffer.data.get(), buffer.size, diagnostics);
}

namespace
{

bool same_list(const Choice &a, const Choice &b)
{
  return a.play.playlists == b.play.playlists && (a.play.playing < 0) == (b.play.playing < 0);
}

// Whether the local date is not the one `choice` was made for: local midnight, or the time became known or
// was forgotten. A comparison, cheap enough for the end of every animation.
bool date_moved(const Choice &choice)
{
  pixelart::LocalDate today;
  uint16_t minute = 0;
  const bool known = updates::local_datetime(today, minute);
  if (known != choice.date_known || (known && today != choice.date))
    return true;
  if (!choice.play.timed)
    return false;
  const bool minute_known = known;
  return minute_known != choice.minute_known || (minute_known && minute != choice.minute);
}

// A moved date is an event: the board chooses again, and tries the skipped playlists again. The same list keeps
// its position.
void notice_date(const Choice &choice)
{
  if (choice.made && choice.dated && date_moved(choice))
  {
    choose_again = true;
    clear_skipped();
  }
}

// When the playlists left out for lack of memory are due, the board chooses again with them.
void notice_memory_retry()
{
  if (!memory_skipped.empty() && platform::now_us() >= memory_retry_us)
  {
    memory_skipped.clear();
    choose_again = true;
    memory_retried = true;
  }
}

// After `file` failed to load: true when an update holds the memory. Otherwise reports the problem once,
// unless the file is missing, which is normal for a playlist or the schedule.
bool load_failed_busy(const std::string &file, const std::vector<pixelart::Diagnostic> &diagnostics)
{
  if (is_busy(diagnostics))
    return true;
  if (diagnostics.empty() || diagnostics.front().code != "missing_file")
    report_once(file, diagnostics);
  return false;
}

// Loads the schedule `id`. False when there is no valid one, and `busy` when an update holds the memory.
bool load_schedule(const std::string &id, pixelart::Schedule &schedule, bool &busy, task_sync::Wait wait)
{
  std::vector<pixelart::Diagnostic> diagnostics;
  if (load_stored_schedule_v2(id, schedule, diagnostics, wait))
    return true;
  if (load_failed_busy(schedule_v2_file(id), diagnostics))
  {
    busy = true;
    return false;
  }
  diagnostics.clear();
  if (load_stored_schedule(id, schedule, diagnostics, wait))
    return true;
  if (load_failed_busy(schedule_file(id), diagnostics))
    busy = true;
  return false;
}

pixelart::PlayMode play_mode(const std::string &play)
{
  if (play == settings::PLAY_PLAYLISTS)
    return pixelart::PlayMode::Playlists;
  return play == settings::PLAY_SCHEDULE ? pixelart::PlayMode::Schedule : pixelart::PlayMode::Auto;
}

const char *play_mode_name(pixelart::PlayMode mode)
{
  switch (mode)
  {
  case pixelart::PlayMode::Playlists:
    return settings::PLAY_PLAYLISTS;
  case pixelart::PlayMode::Schedule:
    return settings::PLAY_SCHEDULE;
  case pixelart::PlayMode::Auto:
    break;
  }
  return settings::PLAY_AUTO;
}

// Whether a playlist is valid and has an item whose animation is stored. `busy` when an update holds the memory,
// `out_of_memory` when the board lacked the memory to read or parse the playlist.
bool playlist_playable(const std::string &id, bool &busy, bool &out_of_memory, task_sync::Wait wait)
{
  pixelart::Playlist playlist;
  std::vector<pixelart::Diagnostic> diagnostics;
  if (!load_stored_playlist(id, playlist, diagnostics, wait))
  {
    if (load_failed_busy(playlist_file(id), diagnostics))
      busy = true;
    else
      out_of_memory = pixelart::ran_out_of_memory(diagnostics);
    return false;
  }
  for (const pixelart::PlaylistItem &item : playlist.items())
    if (storage::exists(animation_file(item.animation)))
      return true;
  return false;
}

// Chooses what to play into `newest`. False, with `newest` unchanged, when an update holds the memory: the
// files are read again at the next try. `wait` says how long each file read waits for that memory. See
// choose_without_waiting() for the choices that must not wait.
bool make_choice(task_sync::Wait wait = task_sync::Wait::Limited)
{
  const settings::Values &values = settings::current();
  Choice choice;
  choice.made = true;
  choice.mode = play_mode(values.play);
  bool busy = false;
  choice.server = load_server_choice(busy, wait);
  if (busy)
    return false;
  // One schedule at a time: the resolver asks for the named one, then `default`, and the first is freed first.
  pixelart::Schedule schedule;
  auto find_schedule = [&](const std::string &id) -> const pixelart::Schedule *
  {
    schedule = pixelart::Schedule();
    return !busy && load_schedule(id, schedule, busy, wait) ? &schedule : nullptr;
  };
  pixelart::LocalDate date;
  uint16_t minute = 0;
  const bool date_known = updates::local_datetime(date, minute);
  const bool minute_known = date_known;
  // A playlist can come up more than once (in an entry, the fallback and `default`): each is read once.
  std::vector<std::pair<std::string, bool>> seen;
  auto playable = [&](const std::string &id)
  {
    for (const auto &known : seen)
      if (known.first == id)
        return known.second;
    bool out_of_memory = false;
    const bool ok = !busy && !is_skipped(id) && playlist_playable(id, busy, out_of_memory, wait);
    if (out_of_memory)
      skip_for_memory(id); // left out of the choice until its retry, as when it plays nothing for lack of memory
    seen.emplace_back(id, ok);
    return ok;
  };
  choice.play = pixelart::choose_playlists(choice.mode, values.playlists, values.schedule, choice.server, find_schedule,
                                           date_known ? &date : nullptr, playable, minute_known ? minute : -1);
  if (busy)
    return false;
  choice.dated = !choice.play.schedule.empty();
  if (choice.dated)
  {
    choice.date_known = date_known;
    choice.date = date;
    choice.minute_known = minute_known;
    choice.minute = minute;
  }
  newest = std::move(choice);
  choose_again = false;
  updates::set_schedule_needs_time(newest.dated);
  return true;
}

// make_choice() for `status` and between two animations of a list, which never wait for the memory an update
// holds: the choice is made again later. The check skips the reads at once; the zero wait covers an update
// that takes the memory right after it.
bool choose_without_waiting() { return !task_sync::network_holds_lock() && make_choice(task_sync::Wait::None); }

// Called when an animation ends while the player plays its list: notices local midnight, chooses again when
// something changed, and says whether the player must leave its place for a new list.
bool list_changed()
{
  if (!in_pass)
    return false;
  notice_date(newest);
  notice_memory_retry();
  // When an update holds the memory, the choice is tried again when the next animation ends.
  if (choose_again && !choose_without_waiting())
    return false;
  return place.restart_list || !same_list(newest, applied);
}

// Plays every valid animation in alphabetical order of ID, or shows the "no animations" image.
void play_every_animation()
{
  bool played = false;
  for (const std::string &id : stored_animations())
  {
    played = play_stored_animation(id) || played;
    if (leave_list)
      return;
  }
  if (!played)
    show_no_animations();
}

} // namespace

bool load_stored_schedule(const std::string &id, pixelart::Schedule &schedule,
                          std::vector<pixelart::Diagnostic> &diagnostics, task_sync::Wait wait)
{
  task_sync::HeapLock lock(task_sync::Owner::Loop, wait);
  if (!lock.held())
  {
    diagnostics.push_back({pixelart::Severity::Error, BUSY_CODE, "", "an update holds the memory"});
    return false;
  }
  storage::Buffer buffer;
  if (!read_for_engine(schedule_file(id), pixelart::MAX_SCHEDULE_FILE_SIZE, buffer, diagnostics))
    return false;
  return schedule.load(buffer.data.get(), buffer.size, diagnostics);
}

bool load_stored_schedule_v2(const std::string &id, pixelart::Schedule &schedule,
                             std::vector<pixelart::Diagnostic> &diagnostics, task_sync::Wait wait)
{
  task_sync::HeapLock lock(task_sync::Owner::Loop, wait);
  if (!lock.held())
  {
    diagnostics.push_back({pixelart::Severity::Error, BUSY_CODE, "", "an update holds the memory"});
    return false;
  }
  storage::Buffer buffer;
  if (!read_for_engine(schedule_v2_file(id), pixelart::MAX_SCHEDULE_FILE_SIZE, buffer, diagnostics))
    return false;
  return schedule.load(buffer.data.get(), buffer.size, diagnostics, "pixelart-schedule/2");
}

bool load_stored_play(const std::string &id, pixelart::ServerChoice &choice,
                      std::vector<pixelart::Diagnostic> &diagnostics, task_sync::Wait wait)
{
  task_sync::HeapLock lock(task_sync::Owner::Loop, wait);
  if (!lock.held())
  {
    diagnostics.push_back({pixelart::Severity::Error, BUSY_CODE, "", "an update holds the memory"});
    return false;
  }
  storage::Buffer buffer;
  if (!read_for_engine(play_file(id), pixelart::MAX_PLAY_FILE_SIZE, buffer, diagnostics))
    return false;
  return pixelart::load_play_file(buffer.data.get(), buffer.size, choice, diagnostics);
}

pixelart::ServerChoice load_server_choice(bool &busy, task_sync::Wait wait)
{
  pixelart::ServerChoice choice;
  std::vector<pixelart::Diagnostic> diagnostics;
  if (load_stored_play(SERVER_CHOICE_PLAY_FILE, choice, diagnostics, wait))
    return choice;
  // A missing file is no server choice, and an invalid one is reported once.
  if (load_failed_busy(play_file(SERVER_CHOICE_PLAY_FILE), diagnostics))
    busy = true;
  return {};
}

namespace
{

// What became of an animation's turn.
enum class AnimationOutcome
{
  Played,      // it played, or an update held the memory, which counts as played
  Failed,      // it is missing or invalid
  OutOfMemory, // it did not fit in the free memory: it may play at its next turn
};

AnimationOutcome play_animation(const std::string &id, uint16_t times)
{
  pixelart::Animation animation;
  std::vector<pixelart::Diagnostic> diagnostics;
  if (!load_stored_animation(id, animation, diagnostics))
  {
    if (is_busy(diagnostics))
    {
      // The last frame stays on the matrix. Counted as played, so the playlist is not given up.
      restart_schedule();
      wait(BUSY_RETRY_MS);
      return AnimationOutcome::Played;
    }
    report_once(animation_file(id), diagnostics);
    return pixelart::ran_out_of_memory(diagnostics) ? AnimationOutcome::OutOfMemory : AnimationOutcome::Failed;
  }

  pixelart::Frame &frame = frame_buffer();
  uint8_t power_scale = pixelart::POWER_FULL_SCALE;
  if (power::limit_active()) // the only cost of power protection while its limit is off
    power_scale = power::scale_for(
        id, animation, pixelart::effective_brightness(settings::brightness(), animation.brightness()), frame);
  power::animation_started(id, power_scale);
  pixelart::Player player(animation);
  restart_schedule();
  for (uint16_t i = 0; i < times; i++)
  {
    player.restart();
    uint32_t item = 0, repetition = 0;
    while (player.next(frame))
    {
      // position() cannot fail right after next(); if it did, UINT32_MAX leaves the marker without a frame
      // (power::detail::write_marker_frame).
      if (!player.position(item, repetition))
        item = repetition = UINT32_MAX;
      draw(frame, animation.brightness(), item, repetition);
    }
    if (list_changed())
    {
      leave_list = true;
      break; // the list changed: leave the repeats
    }
  }
  power::animation_stopped();
  return AnimationOutcome::Played;
}

} // namespace

bool play_stored_animation(const std::string &id, uint16_t times)
{
  return play_animation(id, times) == AnimationOutcome::Played;
}

void request_choice_and_restart()
{
  choose_again = true;
  place.restart_list = true;
  clear_skipped();
}

void request_choice()
{
  choose_again = true;
  clear_skipped();
}

bool choice_pending() { return choose_again || place.restart_list || (applied.made && !same_list(newest, applied)); }

size_t skipped_playlist_count() { return skipped.size(); }

size_t memory_skipped_playlist_count() { return memory_skipped.size(); }

void refresh_choice()
{
  // The time became known or local midnight passed: `status` reports the newest list at once.
  notice_date(newest);
  notice_memory_retry();
  if (!newest.made || choose_again)
    choose_without_waiting();
}

PlayStatus play_status()
{
  PlayStatus status;
  if (!newest.made)
  {
    // The first choice could not be made at boot: what the setting asks for, as without a schedule, and nothing
    // playing yet.
    bool busy = false;
    status.server_choice = load_server_choice(busy, task_sync::Wait::None);
    const settings::Values &values = settings::current();
    const pixelart::PlayMode mode = play_mode(values.play);
    status.mode = play_mode_name(mode);
    if (mode == pixelart::PlayMode::Playlists)
    {
      status.source = pixelart::PlaySource::Playlists;
      status.reason = pixelart::PlayReason::Playlists;
      status.playlists = values.playlists;
    }
    else
      status.playlists = {settings::DEFAULT_PLAYLIST};
    return status;
  }
  status.mode = play_mode_name(newest.mode);
  status.server_choice = newest.server;
  status.source = newest.play.source;
  status.schedule = newest.play.schedule;
  status.schedule_v2 = newest.play.schedule_v2;
  status.reason = newest.play.reason;
  status.entry = newest.play.entry;
  status.playlists = newest.play.playlists;
  // The playlist that plays, or the one that starts when the current animation ends.
  int playing = newest.play.playing;
  if (applied.made && !place.restart_list && same_list(newest, applied) && applied.play.playing >= 0 &&
      place.current >= 0)
    playing = place.current;
  if (playing >= 0)
    status.playing = newest.play.playlists[playing];
  return status;
}

void begin_player()
{
  newest = Choice();
  applied = Choice();
  choose_again = true;
  in_pass = false;
  leave_list = false;
  place.reset();
  clear_skipped();
  make_choice();
}

namespace
{

enum class PlaylistOutcome
{
  Played,      // an animation of it played
  Skipped,     // it is missing, invalid, or nothing of it plays now
  OutOfMemory, // nothing of it played, and the memory was short for it or for one of its animations
  Busy,        // an update holds the memory: it is read again at the next pass
  Left,        // the list changed while it played
};

// Plays the playlist `id`, at `place.index` of `applied`, in full.
PlaylistOutcome play_playlist(const std::string &id)
{
  pixelart::Playlist playlist;
  std::vector<pixelart::Diagnostic> diagnostics;
  if (!load_stored_playlist(id, playlist, diagnostics))
  {
    if (load_failed_busy(playlist_file(id), diagnostics))
      return PlaylistOutcome::Busy;
    return pixelart::ran_out_of_memory(diagnostics) ? PlaylistOutcome::OutOfMemory : PlaylistOutcome::Skipped;
  }
  place.current = (int)place.index;
  // A place restored after a memory retry goes on with the next item: the items before it played.
  bool played = place.item > 0, out_of_memory = false;
  const std::vector<pixelart::PlaylistItem> &items = playlist.items();
  while (place.item < items.size())
  {
    const pixelart::PlaylistItem &item = items[place.item++];
    switch (play_animation(item.animation, item.repeat))
    {
    case AnimationOutcome::Played:
      played = true;
      break;
    case AnimationOutcome::Failed:
      break;
    case AnimationOutcome::OutOfMemory:
      out_of_memory = true; // only this turn: the animation is loaded again at its next turn
      break;
    }
    if (leave_list)
      return PlaylistOutcome::Left;
  }
  place.item = 0;
  if (played)
    return PlaylistOutcome::Played;
  return out_of_memory ? PlaylistOutcome::OutOfMemory : PlaylistOutcome::Skipped;
}

// The place in `newest`, which is a new list for the player, or a list to start again. A list that a memory retry
// left is saved with its place. When the playlists retried play nothing and the board falls back to that list, it
// goes on from that place, so the fallback is not started again once a minute while they do not fit.
void choose_place()
{
  if (resume_saved && !place.restart_list && same_list(newest, resume))
  {
    place = resume_place;
    resume_saved = false;
    return;
  }
  resume_saved = memory_retried && applied.made && !place.restart_list;
  if (resume_saved)
  {
    resume = applied;
    resume_place = place;
  }
  place.reset();
}

} // namespace

void play_from_storage()
{
  struct Pass
  {
    Pass() { in_pass = true; }
    ~Pass() { in_pass = false; }
  } pass;
  leave_list = false;
  for (;;)
  {
    // While every animation plays, the board looks at its list again at each pass.
    const bool every_animation = applied.made && applied.play.playing < 0;
    if (every_animation)
      skipped.clear(); // the playlists left out for lack of memory stay out until their retry
    notice_memory_retry();
    if ((!newest.made || choose_again || every_animation) && !make_choice())
    {
      restart_schedule();
      wait(BUSY_RETRY_MS); // the next pass reads the files again
      return;
    }
    if (!applied.made || place.restart_list || !same_list(newest, applied))
      choose_place();
    memory_retried = false;
    applied = newest; // the same list keeps its position
    if (applied.play.playing < 0)
    {
      place.current = -1;
      play_every_animation();
      return;
    }

    for (; place.index < applied.play.playlists.size(); place.index++, place.item = 0)
    {
      const std::string id = applied.play.playlists[place.index];
      switch (play_playlist(id))
      {
      case PlaylistOutcome::Played:
        place.pass_played = true;
        resume_saved = false; // the list plays: a later fallback starts its list again
        break;
      case PlaylistOutcome::Skipped:
        skip(id); // skipped until the next event
        break;
      case PlaylistOutcome::OutOfMemory:
        skip_for_memory(id); // left out of the choice until its retry or the next event
        break;
      case PlaylistOutcome::Busy:
        restart_schedule();
        wait(BUSY_RETRY_MS); // the next pass reads the playlist again
        return;
      case PlaylistOutcome::Left:
        resume_saved = false;
        return;
      }
    }
    place.index = 0;
    const bool any = place.pass_played;
    place.pass_played = false;
    if (any)
      return;
    choose_again = true; // nothing of the list played: the board falls back past it, in this pass
  }
}
