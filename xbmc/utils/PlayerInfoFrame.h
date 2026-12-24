/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstdint>
#include <memory>

namespace KODI::SETTINGS::PROFILES
{
struct Decision;
}

namespace KODI::UTILS::PLAYERINFO
{
struct ScopedRequest;

//! The exact choice whose settings were read. A preview can restore the very
//! same object. Its sequence distinguishes those two uses of a choice.
struct ProfileRead
{
  std::shared_ptr<const SETTINGS::PROFILES::Decision> decision;
  uint64_t sequence{};
  uint64_t account{};
  uint64_t rules{};
  unsigned int movie{};
};

//! Capture the same decisions that produce the two labels on the Video page.
//! The label numbers are independent of the viewer's language. Zero means
//! no method, curve or confirmed transport for the picture.
struct PictureProcessing
{
  int scaling{};
  int method{};
  int mapping{};
  int curve{}; // 1 + dvbridge_hdr10_curve
  int transport{}; // 1 for TV-led, 2 for low latency
};

//! Private to native readers. No decision, name or handle is a Home property.
struct PresentedProfile
{
  ProfileRead read;
  unsigned int display{};
  uint64_t stamp{};
  std::weak_ptr<const ScopedRequest> reader;
  uint64_t revision{};
  PictureProcessing processing{};
};

//! Render thread only. Never wait for a flip here. Use the existing waits,
//! including the wait after a commit that exhausted the free buffers.
class CProfileFrames
{
public:
  void Load(const ProfileRead& read)
  {
    m_read = read;
    m_prepared = m_pending = m_display = 0;
  }

  bool Tracking() const { return static_cast<bool>(m_read.decision); }

  void Prepare(unsigned int video, unsigned int display)
  {
    m_prepared = video && video == m_read.movie ? display : 0;
  }

  void Commit(bool accepted, bool pending)
  {
    const auto display = accepted ? m_prepared : 0;
    m_prepared = 0;
    m_pending = pending ? display : 0;
    // While another frame with that same decision is queued, the previous
    // flip still proves it. A new Load or a different output starts empty.
    if (!pending || display != m_display)
      m_display = pending ? 0 : display;
  }

  void Flipped()
  {
    if (m_pending)
    {
      m_display = m_pending;
      m_pending = 0;
    }
  }

  PresentedProfile Sample(const ProfileRead& current, unsigned int display, uint64_t now) const
  {
    if (!display || display != m_display || !current.decision || !current.sequence ||
        current.decision != m_read.decision || current.sequence != m_read.sequence ||
        current.movie != m_read.movie || current.rules != m_read.rules ||
        current.account != m_read.account)
      return {};
    return {m_read, display, now, {}, 0};
  }

private:
  ProfileRead m_read;
  unsigned int m_prepared{};
  unsigned int m_pending{};
  unsigned int m_display{};
};
} // namespace KODI::UTILS::PLAYERINFO
