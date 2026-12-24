/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: LGPL-2.1-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * @file StereoscopicsManager.cpp
 * @brief This class acts as container for stereoscopic related functions
 */

#include "guilib/IMsgTargetCallback.h"
#include "rendering/RenderSystemTypes.h"
#include "settings/lib/ISettingCallback.h"

#include <atomic>
#include <stdlib.h>

class CAction;
class CDataCacheCore;
class CGUIWindowManager;
class CSettings;

enum STEREOSCOPIC_PLAYBACK_MODE
{
  STEREOSCOPIC_PLAYBACK_MODE_ASK,
  STEREOSCOPIC_PLAYBACK_MODE_PREFERRED,
  STEREOSCOPIC_PLAYBACK_MODE_MONO,

  STEREOSCOPIC_PLAYBACK_MODE_IGNORE = 100,
};

class CStereoscopicsManager : public ISettingCallback,
                              public IMsgTargetCallback
{
public:
  CStereoscopicsManager();

  ~CStereoscopicsManager(void) override;

  void Initialize();

  RenderStereoMode GetStereoMode(void) const;
  std::string DetectStereoModeByString(const std::string& needle) const;
  std::string GetLabelForStereoMode(const RenderStereoMode mode) const;
  //! Hades: the name of the mode in use as it goes to the display (LabelOfOutput()): the notification,
  //! the list of the setting and JSON-RPC name it the same way
  std::string GetLabelOfModeInUse() const;
  //! Hades: side by side in use goes out with each eye whole (LabelOfOutput() names it so)
  bool WholeEyesShown() const { return m_wholeEyesShown; }
  //! Hades: the display shows two pictures side by side (CWinSystem::ShowsTwoPictures(): AR glasses
  //! in 3D), and the setting lets the interface follow it (videoscreen.hadestwopictures); the menus
  //! after a playback are drawn for it (CGraphicContext::SetFullScreenVideo(), issue #47)
  bool TwoPicturesFollowed() const;

  void SetStereoMode(const RenderStereoMode mode);

  static const char* ConvertGuiStereoModeToString(const RenderStereoMode mode);
  /**
   * @brief Converts a stereoscopics related action/command from Builtins and JsonRPC into the according cAction ID.
   * @param command The command/action
   * @param parameter The parameter of the command
   * @return The integer of the according cAction or -1 if not valid
   */
  static CAction ConvertActionCommandToAction(const std::string &command, const std::string &parameter);
  static std::string NormalizeStereoMode(const std::string &mode);

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnStreamChange();
  bool OnMessage(CGUIMessage &message) override;
  /*!
   * @brief Handle 3D specific cActions
   * @param action The action to process
   * @return True if action could be handled, false otherwise.
   */
  bool OnAction(const CAction &action);
  /*!
   * \brief Hades: each eye is given the picture of the other one, until this is asked again or Kodi ends
   *        (ACTION_STEREO_SWAP_EYES), and it is said on the screen; only said, that nothing is, while no
   *        3D is shown (on the GUI thread)
   */
  void SwapEyes();
  /*!
   * \brief Hades: the depth of the whole 3D picture, asked with a slider over the video, which follows it
   *        as it moves (ACTION_STEREO_PICTURE_DEPTH); kept as the setting videoplayer.hades3ddepth when the
   *        slider is closed. Only said, that nothing is shown in 3D, while nothing is (on the GUI thread)
   */
  void AskPictureDepth();
  //! Hades: whether they are swapped now
  bool EyesSwapped() const;

  //! Hades: whether a 3D video that starts is going to be shown in 3D, as far as is known before
  //! OnStreamChange() (STEREO_OUTPUT::StartsIn3D(); any thread)
  bool StartsIn3D() const;

  //! Hades: whether 3D is shown, told to what is made for the video that plays and depends on it (the picture
  //! profiles for 3D, the light of 3D): after the mode was set, and after OnStreamChange(), whatever it did
  void TellShownIn3D() const;

private:
  RenderStereoMode GetNextSupportedStereoMode(const RenderStereoMode currentMode,
                                              int step = 1) const;
  RenderStereoMode GetStereoModeByUserChoice() const;
  RenderStereoMode GetStereoModeOfPlayingVideo(void) const;
  RenderStereoMode GetPreferredPlaybackMode(void) const;
  std::string GetVideoStereoMode() const;
  static RenderStereoMode MovieStereoMode(const std::string& playerMode);

  void SetStereoModeByUser(const RenderStereoMode mode);

  void ApplyStereoMode(const RenderStereoMode mode, bool notify = true);
  //! Hades: the name of a mode applied as it goes to the display (frame packing, side by side with
  //! each eye whole), for the notification
  std::string LabelOfOutput(RenderStereoMode mode) const;
  //! Hades: the automatic mode named for what goes out (STEREO_OUTPUT::NameOfAutomatic()): the words after
  //! "Same as movie", for a video of the layout movie, with the mode in use mode
  std::string LabelOfAutomatic(RenderStereoMode movie, bool inUse, RenderStereoMode mode) const;
  //! Hades: asks how a 3D video that starts is to be shown (on the GUI thread), and shows it so
  void AskStereoMode();
  void OnPlaybackStopped(void);
  //! Hades: side by side set, or left, as such a display comes or goes (on the GUI thread)
  void FollowTwoPictures();

  /**
   * @brief will convert a string representation into a GUI stereo mode
   * @param mode The string to convert
   * @return RenderStereoMode::UNDEFINED if not found, otherwise the according int of the RenderStereoMode enum
   */
  static RenderStereoMode ConvertStringToGuiStereoMode(const std::string& mode);
  static RenderStereoMode ConvertVideoToGuiStereoMode(const std::string& mode);

  // Construction parameters
  std::shared_ptr<CSettings> m_settings;

  // Stereoscopic parameters
  RenderStereoMode m_stereoModeSetByUser;
  RenderStereoMode m_lastStereoModeSetByUser;
  //! Hades: over/under is drawn in place of side by side for frame packing (SetStereoMode()), for as
  //! long as that mode is in use (read by JSON-RPC's threads too)
  std::atomic<bool> m_drawnForFramePacking{false};
  //! Hades: the mode in use is the one that the automatic mode set ("Same as movie"), and nothing
  //! set the setting since (STEREO_OUTPUT::EntryOfModeInUse())
  std::atomic<bool> m_automaticInUse{false};
  //! Hades: side by side with each eye whole is asked for (SetStereoMode()), and goes out so for the
  //! resolution of the video now (CWinSystem::SetStereoWholeEyes())
  bool m_wholeEyesAsked{false};
  std::atomic<bool> m_wholeEyesShown{false};
  //! Hades: AskStereoMode() waits for the answer; the video it asks about is over; and it is to ask
  //! again after the answer, of another layout (on the GUI thread only)
  bool m_asking{false};
  bool m_askedOfOver{false};
  bool m_askAgain{false};
  //! Hades: SetStereoMode() changes the setting of the mode (OnSettingChanged())
  bool m_settingFromHere{false};
  //! Hades: side by side is drawn because the display shows two pictures
  //! (STEREO_OUTPUT::OnTwoPictureDisplay()), for the mode asked then (m_twoPicturesAsked), which is set
  //! again when such a display goes (FollowTwoPictures())
  std::atomic<bool> m_twoPicturesInUse{false};
  std::atomic<RenderStereoMode> m_twoPicturesAsked{RenderStereoMode::OFF};
};
