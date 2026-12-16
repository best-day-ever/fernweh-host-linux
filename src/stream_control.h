/**
 * @file src/stream_control.h
 * @brief Bounded delivery of cursor shapes and bitrate confirmations.
 */
#pragma once

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

#include <plank_transport.h>
#include <plank_transport_control.h>

#include "plank_bitrate.h"
#include "thread_safe.h"

namespace stream {
  /** @brief Keep the newest request and its confirmation alive between encoder instances. */
  class bitrate_delivery_t {
  public:
    safe::mail_raw_t::event_t<plank::bitrate::request_t> requests;  ///< Latest target for the encoder.
    safe::mail_raw_t::event_t<plank::bitrate::request_t> applied;  ///< Latest target at which the encoder accepted a frame.

    /**
     * @brief Replace an obsolete request or reply, preserving a retry for the same target.
     * @param kbps Validated encoder target.
     */
    void request(int kbps) {
      if (state_ != state_e::idle && latest_.kbps == kbps) {
        return;
      }
      latest_ = {kbps, latest_.sequence + 1};
      state_ = state_e::waiting;
      requests->raise(latest_);
    }

    /**
     * @brief Apply the confirmed rate once and try at most one reliable reply per control pass.
     * @param peak_percentage Transport headroom configured on the Host.
     * @param set_rate Update the native transport scheduling limits.
     * @param send Submit the encoded acknowledgement without waiting for queue space.
     * @return OK for idle, deferred or sent replies, or a terminal transport error.
     */
    template<class SetRate, class Sender>
    int drain(int peak_percentage, SetRate &&set_rate, Sender &&send) {
      if (state_ == state_e::idle) {
        return PLANK_TRANSPORT_OK;
      }
      if (state_ == state_e::waiting) {
        const auto result = applied->try_pop();
        if (!result || result->sequence != latest_.sequence || result->kbps != latest_.kbps) {
          return PLANK_TRANSPORT_OK;
        }
        const auto rate = plank::bitrate::transport_for(latest_.kbps, peak_percentage);
        const auto status = set_rate(rate.target_kbps, rate.peak_kbps);
        if (status != PLANK_TRANSPORT_OK) {
          return status;
        }
        peak_ = static_cast<std::uint32_t>(rate.peak_kbps);
        state_ = state_e::reply;
      }

      const auto target = static_cast<std::uint32_t>(latest_.kbps);
      const std::array<std::uint32_t, 3> values {target, target, peak_};
      std::array<std::uint8_t, PLANK_TRANSPORT_CONTROL_MAX_PACKET_SIZE> packet {};
      std::size_t size = 0;
      if (plank_transport_control_encode(PLANK_TRANSPORT_CONTROL_VIDEO_BITRATE_APPLIED,
            values.data(), values.size(), packet.data(), packet.size(), &size) != 0) {
        return PLANK_TRANSPORT_ERROR_INVALID_ARGUMENT;
      }
      const auto status = send(packet.data(), size);
      if (status == PLANK_TRANSPORT_TIMEOUT) {
        return PLANK_TRANSPORT_OK;
      }
      state_ = state_e::idle;
      return status;
    }

  private:
    /** @brief Control-thread state while waiting for an encoder result or queue space. */
    enum class state_e { idle, waiting, reply };
    state_e state_ = state_e::idle;  ///< Current stage for the latest request.
    plank::bitrate::request_t latest_ {};  ///< Last selected target and sequence.
    std::uint32_t peak_ {};  ///< Peak confirmed by the transport, retained across retries.
  };

  /**
   * @brief Keep one cursor generation on the control thread until all chunks are accepted.
   */
  class cursor_shape_delivery_t {
  public:
    using frames_t = std::vector<std::vector<std::uint8_t>>;  ///< All chunks of one captured shape.

    /**
     * @brief Send up to eight chunks, yielding immediately on transport pressure.
     * @param queue Complete generations from the cursor monitor.
     * @param send Submit one chunk without waiting for transport capacity.
     * @return OK, TIMEOUT to resume next pass, or a terminal transport error.
     */
    template<class Sender>
    int drain(safe::queue_t<frames_t> &queue, Sender &&send) {
      if (!queue.running()) {
        return PLANK_TRANSPORT_ERROR_INVALID_STATE;
      }
      for (unsigned count = 0; count < 8; ++count) {
        if (pending_.empty()) {
          if (!queue.peek()) {
            break;
          }
          auto frames = queue.pop(std::chrono::milliseconds(0));
          if (!frames || frames->empty()) {
            return PLANK_TRANSPORT_ERROR_INVALID_STATE;
          }
          // Producer overflow can coalesce waiting shapes. Keep the current
          // generation separate so a partially sent image always finishes first.
          pending_ = std::move(*frames);
        }
        const auto result = send(pending_[next_]);
        if (result != PLANK_TRANSPORT_OK) {
          return result;
        }
        if (++next_ == pending_.size()) {
          pending_.clear();
          next_ = 0;
        }
      }
      return PLANK_TRANSPORT_OK;
    }

  private:
    frames_t pending_;  ///< In-flight cursor generation.
    std::size_t next_ = 0;  ///< First chunk awaiting transport acceptance.
  };
}  // namespace stream
