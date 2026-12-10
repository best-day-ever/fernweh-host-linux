#pragma once

#include <span>
#include <string_view>
#include <utility>

namespace plank::display {
  /** @brief Width and height in millimetres for an active virtual output. */
  std::pair<int, int> virtual_monitor_mm(int width, int height, int diagonal_tenths);

  /** @brief Set connector/diagonal pairs or clear connector names on the current X server. */
  int update_virtual_monitor_sizes(std::span<const std::string_view> arguments, bool clear);
}
