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

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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
 * \brief A file opens (VideoPlayer, before its streams): the profile chosen for it by hand before, if any,
 *        is chosen for it again (CChosenMemory)
 * \param path what the file is kept by: its path, or what it is for a film that keeps its settings by
 *        what it is (the same as the output chosen for it, DVBRIDGE::FileOpened())
 * \param directory the profile selected when the player opened the file
 */
void FileOpened(const std::string& path, const std::shared_ptr<const std::string>& directory);

/*!
 * \brief The profile chosen by hand for the file that plays (none: by the conditions of the profiles)
 */
std::optional<Chosen> ChosenForFile(uint64_t& generation);

/*!
 * \brief Chooses by hand for the file that plays (nothing: by the conditions of the profiles), keeps it
 *        for the file, and decides the video that plays again with it: what the window system reads for
 *        each picture takes it from the next one (DVBRIDGE::PictureProfileChanged() for what native
 *        Dolby Vision output reads when it starts)
 * \param generation the revision shown in this dialog, advanced after an accepted edit
 * \return false if the dialog no longer belongs to the active film and profile
 */
bool ChooseForFile(const std::optional<Chosen>& chosen, uint64_t& generation);

//! The choices in display order and the selected row. Empty when profiles are off.
std::vector<Chosen> ChoicesInUse(int& current, uint64_t& generation);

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
 * \param video the number of the video, or SETTINGS_SAVED: nothing (the settings as they are saved, for
 *        the video analyser's comparison without the profile)
 */
constexpr unsigned int SETTINGS_SAVED = std::numeric_limits<unsigned int>::max();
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
