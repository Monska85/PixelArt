// SPDX-License-Identifier: GPL-3.0-or-later

#include "install.h"

#include <server_choice.h>

#include "app.h"
#include "platform.h"
#include "power.h"
#include "storage.h"
#include "task_sync.h"

namespace install
{

namespace
{

// Memory a file needs for validation: one block for the file, and the parsed
// document, which is a small multiple of the file. Rough values to tune with
// the memory measured on the board.
constexpr size_t BLOCK_MARGIN = 1024;
constexpr size_t PARSE_FACTOR = 4;
constexpr size_t PARSE_MARGIN = 8192;

#ifdef PIXELART_SIM
MemoryProbe sim_platform = nullptr; // a test's stand-in for the platform's measure
#endif

Memory platform_memory()
{
#ifdef PIXELART_SIM
  if (sim_platform)
    return sim_platform();
#endif
  return {platform::free_heap(), platform::max_alloc()};
}
MemoryProbe memory_probe = platform_memory;

// Whether platform_memory() measures the heap: always on the board, where an exhausted heap reads 0 and is refused.
// The simulator measures nothing unless a test stands in for the platform.
bool platform_measures()
{
#ifdef PIXELART_SIM
  return sim_platform != nullptr;
#else
  return true;
#endif
}

// The platform's measure, not the probe above: the tests that replace it for the size checks keep the loader's
// check out of their way. The simulator measures nothing, so its loader never refuses an animation for memory.
pixelart::HeapInfo engine_heap()
{
  const Memory now = platform_memory();
  return {now.free, now.largest, platform_measures()};
}

// Whether a failed load ran out of memory, in the parse or in the animation's storage: the file may be fine.
bool ran_out_of_memory(const std::vector<pixelart::Diagnostic> &diagnostics)
{
  for (const pixelart::Diagnostic &d : diagnostics)
    if (d.severity == pixelart::Severity::Error && d.code == "out_of_memory")
      return true;
  return false;
}

} // namespace

Memory memory() { return memory_probe(); }

void begin() { pixelart::set_heap_probe(engine_heap); }

size_t size_limit(Kind kind)
{
  switch (kind)
  {
  case Kind::Animation:
    return pixelart::MAX_FILE_SIZE;
  case Kind::Playlist:
    return pixelart::MAX_PLAYLIST_FILE_SIZE;
  case Kind::Schedule:
  case Kind::ScheduleV2:
    return pixelart::MAX_SCHEDULE_FILE_SIZE;
  case Kind::Play:
    break;
  }
  return pixelart::MAX_PLAY_FILE_SIZE;
}

std::string file_path(Kind kind, const std::string &id)
{
  switch (kind)
  {
  case Kind::Animation:
    return animation_file(id);
  case Kind::Playlist:
    return playlist_file(id);
  case Kind::Schedule:
    return schedule_file(id);
  case Kind::ScheduleV2:
    return schedule_v2_file(id);
  case Kind::Play:
    break;
  }
  return play_file(id);
}

std::vector<std::string> stored_ids(Kind kind)
{
  switch (kind)
  {
  case Kind::Animation:
    return stored_animations();
  case Kind::Playlist:
    return stored_playlists();
  case Kind::Schedule:
    return stored_schedules();
  case Kind::ScheduleV2:
    return stored_schedules_v2();
  case Kind::Play:
    break;
  }
  return stored_play_files();
}

bool memory_fits(size_t size)
{
  const Memory now = memory_probe();
  if (now.free == 0 && now.largest == 0)
    return true;
  return now.largest >= size + BLOCK_MARGIN && now.free >= size * PARSE_FACTOR + PARSE_MARGIN;
}

#ifdef PIXELART_SIM
void set_memory_probe(MemoryProbe probe) { memory_probe = probe ? probe : platform_memory; }

void sim_set_platform_memory(MemoryProbe probe) { sim_platform = probe; }
#endif

Result validate(Kind kind, const std::string &path, std::vector<pixelart::Diagnostic> &diagnostics, Parsed *parsed)
{
  const size_t limit = size_limit(kind);
  task_sync::HeapLock lock(task_sync::Owner::Loop);
  if (!lock.held())
    return Result::OutOfMemory; // an update connection holds the memory
  storage::Buffer buffer;
  switch (storage::read(path, buffer, limit))
  {
  case storage::ReadResult::Ok:
    break;
  case storage::ReadResult::OutOfMemory:
    return Result::OutOfMemory;
  default:
    return Result::StorageError;
  }

  bool valid;
  if (kind == Kind::Animation)
  {
    pixelart::Animation animation;
    valid = animation.load(buffer.data.get(), buffer.size, diagnostics);
  }
  else if (kind == Kind::Playlist)
  {
    pixelart::Playlist local;
    pixelart::Playlist &target = parsed ? parsed->playlist : local;
    valid = target.load(buffer.data.get(), buffer.size, diagnostics);
  }
  else if (kind == Kind::Schedule || kind == Kind::ScheduleV2)
  {
    pixelart::Schedule local;
    pixelart::Schedule &target = parsed ? parsed->schedule : local;
    valid = target.load(buffer.data.get(), buffer.size, diagnostics,
                        kind == Kind::ScheduleV2 ? "pixelart-schedule/2" : "pixelart-schedule/1");
  }
  else
  {
    pixelart::ServerChoice local;
    pixelart::ServerChoice &target = parsed ? parsed->play : local;
    valid = pixelart::load_play_file(buffer.data.get(), buffer.size, target, diagnostics);
  }
  if (valid)
    return Result::Ok;
  return ran_out_of_memory(diagnostics) ? Result::OutOfMemory : Result::Invalid;
}

Result check(Kind kind, const std::string &path, size_t expected_size, std::vector<pixelart::Diagnostic> &diagnostics,
             Parsed *parsed)
{
  size_t stored = 0;
  if (!storage::file_size(path, stored) || (expected_size != SIZE_ANY && stored != expected_size))
    return Result::StorageError;
  if (!memory_fits(stored))
    return Result::OutOfMemory;
  return validate(kind, path, diagnostics, parsed);
}

bool commit(Kind kind, const std::string &path, const std::string &target)
{
  if (!storage::rename(path, target))
    return false;
  file_changed(kind);
  return true;
}

void file_changed(Kind kind)
{
  if (kind == Kind::Animation)
    power::animations_changed();
  if (kind == Kind::Playlist)
    request_choice_and_restart();
  else if (kind == Kind::Schedule || kind == Kind::ScheduleV2 || kind == Kind::Play)
    request_choice();
}

} // namespace install
