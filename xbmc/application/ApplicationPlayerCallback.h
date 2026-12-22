/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/IPlayerCallback.h"
#include "threads/Event.h"

#include <memory>

class CApplicationStackHelper;
class CFileItem;

class CApplicationPlayerCallback : public IPlayerCallback
{
public:
  CApplicationPlayerCallback() = default;

  void OnPlayBackEnded() override;
  void OnPlayBackStarted(const CFileItem& file) override;
  void OnPlayerCloseFile(const CFileItem& file, const CBookmark& bookmark) override;
  void OnPlayBackPaused() override;
  void OnPlayBackResumed() override;
  void OnPlayBackStopped() override;
  void OnPlayBackError() override;
  void OnQueueNextItem() override;
  void OnPlayBackSeek(int64_t iTime, int64_t seekOffset) override;
  void OnPlayBackSeekChapter(int iChapter) override;
  void OnPlayBackSpeedChanged(int iSpeed) override;
  void OnAVChange() override;
  void OnAVStarted(const CFileItem& file) override;
  //! Hades: those of an open that a later one has replaced are left out (IPlayerCallback)
  void OnPlayBackStartedOf(unsigned int openId, const CFileItem& file) override;
  void OnAVStartedOf(unsigned int openId, const CFileItem& file) override;
  void OnPlayBackEndedOf(unsigned int openId) override;
  void OnPlayBackStoppedOf(unsigned int openId) override;
  void OnPlayBackErrorOf(unsigned int openId) override;
  void RequestVideoSettings(const CFileItem& fileItem) override;
  void StoreVideoSettings(const CFileItem& fileItem, const CVideoSettings& vs) override;
  //! Hades: the settings kept for films and episodes, in the video database (FilmMemory.h)
  std::optional<KODI::FILMMEMORY::Restoration> RestoreFilmSettings(
      const KODI::FILMMEMORY::Identity& identity,
      const KODI::FILMMEMORY::Release& release,
      const CVideoSettings& current,
      const std::vector<KODI::FILMMEMORY::Track>& audio,
      const std::vector<KODI::FILMMEMORY::Track>& subtitles) override;
  void StoreFilmSettings(const KODI::FILMMEMORY::Identity& identity,
                         const KODI::FILMMEMORY::Record& record,
                         const CVideoSettings& vs,
                         bool restored) override;
};

namespace KODI::APPLICATION
{
/*!
 \brief Update the bookmark of a part closed by the player for the whole stack, of which all parts
 are timed.
 \param bookmark The player's bookmark, relative to the part
 \param file The part closed
 \param stackHelper The stack being played
 */
void UpdateTimedStackBookmark(CBookmark& bookmark,
                              const CFileItem& file,
                              const std::shared_ptr<CApplicationStackHelper>& stackHelper);
} // namespace KODI::APPLICATION
