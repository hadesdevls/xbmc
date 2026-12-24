/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */


#include "ActiveAESettings.h"

#include "ActiveAEFollowDisplay.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "cores/AudioEngine/Interfaces/AE.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/lib/SettingsManager.h"
#include "utils/SoundOutputs.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <mutex>

namespace ActiveAE
{

CActiveAESettings* CActiveAESettings::m_instance = nullptr;

CActiveAESettings::CActiveAESettings(CActiveAE &ae) : m_audioEngine(ae)
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  std::unique_lock lock(m_cs);
  m_instance = this;

  settings->GetSettingsManager()->RegisterCallback(
      this, {CSettings::SETTING_AUDIOOUTPUT_CONFIG,
             CSettings::SETTING_AUDIOOUTPUT_SAMPLERATE,
             CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGH,
             CSettings::SETTING_AUDIOOUTPUT_CHANNELS,
             CSettings::SETTING_AUDIOOUTPUT_PROCESSQUALITY,
             CSettings::SETTING_AUDIOOUTPUT_ATEMPOTHRESHOLD,
             CSettings::SETTING_AUDIOOUTPUT_GUISOUNDMODE,
             CSettings::SETTING_AUDIOOUTPUT_STEREOUPMIX,
             CSettings::SETTING_AUDIOOUTPUT_AC3PASSTHROUGH,
             CSettings::SETTING_AUDIOOUTPUT_AC3TRANSCODE,
             CSettings::SETTING_AUDIOOUTPUT_EAC3PASSTHROUGH,
             CSettings::SETTING_AUDIOOUTPUT_DTSPASSTHROUGH,
             CSettings::SETTING_AUDIOOUTPUT_TRUEHDPASSTHROUGH,
             CSettings::SETTING_AUDIOOUTPUT_DTSHDPASSTHROUGH,
             CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE,
             CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE,
             CSettings::SETTING_AUDIOOUTPUT_STREAMSILENCE,
             CSettings::SETTING_AUDIOOUTPUT_STREAMNOISE,
             CSettings::SETTING_AUDIOOUTPUT_MIXSUBLEVEL,
             CSettings::SETTING_AUDIOOUTPUT_MAINTAINORIGINALVOLUME,
             CSettings::SETTING_AUDIOOUTPUT_DTSHDCOREFALLBACK,
             CSettings::SETTING_AUDIOOUTPUT_HADESPCMLIMIT,
             CSettings::SETTING_AUDIOOUTPUT_HADESPCMDIVIDE,
             CSettings::SETTING_AUDIOOUTPUT_HADESBEYONDELD,
             CSettings::SETTING_AUDIOOUTPUT_HADESSURROUNDTODOLBY,
             CSettings::SETTING_AUDIOOUTPUT_HADESLIGHTFORSOUND,
             CSettings::SETTING_AUDIOOUTPUT_HADESPLACESTART,
             CSettings::SETTING_AUDIOOUTPUT_HADESWAKERECEIVER});

  settings->GetSettingsManager()->RegisterSettingOptionsFiller("aequalitylevels", SettingOptionsAudioQualityLevelsFiller);
  settings->GetSettingsManager()->RegisterSettingOptionsFiller("audiodevices", SettingOptionsAudioDevicesFiller);
  settings->GetSettingsManager()->RegisterSettingOptionsFiller("audiodevicespassthrough", SettingOptionsAudioDevicesPassthroughFiller);
  settings->GetSettingsManager()->RegisterSettingOptionsFiller("audiostreamsilence", SettingOptionsAudioStreamsilenceFiller);
}

CActiveAESettings::~CActiveAESettings()
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();

  std::unique_lock lock(m_cs);
  settings->GetSettingsManager()->UnregisterSettingOptionsFiller("aequalitylevels");
  settings->GetSettingsManager()->UnregisterSettingOptionsFiller("audiodevices");
  settings->GetSettingsManager()->UnregisterSettingOptionsFiller("audiodevicespassthrough");
  settings->GetSettingsManager()->UnregisterSettingOptionsFiller("audiostreamsilence");
  settings->GetSettingsManager()->UnregisterCallback(this);
  m_instance = nullptr;
}

