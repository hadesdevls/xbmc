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

#ifdef HAVE_DVBRIDGE
#include "settings/HadesProfiles.h"
#endif

#include <cstdint>
#include <optional>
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
  //! What the output of this video is called, as the heading of its list says it
  static std::string DVOutputName();
  /*!
   * \brief Hades: the upscaler of the videos of the kind of the one that plays (1080p and above,
   *        below 1080p, or animation where that has a setting of its own): the setting of Player >
   *        Videos that decides it, a setting for all the videos of that kind; empty when no video
   *        plays or the settings are not there
   */
  static std::string UpscalerChoiceName();
  //! Hades: ... and the name of that kind, as the button of the player information says it
  static std::string UpscalerScopeName();
  //! Hades: asks for it with the list dialog of the skin and sets that setting to the answer
  //! (PlayerControl(HadesUpscaler); the Video page of the player information has a button)
  static void SelectUpscaler();
  //! Hades: the settings that the line of the overview page of the player information names as
  //! changing the picture from the film (hades.pic.ids of the Home window: settings/PictureDefaults.h),
  //! put back to their defaults after a question that names them (PlayerControl(HadesRestorePicture))
  static void RestorePictureDefaults();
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
  //! Hades: the picture profile of the video that plays, chosen by hand and kept for the film
  //! (settings/HadesProfilesKodi.h); only with the picture profiles used and some kept
  void AddPictureProfile(const std::shared_ptr<CSettingGroup>& group);
  void ChoosePictureProfile(int value, KODI::SETTINGS::PROFILES::Scope scope);
#endif

  // specialization of CGUIDialogSettingsBase
  bool AllowResettingSettings() const override { return false; }
  bool Save() override;
  void SetupView() override;
  void OnDeinitWindow(int nextWindowID) override; // (Hades)

  // specialization of CGUIDialogSettingsManualBase
  void InitializeSettings() override;

private:
  int m_videoStream;
  bool m_viewModeChanged = false;
  //! Hades: videoplayer.hades3ddepth or videoplayer.hades3dbrighter, saved as the dialog closes
  bool m_stereoSettingChanged = false;
  int m_dvOutput = 0; //!< Hades: the output chosen for the video (DVBRIDGE::OutputChoice)
  int m_pictureProfile = -1; //!< Hades: the picture profile chosen (-1 automatic, -2 none, or its place)
#ifdef HAVE_DVBRIDGE
  std::vector<KODI::SETTINGS::PROFILES::Chosen> m_pictureProfiles;
  std::optional<int> m_folderProfile;
  uint64_t m_pictureProfileGeneration{0};
#endif
};
