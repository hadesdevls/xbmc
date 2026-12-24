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
//! One of the peak brightnesses of the display, copied to another setting that holds one (an action)
constexpr const char* SETTING_PEAK_COPY = "videoscreen.hadespeakcopy";

/*!
 * \brief A file opens (VideoPlayer, before its streams): the profile chosen for it by hand before, if any,
 *        is chosen for it again (CChosenMemory)
 * \param path what the file is kept by: its path, or what it is for a film that keeps its settings by
 *        what it is (the same as the output chosen for it, DVBRIDGE::FileOpened())
 * \param directory the profile selected when the player opened the file
 * \param folder the exact parent of a file with a stable source, or empty
 */
void FileOpened(const std::string& path,
                const std::shared_ptr<const std::string>& directory,
                const std::string& folder);

/*!
 * \brief Choose for this video or its folder. A video inherits the folder choice when it has
 *        none of its own. If neither applies, the conditions decide as usual. What the window system reads for
 *        each picture takes it from the next one (DVBRIDGE::PictureProfileChanged() for what is read with
 *        the video: native Dolby Vision output and the mappings that Hades makes)
 * \param generation the revision shown in this dialog, advanced after an accepted edit
 * \return false if the dialog no longer belongs to the active film and profile
 */
bool ChooseForFile(const std::optional<Chosen>& chosen,
                   uint64_t& generation,
                   Scope scope = Scope::VIDEO);

//! Both rows use one revision of the same list. A missing folder row means no eligible source.
std::vector<Chosen> ChoicesInUse(int& current, uint64_t& generation, std::optional<int>& folderRow);

/*!
 * \brief Decides the profile of a video and says it in kodi.log (the video thread, with the first picture
 *        of the video, before its renderer is set up)
 * \param video the number of the video (DVBRIDGE::VideoNumber(), VideoPicture::doviVideo)
 */
void DecideFor(unsigned int video, const Facts& facts);

/*!
 * \brief Whether the video that plays is one of two views changed (the video thread: its 3D layout was chosen by hand),
 *        or whether 3D is shown (the GUI thread, as the mode of the interface changes). Where a profile has that for a
 *        condition, or the light of 3D is raised, the video that plays is decided again and its picture taken again
 */
void SetTwoViews(bool twoViews);
void SetShownIn3D(bool shown);

//! Whether a video is shown in 3D: false too where nothing was decided for it (any thread)
bool ShownIn3D(unsigned int video);

//! The decision of a video, or nullptr where none was made for it (the last two videos are kept)
std::shared_ptr<const Decision> DecisionOf(unsigned int video);

/*!
 * \brief The value that the profile of a video gives a setting, which the reader takes in place of the
 *        setting's own; nothing where no profile sets it (any thread)
 * \param video the number of the video, or SETTINGS_SAVED: nothing (the settings as they are saved, for
 *        the video analyser's comparison without the profile); while something is tried (TRIAL), what the video has
 *        without it
 */
constexpr unsigned int SETTINGS_SAVED = std::numeric_limits<unsigned int>::max();
std::optional<int> Override(const char* setting, unsigned int video);

/*!
 * \brief While it lives, Override() answers this thread as if the videos had that profile: what a mapping would be with
 *        it, for who compares them, and nothing of the picture changes
 */
class CAsIf
{
public:
  explicit CAsIf(const Profile& profile);
  ~CAsIf();
  CAsIf(const CAsIf&) = delete;
  CAsIf& operator=(const CAsIf&) = delete;
};

/*!
 * \brief A setting as PictureDefaults.h reads it, with the value that the profile of the video gives it
 *        in place of its own (whether that value is the setting's default counts too)
 */
std::optional<PICTURE::Value> EffectiveValueOf(const CSetting& setting, unsigned int video);

/*!
 * Two profiles compared in the video that plays (settings/HadesProfileCompare.h, dialogs/GUIDialogHadesCompare.h).
 * Nothing of it is saved. The video has its own profile again as soon as the comparison ends, unless one of the two
 * is kept for it: another file or another choice for this one, an edit of the profiles, or End().
 */
namespace COMPARE
{
enum class Route;

enum class Begun
{
  NO, //!< the video, its choice or the profiles changed meanwhile, or there are not two
  SAME, //!< both give this video the same picture as it goes out now
  YES
};

//! A comparison is on (any thread, without a lock: for every key and every frame)
bool Active();
//! The one that is on is the second
bool Second();
//! This one is what the video had before the comparison
bool WasBefore(bool second);

/*!
 * \brief What can be compared: the profiles, and none, the last; empty where the video has no decision yet or the
 *        profiles are off
 * \param now the entry of what the video has now
 * \param generation as ChoicesInUse() gives it, for Begin()
 */
std::vector<Chosen> Choices(size_t& now, uint64_t& generation);

//! Begins with the first of the two on. \param route how the video goes out (DVBRIDGE::PictureProfileRoute())
Begun Begin(const Chosen& a, const Chosen& b, uint64_t generation, Route route);
//! The other one, from the next picture
void Switch();
//! The video as it was before (any thread). \param why for kodi.log
void End(const char* why);
//! The video keeps this one, as chosen for it by hand (ChooseForFile()). \return false: it is as it was
bool Keep(bool second);
} // namespace COMPARE

/*!
 * Values of the picture only tried in the video that plays (settings/HadesProfileTrial.h), with the profiles on or
 * off. Nothing of it is saved until it is kept, and it ends with the file.
 */
namespace TRIAL
{
struct Now
{
  bool can = false; //!< a video was decided, and no comparison is on at the TV
  bool held = false;
  std::vector<Set> values;
};
Now State();
//! What the video has without the trial; nothing: not a setting of a profile
std::optional<int> Own(const std::string& id);
//! From the next picture. \return false: one of them cannot be, and nothing changed
bool Put(const std::vector<Set>& values);
//! The video as it is without the trial (or, with none, without its profile) while it is held. \return it did
bool Hold(bool held);
//! \param why for kodi.log
void End(const char* why);

enum class Kept
{
  YES,
  NO, //!< there is nothing to keep, or no profile that the video has now
  FULL, //!< no room for more
  NAME, //!< a name that a profile cannot have, or that one has already
};
//! In the profile that the video has now
Kept KeepInProfile();
//! In a profile of its own for videos of this format, the last of the list, chosen for this one
Kept KeepAsNew(const std::string& name);
} // namespace TRIAL

//! The profiles for whoever edits them elsewhere than on the TV, with the words of the editor
namespace LIST
{
std::vector<Profile> All();
//! In place of all of them. \return false: refused, and nothing changed
bool Replace(const std::vector<Profile>& profiles);
//! As the text of a file; what the file brings is checked whole before, and those there are kept for the editor's own
//! way back. \return what is wrong with it, or empty
std::string Import(const std::string& bytes);
std::string FileText();

bool Valid(const Set& set);
std::string NameOf(Format format);
std::string NameOf(const PeakRange& peak);
std::string NameOf(const Display& display);
std::string NameOf(const VideoSpec& video); //!< empty: of any size and rate
std::string SettingName(const std::string& id);
std::string ValueName(const Set& set);
//! What the video that plays is, for a condition of a profile
std::optional<Facts> PlayingFacts();
} // namespace LIST

/*!
 * \brief The settings of the profiles: the text is refused where it is not read whole (Kodi keeps the
 *        one before), and the editor opens from its action
 */
class CProfilesSettings : public ISettingCallback
{
public:
  static CProfilesSettings& GetInstance();

  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;

private:
  CProfilesSettings() = default;
};

} // namespace KODI::SETTINGS::PROFILES
