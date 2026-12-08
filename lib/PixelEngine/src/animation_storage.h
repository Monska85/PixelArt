// SPDX-License-Identifier: GPL-3.0-or-later

// What an animation document asks the loader to store, counted before anything is stored. The loader's memory
// check and the reservation of its arrays use these counts; the native tests check them against what a load stores.

#pragma once

#include <ArduinoJson.h>

#include <cstddef>

namespace pixelart
{

// The counts follow what the loader keeps, within the format's limits: an entry the loader rejects may be counted,
// so they never fall short of what a load stores.
struct StorageCounts
{
  size_t palette = 0;        // palette entries, each kept by name, and by name again once used
  size_t sprites = 0;        // sprites
  size_t points = 0;         // points of every sprite
  size_t largest_points = 0; // points of the sprite with the most, one array
  size_t parts = 0;          // parts of every composite sprite
  size_t items = 0;          // timeline items at every level
  size_t refs = 0;           // `show` entries of every frame
  size_t recolors = 0;       // `recolor` entries of every frame
};

// Counts what the animation document `root` asks to store.
StorageCounts count_storage(JsonObjectConst root);

} // namespace pixelart
