/**
 * @file tests/unit/test_stream_control.cpp
 * @brief Verify cursor and bitrate delivery through bounded producer and transport queues.
 */
#include <gtest/gtest.h>

#include "src/stream_control.h"

using stream::cursor_shape_delivery_t;

namespace {
  /** @brief Exercise a session mailbox with a controllable native transport. */
  class BitrateDelivery: public testing::Test {
  protected:
    /** @brief Retain the control side while the encoder opens and releases its own references. */
    void SetUp() override {
      delivery.requests = mail->event<plank::bitrate::request_t>("video_bitrate");
      delivery.applied = mail->event<plank::bitrate::request_t>("video_bitrate_applied");
    }

    /** @brief Run a single control pass and record the actual wire bytes. */
    int drain() {
      return delivery.drain(150, [&](int target, int peak) {
        rates.emplace_back(target, peak);
        return rate_result;
      }, [&](const std::uint8_t *packet, std::size_t size) {
        attempts.emplace_back(packet, packet + size);
        return send_result;
      });
    }

    safe::mail_t mail = std::make_shared<safe::mail_raw_t>();  ///< Stream mailbox.
    stream::bitrate_delivery_t delivery;  ///< Session control state.
    std::vector<std::pair<int, int>> rates;  ///< Native rate changes.
    std::vector<std::vector<std::uint8_t>> attempts;  ///< Submitted control packets.
    int rate_result = PLANK_TRANSPORT_OK;  ///< Simulated rate update status.
    int send_result = PLANK_TRANSPORT_OK;  ///< Simulated queue status.
  };
}  // namespace

TEST_F(BitrateDelivery, LatestRequestSurvivesEncoderAbsenceAndWaitsForAFrame) {
  delivery.request(50000);
  delivery.request(500);
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  EXPECT_TRUE(rates.empty());
  EXPECT_TRUE(attempts.empty());

  const auto request = mail->event<plank::bitrate::request_t>("video_bitrate")->try_pop();
  ASSERT_TRUE(request);
  EXPECT_EQ(request->kbps, 500);
  mail->event<plank::bitrate::request_t>("video_bitrate_applied")->raise(*request);
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  ASSERT_EQ(rates.size(), 1u);
  EXPECT_EQ(rates.front(), std::make_pair(10000, 10000));
  ASSERT_EQ(attempts.size(), 1u);
  PlankTransportControlPacket decoded {};
  const auto &packet = attempts.front();
  ASSERT_EQ(plank_transport_control_decode(packet.data(), packet.size(), &decoded), 0);
  ASSERT_EQ(decoded.type, PLANK_TRANSPORT_CONTROL_VIDEO_BITRATE_APPLIED);
  ASSERT_EQ(decoded.payload_size, 12u);
  EXPECT_EQ(plank_transport_control_read_u32(decoded.payload), 500u);
  EXPECT_EQ(plank_transport_control_read_u32(decoded.payload + 4), 500u);
  EXPECT_EQ(plank_transport_control_read_u32(decoded.payload + 8), 10000u);
}

TEST_F(BitrateDelivery, RetriesOneReplyPerPassWithoutReapplyingTheRate) {
  delivery.request(50000);
  const auto request = delivery.requests->try_pop();
  ASSERT_TRUE(request);
  delivery.applied->raise(*request);
  send_result = PLANK_TRANSPORT_TIMEOUT;
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  ASSERT_EQ(attempts.size(), 1u);
  delivery.request(50000);
  EXPECT_FALSE(delivery.requests->try_pop());
  send_result = PLANK_TRANSPORT_OK;
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  ASSERT_EQ(attempts.size(), 2u);
  EXPECT_EQ(attempts.front(), attempts.back());
  EXPECT_EQ(rates.size(), 1u);
}

TEST_F(BitrateDelivery, SuppressesSupersededRepliesEvenWhenTheSliderReturnsToTheSameTarget) {
  delivery.request(50000);
  const auto old = delivery.requests->try_pop();
  ASSERT_TRUE(old);
  delivery.applied->raise(*old);
  send_result = PLANK_TRANSPORT_TIMEOUT;
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  delivery.request(80000);
  delivery.request(50000);
  delivery.applied->raise(*old);
  send_result = PLANK_TRANSPORT_OK;
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  EXPECT_EQ(attempts.size(), 1u);
  const auto current = delivery.requests->try_pop();
  ASSERT_TRUE(current);
  delivery.applied->raise(*current);
  EXPECT_EQ(drain(), PLANK_TRANSPORT_OK);
  EXPECT_EQ(attempts.size(), 2u);
}

