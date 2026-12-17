/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/HadesProfiles.h"
#include "settings/PictureDefaults.h"
#include "settings/lib/ISettingCallback.h"

#include <memory>
#include <optional>

class CSetting;

/*!
 * \file
 * \brief Hades: the picture profiles in Kodi (settings/HadesProfiles.h): their settings, the decision of
 *        each video, the values that the window system reads in place of the settings, and their editor
 *        in Settings > System > Dolby Vision.
 */
namespace KODI::SETTINGS::PROFILES
{

//! Use the picture profiles (off by default)
constexpr const char* SETTING_ON = "videoscreen.hadesprofiles";
//! The editor of the profiles (an action)
constexpr const char* SETTING_EDIT = "videoscreen.hadesprofilesedit";
//! The profiles, as their text (hidden; Parse())
constexpr const char* SETTING_TEXT = "videoscreen.hadesprofilestext";

/*!
 * \brief Decides the profile of a video and says it in kodi.log (the video thread, with the first picture
 *        of the video, before its renderer is set up)
 * \param video the number of the video (DVBRIDGE::VideoNumber(), VideoPicture::doviVideo)
 */
void DecideFor(unsigned int video, const Facts& facts);

//! The decision of a video, or nullptr where none was made for it (the last two videos are kept)
std::shared_ptr<const Decision> DecisionOf(unsigned int video);

/*!
 * \brief The value that the profile of a video gives a setting, which the reader takes in place of the
 *        setting's own; nothing where no profile sets it (any thread)
 */
std::optional<int> Override(const char* setting, unsigned int video);

/*!
 * \brief A setting as PictureDefaults.h reads it, with the value that the profile of the video gives it
 *        in place of its own (whether that value is the setting's default counts too)
 */
std::optional<PICTURE::Value> EffectiveValueOf(const CSetting& setting, unsigned int video);

/*!
 * \brief The settings of the profiles: the text is refused where it is not read whole (Kodi keeps the
 *        one before), and the editor opens from its action
 */
class CProfilesSettings : public ISettingCallback
{
public:
  static CProfilesSettings& GetInstance();

  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;

private:
  CProfilesSettings() = default;
};

} // namespace KODI::SETTINGS::PROFILES
