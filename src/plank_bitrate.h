/**
 * @file src/plank_bitrate.h
 * @brief Validation for PLANK active-session bitrate messages.
 */
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <optional>
#include <string_view>

#include "utility.h"

namespace plank::bitrate {
  constexpr int minimum_kbps = 500;
  constexpr int maximum_kbps = 500000;

  /** @brief Identify a bitrate request across encoder restarts and repeated slider positions. */
  struct request_t {
    int kbps;  ///< Exact requested encoder target.
    std::uint64_t sequence;  ///< Session-local order for discarding superseded confirmations.
  };

  /** @brief QUIC scheduling limits, separate from the exact encoder target. */
  struct transport_rate_t {
    int target_kbps;  ///< Base transport rate.
    int peak_kbps;  ///< Transport rate with configured headroom.
  };

  /**
   * @brief Keep valid encoder targets inside the native transport's narrower rate range.
   * @param kbps Validated encoder target.
   * @param peak_percentage Configured peak percentage from 100 to 400.
   * @return Transport target and peak in kilobits per second.
   */
  constexpr transport_rate_t transport_for(int kbps, int peak_percentage) {
    const int target = std::max(kbps, 10000);
    return {target, std::clamp(kbps * peak_percentage / 100, target, 1000000)};
  }

  /**
   * @brief Validate an encoder target supplied during native setup or by the control stream.
   */
  inline std::optional<int> validate_target(const std::int64_t bitrate_kbps) {
    if (bitrate_kbps < minimum_kbps || bitrate_kbps > maximum_kbps) {
      return std::nullopt;
    }
    return static_cast<int>(bitrate_kbps);
  }

  /**
   * @brief Decode and validate a little-endian bitrate control payload.
   */
  inline std::optional<int> decode_request(const std::string_view payload) {
    if (payload.size() != sizeof(std::uint32_t)) {
      return std::nullopt;
    }

    std::uint32_t encoded_bitrate;
    std::memcpy(&encoded_bitrate, payload.data(), sizeof(encoded_bitrate));
    return validate_target(util::endian::little(encoded_bitrate));
  }
}  // namespace plank::bitrate
