/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "VideoSettings.h"
#include "cores/VideoPlayer/FilmMemory.h"

#include <optional>
#include <stdint.h>
#include <vector>

class CFileItem;
class CBookmark;

class IPlayerCallback
{
public:
  virtual ~IPlayerCallback() = default;
  virtual void OnPlayBackEnded() = 0;
  virtual void OnPlayBackStarted(const CFileItem &file) = 0;
  virtual void OnPlayerCloseFile(const CFileItem& file, const CBookmark& bookmark) {}
  virtual void OnPlayBackPaused() {}
  virtual void OnPlayBackResumed() {}
  virtual void OnPlayBackStopped() = 0;
  virtual void OnPlayBackError() = 0;
  virtual void OnQueueNextItem() = 0;
  virtual void OnPlayBackSeek(int64_t iTime, int64_t seekOffset) {}
  virtual void OnPlayBackSeekChapter(int iChapter) {}
  virtual void OnPlayBackSpeedChanged(int iSpeed) {}
  virtual void OnAVChange() {}
  virtual void OnAVStarted(const CFileItem& file) {}
  /*!
   * \brief Hades: OnPlayBackStarted(), OnAVStarted(), OnPlayBackEnded(), OnPlayBackStopped() and
   *        OnPlayBackError() of one open of a file, named by its CPlayerOptions::openId (0: not
   *        known). A notification of an open that a later one has replaced is left out
   *        (CApplicationPlayerCallback): it is about a file that no longer plays.
   */
  virtual void OnPlayBackStartedOf(unsigned int openId, const CFileItem& file)
  {
    OnPlayBackStarted(file);
  }
  virtual void OnAVStartedOf(unsigned int openId, const CFileItem& file) { OnAVStarted(file); }
  virtual void OnPlayBackEndedOf(unsigned int openId) { OnPlayBackEnded(); }
  virtual void OnPlayBackStoppedOf(unsigned int openId) { OnPlayBackStopped(); }
  virtual void OnPlayBackErrorOf(unsigned int openId) { OnPlayBackError(); }
  virtual void RequestVideoSettings(const CFileItem& fileItem) {}
  virtual void StoreVideoSettings(const CFileItem& fileItem, const CVideoSettings& vs) {}
  /*!
   * \brief Hades: the settings kept for a film or an episode (FilmMemory.h), on the player's thread
   *        once its streams are known, after RequestVideoSettings() was done
   * \param current what it starts with otherwise (from RequestVideoSettings())
   * \return what it starts with, or nothing where nothing is kept for it
   */
  virtual std::optional<KODI::FILMMEMORY::Restoration> RestoreFilmSettings(
      const KODI::FILMMEMORY::Identity& identity,
      const KODI::FILMMEMORY::Release& release,
      const CVideoSettings& current,
      const std::vector<KODI::FILMMEMORY::Track>& audio,
      const std::vector<KODI::FILMMEMORY::Track>& subtitles)
  {
    return std::nullopt;
  }
  /*!
   * \brief Hades: ... and kept when it closes (after StoreVideoSettings())
   * \param vs its settings as the player had them (what tells whether the user changed any)
   * \param restored settings were kept for it when it started
   */
  virtual void StoreFilmSettings(const KODI::FILMMEMORY::Identity& identity,
                                 const KODI::FILMMEMORY::Record& record,
                                 const CVideoSettings& vs,
                                 bool restored)
  {
  }
};
