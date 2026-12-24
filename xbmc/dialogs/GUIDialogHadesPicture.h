/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/dialogs/GUIDialogSettingsManualBase.h"

#include <chrono>
#include <string>
#include <vector>

struct IntegerSettingOption;

/*!
 * \brief Hades (3.0): the picture by hand (windowing/gbm/PictureByHand.h) in a window of sliders over the film, in every
 *        skin (DialogSettings.xml): what corrects the display, for SDR or for HDR, its own colours as a meter gives them,
 *        what changes the film, or the shape of the screen (windowing/ScreenShape.h). Each slider acts as it is moved, and
 *        says in its help whether it does and, if not, why.
 *        One button puts all of the window back.
 */
class CGUIDialogHadesPicture : public CGUIDialogSettingsManualBase
{
public:
  enum class What
  {
    DISPLAY_SDR,
    DISPLAY_HDR,
    COLOURS,
    FILM,
    SCREEN,
  };

  CGUIDialogHadesPicture();
  ~CGUIDialogHadesPicture() override = default;

  static void Show(What what);
  //! The same from the video settings of the player: in their place, over the film, once they are closed
  static void ShowNext(What what);
  //! ... that of the display for what it is shown now, SDR or HDR
  static What Display();
  //! The window that a setting opens (videoscreen.hadesfinesdr...); false: none of them
  static bool ShowOf(const std::string& setting);

  //! The values of the settings that offer more than an XML can say: the curves that the user drew, times and light
  static void BlacksFiller(const std::shared_ptr<const CSetting>& setting,
                           std::vector<IntegerSettingOption>& list,
                           int& current);
  static void ShapesFiller(const std::shared_ptr<const CSetting>& setting,
                           std::vector<IntegerSettingOption>& list,
                           int& current);
  static void CurvesFiller(const std::shared_ptr<const CSetting>& setting,
                           std::vector<IntegerSettingOption>& list,
                           int& current);
  static void RisesFiller(const std::shared_ptr<const CSetting>& setting,
                          std::vector<IntegerSettingOption>& list,
                          int& current);
  static void FallsFiller(const std::shared_ptr<const CSetting>& setting,
                          std::vector<IntegerSettingOption>& list,
                          int& current);
  static void PeaksFiller(const std::shared_ptr<const CSetting>& setting,
                          std::vector<IntegerSettingOption>& list,
                          int& current);

protected:
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;
  bool AllowResettingSettings() const override { return false; }
  bool Save() override;
  bool OnBack(int actionID) override;
  void SetupView() override;
  void InitializeSettings() override;
  void FrameMove() override;
  void Render() override;
  bool OnAction(const CAction& action) override;
  void OnDeinitWindow(int nextWindowID) override;
  //! The help of a value, after what became of it in the picture of now
  CVariant HadesHelp(const std::shared_ptr<CSetting>& setting) const override;

private:
  //! ... empty where it is in its centre, or no video plays
  std::string StateText(const CSetting& setting) const;
  void InitializeDisplay(const std::shared_ptr<CSettingGroup>& group, bool popup);
  void InitializeColours(const std::shared_ptr<CSettingGroup>& group);
  void InitializeFilm(const std::shared_ptr<CSettingGroup>& group, bool popup);
  void InitializeScreen(const std::shared_ptr<CSettingGroup>& group, bool popup);
  void ScreenChanged(const std::shared_ptr<const CSetting>& setting);
  void BackToNormal();

  What m_what = What::FILM;
  void Aside(bool aside);

  bool m_putting = false; //!< the window sets its own sliders
  bool m_aside = false; //!< the film is compared: nothing of the window is drawn over it
  std::chrono::steady_clock::time_point m_stateWhen{}; //!< when the state was looked at last, and what is said of it
  mutable std::string m_stateTold;
};
