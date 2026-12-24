/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DiscPipSound.h"

#include <memory>
#include <utility>
#include <vector>

class CDVDOverlayCodec;
class CDVDOverlayContainer;
class CDVDStreamInfo;

/*!
 * \brief Hades: the subtitles of a disc's commentary, which are shown in the place of those of the
 *        film while this is there.
 *
 * They are drawn as any others are (CDVDOverlayContainer::AddPipText()): where the disc has them on
 * the screen, not in the window, and only while the player shows subtitles. They are decoded when
 * they are added, as those of the film.
 */
class CDiscPipText
{
public:
  explicit CDiscPipText(CDVDOverlayContainer& overlays);
  ~CDiscPipText();

  /*!
   * \param packet with the times of the player's clock
   * \param film the video that they go over, which says what their colours are of
   */
  void Add(const KODI::DISCPIP::Packet& packet, const CDVDStreamInfo& film);
  //! What was added is void
  void Flush();
  //! ... but the one on the screen, which stays until another one comes
  void Hold(double now);
  //! Where in the title (from, to) the commentary is: elsewhere the film has its subtitles
  void SetParts(std::vector<std::pair<double, double>> parts);

private:
  CDVDOverlayContainer& m_overlays;
  std::shared_ptr<const CDVDStreamInfo> m_hints; //!< what the decoder was opened with
  std::unique_ptr<CDVDOverlayCodec> m_decoder;
};
