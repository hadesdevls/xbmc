/*
 *  Copyright (C) 2026 Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "utils/ConnectionMeter.h"
#include "utils/PlaybackLedger.h"
#include "utils/SourceOrigin.h"

#include <chrono>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace KODI::UTILS
{

/*!
 * \brief Hades: what the player information says of a video beyond this moment: what arrives from
 *        its source against what it takes (CMeter), and what happened since it began (CLedger)
 *
 * The window system looks twice a second while a video plays, with the page closed too: what
 * happened before the page opened is what it is asked for. That is a handful of numbers that the
 * player keeps in memory; the words are made for the page alone. The application thread only.
 */
class CPlaybackWatch
{
public:
  //! that of the video that plays
  static CPlaybackWatch& Get();

  struct Facts
  {
    unsigned int video = 0; //!< the number of the video that plays; 0: none
    std::string output; //!< what the display is sent, in words
    bool layerMissing = false; //!< the enhancement layer of the picture could not be drawn
    unsigned int seeks = 0; //!< the times that the queue of the renderer was emptied
  };
  void Look(const Facts& facts, std::chrono::steady_clock::time_point now);

  using Properties = std::map<std::string, std::string>;
  //! Every key of the page, empty: they are always set, so that none is left of another video
  static void Declare(Properties& info);
  //! hades.conn.* and hades.ev.*, in the language of the interface
  void Publish(Properties& info) const;

  const CONNECTION::CMeter& Meter() const { return m_meter; }
  const LEDGER::CLedger& Ledger() const { return m_ledger; }
  //! the events, one line each, in English: for a report that anyone reads
  std::vector<std::string> EventsInEnglish() const;
  std::string OriginInEnglish() const;
  //! megabits a second that arrive now, or that the video takes now where that is not known
  std::optional<double> Mbits() const;

private:
  CONNECTION::CMeter m_meter;
  LEDGER::CLedger m_ledger;
  CONNECTION::Origin m_origin = CONNECTION::Origin::UNKNOWN;
  bool m_counted = false;
  unsigned int m_looks = 0;
  unsigned int m_video = 0;
};

} // namespace KODI::UTILS