namespace
{
// Hades: a change of a device setting that is made without the user, in this thread: by the
// engine (SetAutomaticOutput()), or by the list of the settings, which puts an output in a
// setting whose value is not among them (CSettingString::UpdateDynamicOptions(), from the filler)
struct AutomaticChange
{
  std::string id;
  std::string value;
  bool byEngine{false};
};
thread_local AutomaticChange t_automatic;

const char* AutomaticIdOf(const std::string& id)
{
  if (id == CSettings::SETTING_AUDIOOUTPUT_AUDIODEVICE)
    return CSettings::SETTING_AUDIOOUTPUT_HADESAUTODEVICE;
  if (id == CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE)
    return CSettings::SETTING_AUDIOOUTPUT_HADESAUTOPASSTHROUGHDEVICE;
  return nullptr;
}
} // namespace

void CActiveAESettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  std::unique_lock lock(m_cs);

  // Hades: whose choice a device setting holds (INTERNAL::ChosenByUser()): a change made without
  // the user keeps the value it put there; any other change is the user's (the list of the
  // settings, JSON-RPC, a reset to the default), and the engine no longer chooses for it
  const char* automaticId = setting ? AutomaticIdOf(setting->GetId()) : nullptr;
  if (automaticId)
  {
    const std::string value = std::static_pointer_cast<const CSettingString>(setting)->GetValue();
    const bool automatic = t_automatic.id == setting->GetId() && t_automatic.value == value;
    const bool byEngine = automatic && t_automatic.byEngine;
    if (t_automatic.id == setting->GetId())
      t_automatic = {};

    const std::shared_ptr<CSettings> settings =
        CServiceBroker::GetSettingsComponent()->GetSettings();
    if (automatic)
    {
      if (!byEngine)
        settings->SetString(automaticId, value);
    }
    else if (!settings->GetString(automaticId).empty())
    {
      settings->SetString(automaticId, "");
      CLog::Log(LOGINFO,
                "ActiveAE - the {} output was chosen in the settings: '{}'; it is kept from now on",
                setting->GetId() == CSettings::SETTING_AUDIOOUTPUT_PASSTHROUGHDEVICE
                    ? "passthrough"
                    : "audio",
                value);
    }
    // (the engine loads its settings right after its own change)
    if (byEngine)
      return;
  }

  // Hades: the windowing system decides again which outputs stay on for the sound
  // (KEEP_OUTPUTS::OutputsForSound()), also where the outputs in use stay the same
  if (setting && setting->GetId() == CSettings::SETTING_AUDIOOUTPUT_HADESLIGHTFORSOUND)
    KODI::UTILS::CSoundOutputsInUse::Touch();

  m_instance->m_audioEngine.OnSettingsChange();
}

void CActiveAESettings::SetAutomaticOutput(const std::string& id,
                                           const std::string& automaticId,
                                           const std::string& device)
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  if (!settings)
    return;
  settings->SetString(automaticId, device);
  t_automatic = {id, device, true};
  settings->SetString(id, device);
  t_automatic = {};
  settings->Save();
}

void CActiveAESettings::SettingOptionsAudioDevicesFiller(const SettingConstPtr& setting,
                                                         std::vector<StringSettingOption>& list,
                                                         std::string& current)
{
  SettingOptionsAudioDevicesFillerGeneral(setting, list, current, false);
}

void CActiveAESettings::SettingOptionsAudioDevicesPassthroughFiller(
    const SettingConstPtr& setting, std::vector<StringSettingOption>& list, std::string& current)
{
  SettingOptionsAudioDevicesFillerGeneral(setting, list, current, true);
}

