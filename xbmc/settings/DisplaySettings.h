/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/ISubSettings.h"
#include "settings/lib/ISettingCallback.h"
#include "threads/CriticalSection.h"
#include "utils/Observer.h"
#include "windowing/Resolution.h"

#include <map>
#include <optional>
#include <set>
#include <utility>
#include <vector>

class TiXmlNode;
struct IntegerSettingOption;
struct StringSettingOption;

class CDisplaySettings : public ISettingCallback, public ISubSettings,
                         public Observable
{
public:
  static CDisplaySettings& GetInstance();

  /*!
   \brief While alive, a display mode change on this thread skips the confirmation prompt.
   The caller vouches that the display can show the mode.
   */
  class CConfirmedChange
  {
  public:
    CConfirmedChange();
    ~CConfirmedChange();
    CConfirmedChange(const CConfirmedChange&) = delete;
    CConfirmedChange& operator=(const CConfirmedChange&) = delete;
  };

  //! \brief Whether a CConfirmedChange is alive on this thread
  static bool IsChangeConfirmed();

  bool Load(const TiXmlNode *settings) override;
  bool Save(TiXmlNode *settings) const override;
  void Clear() override;

  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;
  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override;
  bool OnSettingUpdate(const std::shared_ptr<CSetting>& setting,
                       const char* oldSettingId,
                       const TiXmlNode* oldSettingNode) override;
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

  /*!
   \brief Returns the currently active resolution

   This resolution might differ from the display resolution which is based on
   the user's settings.

   \sa SetCurrentResolution
   \sa GetResolutionInfo
   \sa GetDisplayResolution
   */
  RESOLUTION GetCurrentResolution() const { return m_currentResolution; }
  void SetCurrentResolution(RESOLUTION resolution, bool save = false);
  /*!
   \brief Returns the best-matching resolution of the videoscreen.screenmode setting value

   This resolution might differ from the current resolution which is based on
   the properties of the operating system and the attached displays.

   \sa GetCurrentResolution
   */
  RESOLUTION GetDisplayResolution() const;

  const RESOLUTION_INFO& GetResolutionInfo(size_t index) const;
  const RESOLUTION_INFO& GetResolutionInfo(RESOLUTION resolution) const;
  RESOLUTION_INFO& GetResolutionInfo(size_t index);
  RESOLUTION_INFO& GetResolutionInfo(RESOLUTION resolution);
  //! (Hades: under the lock of the list, as GetResolutionInfo(): it may be replaced meanwhile)
  size_t ResolutionInfoSize() const;
  void AddResolutionInfo(const RESOLUTION_INFO &resolution);
  /*!
   * \brief Hades: the resolutions of the display (from RES_CUSTOM on) replaced in one step,
   *        under the lock of the list, with the calibrations applied (ApplyCalibrations())
   * \param resolutions the resolutions of the display, each as AddResolutionInfo() takes it
   * \param desktop the one of them that RES_DESKTOP is a copy of; none: it stays as it was
   *
   * For a window system that makes its resolutions while Kodi runs (GBM, when the display
   * changed), while other threads may read them: GetResolutionInfo() gives a reference. The list
   * before is kept, not freed, so that such a reference stays valid (of the list before), and no
   * reader sees a list half made (settings/ResolutionListReplace.h); it goes once it can no longer
   * be read: older than the 16 lists after it, and replaced a minute ago or more
   * (utils/RetiredKept.h). They were kept until Kodi ended, a few KB each time.
   */
  void ReplaceCustomResolutions(const std::vector<RESOLUTION_INFO>& resolutions,
                                std::optional<size_t> desktop);

  const RESOLUTION_INFO& GetCurrentResolutionInfo() const { return GetResolutionInfo(m_currentResolution); }
  RESOLUTION_INFO& GetCurrentResolutionInfo() { return GetResolutionInfo(m_currentResolution); }
  RESOLUTION GetResFromString(const std::string& strResolution) const
  {
    return GetResolutionFromString(strResolution);
  }
  std::string GetStringFromRes(const RESOLUTION resolution, float refreshrate = 0.0f) const
  {
    return GetStringFromResolution(resolution, refreshrate);
  }

  void ApplyCalibrations();
  void UpdateCalibrations();
  void ClearCalibrations();
  void ClearCustomResolutions();

  float GetZoomAmount() const { return m_zoomAmount; }
  void SetZoomAmount(float zoomAmount) { m_zoomAmount = zoomAmount; }
  float GetPixelRatio() const { return m_pixelRatio; }
  void SetPixelRatio(float pixelRatio) { m_pixelRatio = pixelRatio; }
  float GetVerticalShift() const { return m_verticalShift; }
  void SetVerticalShift(float verticalShift) { m_verticalShift = verticalShift; }
  bool IsNonLinearStretched() const { return m_nonLinearStretched; }
  void SetNonLinearStretched(bool nonLinearStretch) { m_nonLinearStretched = nonLinearStretch; }
  void SetMonitor(const std::string& monitor);

  static void SettingOptionsModesFiller(const std::shared_ptr<const CSetting>& setting,
                                        std::vector<StringSettingOption>& list,
                                        std::string& current);
  static void SettingOptionsRefreshChangeDelaysFiller(
      const std::shared_ptr<const CSetting>& setting,
      std::vector<IntegerSettingOption>& list,
      int& current);
  static void SettingOptionsRefreshRatesFiller(const std::shared_ptr<const CSetting>& setting,
                                               std::vector<StringSettingOption>& list,
                                               std::string& current);
  static void SettingOptionsResolutionsFiller(const std::shared_ptr<const CSetting>& setting,
                                              std::vector<IntegerSettingOption>& list,
                                              int& current);
  static void SettingOptionsDispModeFiller(const std::shared_ptr<const CSetting>& setting,
                                           std::vector<IntegerSettingOption>& list,
                                           int& current);
  static void SettingOptionsStereoscopicModesFiller(const std::shared_ptr<const CSetting>& setting,
                                                    std::vector<IntegerSettingOption>& list,
                                                    int& current);
  static void SettingOptionsPreferredStereoscopicViewModesFiller(
      const std::shared_ptr<const CSetting>& setting,
      std::vector<IntegerSettingOption>& list,
      int& current);
  static void SettingOptionsMonitorsFiller(const std::shared_ptr<const CSetting>& setting,
                                           std::vector<StringSettingOption>& list,
                                           std::string& current);
  static void SettingOptionsCmsModesFiller(const std::shared_ptr<const CSetting>& setting,
                                           std::vector<IntegerSettingOption>& list,
                                           int& current);
  static void SettingOptionsCmsWhitepointsFiller(const std::shared_ptr<const CSetting>& setting,
                                                 std::vector<IntegerSettingOption>& list,
                                                 int& current);
  static void SettingOptionsCmsPrimariesFiller(const std::shared_ptr<const CSetting>& setting,
                                               std::vector<IntegerSettingOption>& list,
                                               int& current);
  static void SettingOptionsCmsGammaModesFiller(const std::shared_ptr<const CSetting>& setting,
                                                std::vector<IntegerSettingOption>& list,
                                                int& current);

protected:
  CDisplaySettings();
  CDisplaySettings(const CDisplaySettings&) = delete;
  CDisplaySettings& operator=(CDisplaySettings const&) = delete;
  ~CDisplaySettings() override;

  DisplayMode GetCurrentDisplayMode() const;

  static RESOLUTION GetResolutionFromString(const std::string &strResolution);
  static std::string GetStringFromResolution(RESOLUTION resolution, float refreshrate = 0.0f);
  static RESOLUTION GetResolutionForScreen();

  static RESOLUTION FindBestMatchingResolution(const std::map<RESOLUTION, RESOLUTION_INFO> &resolutionInfos, int width, int height, float refreshrate, unsigned int flags);

private:
  // holds the real gui resolution
  RESOLUTION m_currentResolution;

  using ResolutionInfos = std::vector<RESOLUTION_INFO>;
  ResolutionInfos m_resolutions;
  ResolutionInfos m_calibrations;
  //! Hades: the lists that ReplaceCustomResolutions() replaced, kept (see there), and when each
  //! was replaced (ms of a steady clock)
  std::vector<ResolutionInfos> m_retired;
  std::vector<int64_t> m_retiredSince;

  float m_zoomAmount{1.0f}; // current zoom amount
  float m_pixelRatio{1.0f}; // current pixel ratio
  float m_verticalShift{0.0f}; // current vertical shift
  bool m_nonLinearStretched{false}; // current non-linear stretch

  bool m_resolutionChangeAborted{false};
  mutable CCriticalSection m_critical;
};
