/*
 *  Copyright (C) 2012-2021 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/lib/ISettingCallback.h"
#include "threads/CriticalSection.h"

#include <atomic>
#include <memory>
#include <utility>
#include <vector>

namespace PVR
{

class CPVRSettings;

class IChannelGroupSettingsCallback
{
public:
  virtual ~IChannelGroupSettingsCallback() = default;

  virtual void UseBackendChannelOrderChanged() {}
  virtual void UseBackendChannelNumbersChanged() {}
  virtual void StartGroupChannelNumbersFromOneChanged() {}
};

class CPVRChannelGroupSettings : public ISettingCallback
{
public:
  /*!
   * @brief Create an instance. Instances are made with this, never with make_shared alone: an
   * instance gets the changes of the settings once it is owned by a shared_ptr.
   * @return The instance.
   */
  static std::shared_ptr<CPVRChannelGroupSettings> Create();

  CPVRChannelGroupSettings();
  ~CPVRChannelGroupSettings() override;

  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;

  /*!
   * @brief Register a callback for the changes of the settings.
   * @details The callback is kept as a weak reference. A change reaches it only while it exists,
   * and holds it until the call returns: the callback can be destroyed at any time, on any thread
   * and with any lock held, without waiting for a call in progress.
   * @param callback The callback, owned by a shared_ptr.
   */
  void RegisterCallback(const std::shared_ptr<IChannelGroupSettingsCallback>& callback);
  void UnregisterCallback(IChannelGroupSettingsCallback* callback);

  bool UseBackendChannelOrder() const { return m_bUseBackendChannelOrder; }
  bool UseBackendChannelNumbers() const { return m_bUseBackendChannelNumbers; }
  bool StartGroupChannelNumbersFromOne() const { return m_bStartGroupChannelNumbersFromOne; }

private:
  bool UpdateUseBackendChannelOrder();
  bool UpdateUseBackendChannelNumbers();
  bool UpdateStartGroupChannelNumbersFromOne();

  // set by the thread that changes a setting, read by the channel groups on any thread
  std::atomic<bool> m_bUseBackendChannelOrder = false;
  std::atomic<bool> m_bUseBackendChannelNumbers = false;
  std::atomic<bool> m_bStartGroupChannelNumbersFromOne = false;

  std::unique_ptr<CPVRSettings> m_settings;

  // channel groups register and unregister on the PVR threads while a setting changes on another
  mutable CCriticalSection m_critSection;
  std::vector<
      std::pair<IChannelGroupSettingsCallback*, std::weak_ptr<IChannelGroupSettingsCallback>>>
      m_callbacks;
};

} // namespace PVR
