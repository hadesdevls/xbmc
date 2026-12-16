/*
 *  Copyright (C) 2012-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "PVRChannelGroupSettings.h"

#include "ServiceBroker.h"
#include "pvr/PVRManager.h"
#include "pvr/addons/PVRClients.h"
#include "pvr/settings/PVRSettings.h"
#include "settings/Settings.h"
#include "settings/lib/Setting.h"

#include <algorithm>
#include <mutex>

using namespace PVR;

std::shared_ptr<CPVRChannelGroupSettings> CPVRChannelGroupSettings::Create()
{
  auto groupSettings = std::make_shared<CPVRChannelGroupSettings>();
  groupSettings->m_settings->RegisterCallback(groupSettings);
  return groupSettings;
}

CPVRChannelGroupSettings::CPVRChannelGroupSettings()
  : m_settings(std::make_unique<CPVRSettings>(
        SettingsContainer({CSettings::SETTING_PVRMANAGER_BACKENDCHANNELORDER,
                           CSettings::SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERS,
                           CSettings::SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERSALWAYS,
                           CSettings::SETTING_PVRMANAGER_STARTGROUPCHANNELNUMBERSFROMONE})))
{
  UpdateUseBackendChannelOrder();
  UpdateUseBackendChannelNumbers();
  UpdateStartGroupChannelNumbersFromOne();
}

CPVRChannelGroupSettings::~CPVRChannelGroupSettings()
{
  m_settings->UnregisterCallback(this);
}

void CPVRChannelGroupSettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  void (IChannelGroupSettingsCallback::*changed)() = nullptr;

  const std::string& settingId = setting->GetId();
  if (settingId == CSettings::CSettings::SETTING_PVRMANAGER_BACKENDCHANNELORDER)
  {
    if (UseBackendChannelOrder() != UpdateUseBackendChannelOrder())
      changed = &IChannelGroupSettingsCallback::UseBackendChannelOrderChanged;
  }
  else if (settingId == CSettings::SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERS ||
           settingId == CSettings::SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERSALWAYS)
  {
    if (UseBackendChannelNumbers() != UpdateUseBackendChannelNumbers())
      changed = &IChannelGroupSettingsCallback::UseBackendChannelNumbersChanged;
  }
  else if (settingId == CSettings::SETTING_PVRMANAGER_STARTGROUPCHANNELNUMBERSFROMONE)
  {
    if (StartGroupChannelNumbersFromOne() != UpdateStartGroupChannelNumbersFromOne())
      changed = &IChannelGroupSettingsCallback::StartGroupChannelNumbersFromOneChanged;
  }

  if (!changed)
    return;

  // The channel groups are held until their calls end: a group that goes meanwhile, on another
  // thread, is not destroyed under a call. Releasing them may destroy groups here; this instance
  // is held by the call of m_settings that brought the change. Nothing of it is used after.
  std::vector<std::shared_ptr<IChannelGroupSettingsCallback>> callbacks;
  {
    std::unique_lock lock(m_critSection);
    for (const auto& [_, weakCallback] : m_callbacks)
    {
      if (auto callback = weakCallback.lock())
        callbacks.emplace_back(std::move(callback));
    }
  }

  for (const auto& callback : callbacks)
    ((*callback).*changed)();
}

void CPVRChannelGroupSettings::RegisterCallback(
    const std::shared_ptr<IChannelGroupSettingsCallback>& callback)
{
  if (!callback)
    return;

  std::unique_lock lock(m_critSection);
  if (std::ranges::none_of(m_callbacks, [&callback](const auto& entry)
                           { return entry.first == callback.get(); }))
    m_callbacks.emplace_back(callback.get(), callback);
}

void CPVRChannelGroupSettings::UnregisterCallback(IChannelGroupSettingsCallback* callback)
{
  std::unique_lock lock(m_critSection);
  std::erase_if(m_callbacks, [callback](const auto& entry) { return entry.first == callback; });
}

bool CPVRChannelGroupSettings::UpdateUseBackendChannelOrder()
{
  const bool useBackendChannelOrder =
      m_settings->GetBoolValue(CSettings::SETTING_PVRMANAGER_BACKENDCHANNELORDER);
  m_bUseBackendChannelOrder = useBackendChannelOrder;
  return useBackendChannelOrder;
}

bool CPVRChannelGroupSettings::UpdateUseBackendChannelNumbers()
{
  const size_t enabledClientAmount =
      CServiceBroker::GetPVRManager().Clients()->EnabledClientAmount();
  const bool useBackendChannelNumbers =
      m_settings->GetBoolValue(CSettings::SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERS) &&
      (enabledClientAmount == 1 ||
       (m_settings->GetBoolValue(CSettings::SETTING_PVRMANAGER_USEBACKENDCHANNELNUMBERSALWAYS) &&
        enabledClientAmount > 1));
  m_bUseBackendChannelNumbers = useBackendChannelNumbers;
  return useBackendChannelNumbers;
}

bool CPVRChannelGroupSettings::UpdateStartGroupChannelNumbersFromOne()
{
  const bool startGroupChannelNumbersFromOne =
      m_settings->GetBoolValue(CSettings::SETTING_PVRMANAGER_STARTGROUPCHANNELNUMBERSFROMONE) &&
      !UseBackendChannelNumbers();
  m_bStartGroupChannelNumbersFromOne = startGroupChannelNumbersFromOne;
  return startGroupChannelNumbersFromOne;
}