void CActiveAESettings::SettingOptionsAudioQualityLevelsFiller(
    const SettingConstPtr& /*setting*/, std::vector<IntegerSettingOption>& list, int& /*current*/)
{
  std::unique_lock lock(m_instance->m_cs);

  if (m_instance->m_audioEngine.SupportsQualityLevel(AE_QUALITY_LOW))
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13506),
                      AE_QUALITY_LOW);
  if (m_instance->m_audioEngine.SupportsQualityLevel(AE_QUALITY_MID))
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13507),
                      AE_QUALITY_MID);
  if (m_instance->m_audioEngine.SupportsQualityLevel(AE_QUALITY_HIGH))
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13508),
                      AE_QUALITY_HIGH);
  if (m_instance->m_audioEngine.SupportsQualityLevel(AE_QUALITY_REALLYHIGH))
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13509),
                      AE_QUALITY_REALLYHIGH);
  if (m_instance->m_audioEngine.SupportsQualityLevel(AE_QUALITY_GPU))
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(38010),
                      AE_QUALITY_GPU);
}

void CActiveAESettings::SettingOptionsAudioStreamsilenceFiller(
    const SettingConstPtr& /*setting*/, std::vector<IntegerSettingOption>& list, int& /*current*/)
{
  std::unique_lock lock(m_instance->m_cs);

  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(20422),
                    XbmcThreads::EndTime<std::chrono::minutes>::Max().count());
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13551), 0);

  if (m_instance->m_audioEngine.SupportsSilenceTimeout())
  {
    list.emplace_back(
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13554),
                            1),
        1);
    for (int i = 2; i <= 10; i++)
    {
      list.emplace_back(
          StringUtils::Format(
              CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13555), i),
          i);
    }
  }
}

bool CActiveAESettings::IsSettingVisible(const std::string& condition,
                                         const std::string& value,
                                         const SettingConstPtr& setting)
{
  if (setting == NULL || value.empty())
    return false;

  std::unique_lock lock(m_instance->m_cs);
  if (!m_instance)
    return false;

  return m_instance->m_audioEngine.IsSettingVisible(value);
}

void CActiveAESettings::SettingOptionsAudioDevicesFillerGeneral(
    const SettingConstPtr& setting,
    std::vector<StringSettingOption>& list,
    std::string& current,
    bool passthrough)
{
  current = std::static_pointer_cast<const CSettingString>(setting)->GetValue();
  std::string firstDevice;
  t_automatic = {};

  std::unique_lock lock(m_instance->m_cs);

  bool foundValue = false;
  AEDeviceList sinkList;
  m_instance->m_audioEngine.EnumerateOutputDevices(sinkList, passthrough);
  if (sinkList.empty())
    list.emplace_back("Error - no devices found", "error");
  else
  {
    for (AEDeviceList::const_iterator sink = sinkList.begin(); sink != sinkList.end(); ++sink)
    {
      if (sink == sinkList.begin())
        firstDevice = sink->second;

      list.emplace_back(sink->first, sink->second);

      if (StringUtils::EqualsNoCase(current, sink->second))
        foundValue = true;
    }
  }

  if (!foundValue)
  {
    // Hades: in a setting that the user has not chosen, the output of the display that Kodi uses,
    // and that change is not the user's (OnSettingChanged()); else Kodi's first output, as before
    const std::shared_ptr<CSettings> settings =
        CServiceBroker::GetSettingsComponent()->GetSettings();
    const char* automaticId = AutomaticIdOf(setting->GetId());
    if (settings && automaticId &&
        !INTERNAL::ChosenByUser(current, settings->GetString(automaticId)))
    {
      const std::string output = m_instance->m_audioEngine.OutputOfTheDisplay(passthrough);
      current = output.empty() ? firstDevice : output;
      t_automatic = {setting->GetId(), current, false};
    }
    else
      current = firstDevice;
  }
}
}
