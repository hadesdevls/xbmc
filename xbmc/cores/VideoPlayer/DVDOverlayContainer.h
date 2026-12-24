/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <limits>
#include <memory>
#include <optional>

class CDVDInputStreamNavigator;
class CDVDDemuxSPU;

class CDVDOverlayContainer : public CCriticalSection
{
public:
  virtual ~CDVDOverlayContainer();

  /*!
  * \brief Adds an overlay into the container by processing the existing overlay collection first
  *
  * \details Processes the overlay collection whenever a new overlay is added. Useful to change
  * the overlay's PTS values of previously added overlays if the collection itself is sequential. This
  * is, for example, the case of ASS subtitles in which a single call to ass_render_frame generates all
  * the subtitle images on a single call even if two subtitles exist at the same time frame. Other cases
  * might exist where an overlay shouldn't be added to the collection if completely contained in another
  * overlay.
  *
  * \param pPicture pointer to the overlay to be evaluated and possibly added to the collection
  */
  void ProcessAndAddOverlayIfValid(const std::shared_ptr<CDVDOverlay>& pPicture);

  VecOverlays* GetOverlays(); // get the first overlay in this fifo
  bool ContainsOverlayType(DVDOverlayType type);

  void Clear(); // clear the fifo and delete all overlays

  /*
   * \brief Delete all overlays except disc menus, which are not redrawn until they change.
   */
  void ClearSubtitles();

  /*
   * \brief Flush the overlays.
   */
  void Flush();

  void CleanUp(double pts); // validates all overlays against current pts

  /*!
   * \brief Hades: the time of the title less the player's, of the picture shown now (a Blu-ray),
   *        or std::nullopt where no title tells one. From the player's thread.
   */
  void SetTitleShift(std::optional<double> shift);

  /*!
   * \brief Hades: the time an overlay is compared to, for a picture of the player's time pts: a line
   *        of a subtitle file is on the file's time, the title's (KODI::VIDEOPLAYER::SUBTITLE_FILE_TIME);
   *        the others are on the player's time, pts
   */
  double TimeFor(const CDVDOverlay& overlay, double pts) const;

  /*!
   * \brief Hades: delete the lines of a subtitle file, which is read again from elsewhere
   */
  void ClearFileLines();
  size_t GetSize();
  size_t GetSubtitleSize(); // number of overlays that are not disc menus

  /*!
   * \brief Hades: the latest disc menu composition (the group a disc's navigation posted
   *        last), or nullptr. Shown by itself while there is no picture (a BD-J screen with no
   *        playlist).
   */
  std::shared_ptr<CDVDOverlay> GetLatestDiscMenu();

  void UpdateOverlayInfo(const std::shared_ptr<CDVDInputStreamNavigator>& pStream,
                         CDVDDemuxSPU* pSpu,
                         int iAction);

private:
  VecOverlays::iterator Remove(VecOverlays::iterator itOverlay); // removes a specific overlay

  VecOverlays m_overlays;
  //! Hades: SetTitleShift(), NaN for none
  std::atomic<double> m_titleShift{std::numeric_limits<double>::quiet_NaN()};
};
