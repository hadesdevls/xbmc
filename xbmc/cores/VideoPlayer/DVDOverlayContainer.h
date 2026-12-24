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
#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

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

  /*!
   * \brief Hades: the pictures of the picture-in-picture commentary of a disc (CDiscPip). They are
   *        kept apart from the subtitles: they neither end one nor count as one, and a flush of the
   *        subtitles leaves them. Empty but while a disc shows its window.
   */
  void AddPip(const std::shared_ptr<CDVDOverlay>& picture);
  const VecOverlays& GetPip() const { return m_pip; }
  void CleanUpPip(double pts); //!< those over at pts
  void ClearPip();
  //! The one at pts stays until the next one that is added, and the others go
  void HoldPip(double pts);

  /*!
   * \brief Hades: ... and its subtitles (CDiscPipText). While they are on, a picture shows them and
   *        not those that this has, which go on as they were; the menus of the disc are always shown
   */
  void ShowPipText(bool on);
  //! Where in the title (from, to) those are; until this is told, everywhere
  void SetPipTextParts(std::vector<std::pair<double, double>> parts);
  void AddPipText(const std::shared_ptr<CDVDOverlay>& overlay);
  void FlushPipText();
  //! Those at pts stay until the next ones that are added, and the others go
  void HoldPipText(double pts);
  //! nullptr while they are not on
  const VecOverlays* GetPipText() const { return m_pipText ? m_pipText->GetOverlays() : nullptr; }
  //! ... and, at a time of the player's clock, where there is none
  const VecOverlays* GetPipTextAt(double pts) const;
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
   * \brief Hades: the number of the changes of the overlays held, one more for each overlay added,
   *        taken out or replaced (OverlaySelection.h: a picture held for the screen while the
   *        clock stands picks again)
   */
  uint64_t Changes() const { return m_changes; }

  /*!
   * \brief Hades: the number of the changes that took overlays out or replaced them for another
   *        reason than their time (another track, a flush, a button of a disc's menu): a picture
   *        held for the screen shows no more of them (OverlaySelection.h, PickAgain())
   */
  uint64_t Generation() const { return m_generation; }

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
  double TimeFor(const CDVDOverlay& overlay,
                 double pts,
                 std::optional<double>* usedTitleShift = nullptr) const;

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

  //! Hades: overlays taken out or replaced for another reason than their time (Generation())
  void NewGeneration()
  {
    ++m_generation;
    ++m_changes;
  }

  VecOverlays m_overlays;
  VecOverlays m_pip; //!< Hades: AddPip()
  std::unique_ptr<CDVDOverlayContainer> m_pipText; //!< Hades: ShowPipText()
  std::optional<std::vector<std::pair<double, double>>> m_pipTextParts;
  //! Hades: SetTitleShift(), NaN for none
  std::atomic<double> m_titleShift{std::numeric_limits<double>::quiet_NaN()};
  //! Hades: Changes() and Generation(), changed under the lock of the container
  std::atomic<uint64_t> m_changes{0};
  std::atomic<uint64_t> m_generation{0};
};
