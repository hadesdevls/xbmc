/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"

#include <atomic>
#include <cstdint>

// One offer from the renderer, for the video whose picture it configured.
// UI and keymap calls can only request that offer once. The renderer checks
// the picture, the connection and the output policy again before starting.
class CDVSdrSelection
{
public:
  using Action = DVBRIDGE::SdrAction;

  // Renderer only. A saved bit alone does not show that this connection
  // has ever displayed the menu signal.
  void Seen(int signal, unsigned int connection)
  {
    m_signal = signal;
    m_connection = connection;
  }
  void Forget()
  {
    m_signal = 0;
    m_review = 0;
    m_video = 0;
    m_offer = 0;
  }
  bool SeenHere(int signal, unsigned int connection) const
  {
    return signal && signal == m_signal && connection == m_connection;
  }
  bool Seen() const { return m_signal != 0; }

  bool Carrying() const { return m_video != 0; }
  void Carry(unsigned int video) { m_video = video; }
  bool Carries(unsigned int video) const { return m_video && video == m_video; }

  // The first picture may arrive while the current mode is settling.
  // Reconsider that picture once on the normal display check.
  void Review(unsigned int video) { m_review = video; }
  unsigned int ReviewDue() const { return m_review; }

  void Offer(unsigned int video, Action action)
  {
    m_offer = video && action != Action::NONE ? Value(video, action) : 0;
  }
  Action Offered(unsigned int video) const
  {
    const uint64_t value = m_offer.load();
    return video && (value >> 8) == video && !(value & REQUEST) ? Decode(value) : Action::NONE;
  }
  bool Request(unsigned int video, Action action)
  {
    if (!video || action == Action::NONE)
      return false;
    uint64_t offer = Value(video, action);
    return m_offer.compare_exchange_strong(offer, offer | REQUEST);
  }
  Action Take(unsigned int video)
  {
    m_review = 0;
    const uint64_t value = m_offer.exchange(0);
    return video && (value >> 8) == video && (value & REQUEST) ? Decode(value) : Action::NONE;
  }

private:
  static constexpr uint64_t REQUEST = 0x80;
  static uint64_t Value(unsigned int video, Action action)
  {
    return (static_cast<uint64_t>(video) << 8) | static_cast<uint64_t>(action);
  }
  static Action Decode(uint64_t value) { return static_cast<Action>(value & (REQUEST - 1)); }

  unsigned int m_review{0};
  unsigned int m_connection{0};
  int m_signal{0};
  unsigned int m_video{0};
  std::atomic<uint64_t> m_offer{0};
};
