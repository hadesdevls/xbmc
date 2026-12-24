/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>
#include <vector>

/*!
 * \brief Hades: the sound of a disc's commentary as the player of the film's sound has it
 *        (CVideoPlayerAudio), and whether that of the film is decoded for it.
 *
 * That player plays one film after another. A commentary that was on when a film ended is still
 * here, going away, when the next film opens: that one passes through if it can, from its first
 * packet, and at its own level.
 *
 * What the decoder of the film was opened for goes with it (Begin()), as the commentary may be
 * turned on or off between that and its first packet.
 *
 * \tparam Sound CDiscPipSound
 */
template<typename Sound>
class CDiscPipFilm
{
public:
  //! The commentary to add from now on (the player's thread)
  void Set(std::shared_ptr<Sound> sound)
  {
    std::unique_lock lock(m_section);
    m_sound = std::move(sound);
    m_any = true;
  }

  //! Whether a decoder that is opened now for the film is one that decodes, for the commentary to
  //! be heard with it (the player's thread)
  bool Decodes()
  {
    if (!m_any)
      return false;
    std::unique_lock lock(m_section);
    return m_sound && !m_sound->Leaving() && m_sound->DecodesFilm();
  }

  // ---- of the thread of the film's sound

  //! A stream of the film begins. \param decoded what Decodes() was when its decoder was opened
  void Begin(bool decoded)
  {
    std::unique_lock lock(m_section);
    if (m_sound && m_sound->Leaving())
      m_sound.reset();
    m_decoded = decoded;
    // (with none left, Mix() says that the decoder is to be another one)
    m_any = m_sound || decoded;
  }

  //! Whether Mix() is to be called at all
  bool Any() const { return m_any; }
  //! Whether the film's sound is decoded for the commentary
  bool Decoded() const { return m_decoded; }

  /*!
   * \brief Adds the commentary to a frame of the film, and lets go of one that is over. What the
   *        frame points at then stays until the next one: it is played after this, when the
   *        commentary may be gone
   * \return true: Decoded() is another one now, and the decoder of the film is to be looked at
   */
  template<typename Frame>
  bool Mix(Frame& frame)
  {
    std::shared_ptr<Sound> sound;
    {
      std::unique_lock lock(m_section);
      sound = m_sound;
    }
    const bool over{!sound || !sound->Mix(frame, m_planes)};
    if (over)
    {
      std::unique_lock lock(m_section);
      if (m_sound == sound)
      {
        m_sound.reset();
        m_any = false;
      }
    }
    const bool decoded{!over && sound->DecodesFilm()};
    return std::exchange(m_decoded, decoded) != decoded;
  }

private:
  CCriticalSection m_section;
  std::shared_ptr<Sound> m_sound;
  std::atomic<bool> m_any{false};
  bool m_decoded{false};
  std::vector<std::vector<uint8_t>> m_planes; //!< the film's samples with the commentary in them
};