TEST_F(BitrateDelivery, PropagatesTerminalErrorsAndNeverConfirmsARejectedRate) {
  delivery.request(50000);
  const auto request = delivery.requests->try_pop();
  ASSERT_TRUE(request);
  delivery.applied->raise(*request);
  rate_result = PLANK_TRANSPORT_ERROR_INVALID_ARGUMENT;
  EXPECT_EQ(drain(), PLANK_TRANSPORT_ERROR_INVALID_ARGUMENT);
  EXPECT_TRUE(attempts.empty());
  delivery.request(80000);
  const auto next = delivery.requests->try_pop();
  ASSERT_TRUE(next);
  delivery.applied->raise(*next);
  rate_result = PLANK_TRANSPORT_OK;
  send_result = PLANK_TRANSPORT_ERROR_INVALID_STATE;
  EXPECT_EQ(drain(), PLANK_TRANSPORT_ERROR_INVALID_STATE);
}

TEST(CursorShapeDelivery, RetriesOnlyTheUnsentChunkBeforeTheNextGeneration) {
  safe::queue_t<cursor_shape_delivery_t::frames_t> queue;
  cursor_shape_delivery_t delivery;
  queue.raise(cursor_shape_delivery_t::frames_t {{1}, {2}, {3}});
  queue.raise(cursor_shape_delivery_t::frames_t {{4}});
  std::vector<unsigned> attempts;
  bool full = true;
  const auto send = [&](const auto &frame) {
    attempts.push_back(frame.front());
    return full && frame.front() == 2 ? PLANK_TRANSPORT_TIMEOUT : PLANK_TRANSPORT_OK;
  };
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_TIMEOUT);
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_TIMEOUT);
  EXPECT_EQ(attempts, (std::vector<unsigned> {1, 2, 2}));
  full = false;
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_OK);
  EXPECT_EQ(attempts, (std::vector<unsigned> {1, 2, 2, 2, 3, 4}));
  EXPECT_FALSE(queue.peek());
}

TEST(CursorShapeDelivery, ProducerOverflowPreservesTheInFlightGeneration) {
  safe::queue_t<cursor_shape_delivery_t::frames_t> queue {2};
  cursor_shape_delivery_t delivery;
  queue.raise(cursor_shape_delivery_t::frames_t {{1}, {2}});
  std::vector<unsigned> accepted;
  const auto send = [&](const auto &frame) {
    accepted.push_back(frame.front());
    return PLANK_TRANSPORT_OK;
  };
  EXPECT_EQ(delivery.drain(queue, [&](const auto &frame) {
    return frame.front() == 2 ? PLANK_TRANSPORT_TIMEOUT : send(frame);
  }), PLANK_TRANSPORT_TIMEOUT);
  queue.raise(cursor_shape_delivery_t::frames_t {{3}});
  queue.raise(cursor_shape_delivery_t::frames_t {{4}});
  queue.raise(cursor_shape_delivery_t::frames_t {{5}});
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_OK);
  EXPECT_EQ(accepted, (std::vector<unsigned> {1, 2, 5}));
}

TEST(CursorShapeDelivery, LimitsWorkPerPassEvenForOneLargeShape) {
  safe::queue_t<cursor_shape_delivery_t::frames_t> queue;
  cursor_shape_delivery_t delivery;
  queue.raise(cursor_shape_delivery_t::frames_t {{1}, {2}, {3}, {4}, {5}, {6}, {7}, {8}, {9}});
  unsigned sent = 0;
  const auto send = [&](const auto &frame) {
    EXPECT_EQ(frame.front(), ++sent);
    return PLANK_TRANSPORT_OK;
  };
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_OK);
  EXPECT_EQ(sent, 8u);
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_OK);
  EXPECT_EQ(sent, 9u);
}

TEST(CursorShapeDelivery, ReturnsTerminalErrorsAndStopsSending) {
  safe::queue_t<cursor_shape_delivery_t::frames_t> queue;
  cursor_shape_delivery_t delivery;
  queue.raise(cursor_shape_delivery_t::frames_t {{1}, {2}});
  unsigned attempts = 0;
  const auto send = [&](const auto &) {
    ++attempts;
    return PLANK_TRANSPORT_ERROR_RUNTIME;
  };
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_ERROR_RUNTIME);
  queue.stop();
  EXPECT_EQ(delivery.drain(queue, send), PLANK_TRANSPORT_ERROR_INVALID_STATE);
  EXPECT_EQ(attempts, 1u);
}
