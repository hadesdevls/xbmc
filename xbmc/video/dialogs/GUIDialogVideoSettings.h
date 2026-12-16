/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Interface/StreamInfo.h"
#include "settings/dialogs/GUIDialogSettingsManualBase.h"

#include <string>
#include <utility>
#include <vector>

struct IntegerSettingOption;

class CGUIDialogVideoSettings : public CGUIDialogSettingsManualBase
{
public:
#ifdef HAVE_DVBRIDGE
  /*!
   * \brief Hades: the outputs that can be chosen for the Dolby Vision video that plays, for that
   *        video only, as the list of the video settings shows them; none when no Dolby Vision
   *        video plays whose video stream can be opened again
   */
  static std::vector<IntegerSettingOption> DVOutputChoices();
  //! Hades: the name of the output chosen for it, where there is more than one to choose from
  static std::string DVOutputChoiceName();
  /*!
   * \brief Hades: chooses that output for it (its video stream opens again)
   * \return false, with a notification, when the output cannot be had now: it goes on as it was
   */
  static bool ApplyDVOutput(int value);
  //! Hades: asks for it with the list dialog of the skin and chooses the answer
  //! (PlayerControl(HadesDVOutput); the Dolby Vision page of the player information has a button)
  static void SelectDVOutput();
#endif

  CGUIDialogVideoSettings();
  ~CGUIDialogVideoSettings() override;

protected:
  // implementations of ISettingCallback
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;

  void AddVideoStreams(const std::shared_ptr<CSettingGroup>& group, const std::string& settingId);
  static void VideoStreamsOptionFiller(const std::shared_ptr<const CSetting>& setting,
                                       std::vector<IntegerSettingOption>& list,
                                       int& current);

  static void VideoOrientationFiller(const std::shared_ptr<const CSetting>& setting,
                                     std::vector<IntegerSettingOption>& list,
                                     int& current);

  static std::string FormatFlags(StreamFlags flags);

#ifdef HAVE_DVBRIDGE
  //! Hades: the output of the Dolby Vision video that plays, for that video only
  void AddDVOutput(const std::shared_ptr<CSettingGroup>& group);
  static void DVOutputFiller(const std::shared_ptr<const CSetting>& setting,
                             std::vector<IntegerSettingOption>& list,
                             int& current);
  void ChooseDVOutput(int value);
#endif

  // specialization of CGUIDialogSettingsBase
  bool AllowResettingSettings() const override { return false; }
  bool Save() override;
  void SetupView() override;

  // specialization of CGUIDialogSettingsManualBase
  void InitializeSettings() override;

private:
  int m_videoStream;
  bool m_viewModeChanged = false;
  int m_dvOutput = 0; //!< Hades: the output chosen for the video (DVBRIDGE::OutputChoice)
};
