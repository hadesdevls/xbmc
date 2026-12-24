/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "interfaces/IAnnouncer.h"
#include "threads/Thread.h"

#include <atomic>
#include <memory>
#include <mutex>
#include <vector>

#include <libinput.h>
#include <libudev.h>

class CLibInputKeyboard;
class CLibInputPointer;
class CLibInputSettings;
class CLibInputTouch;

class CLibInputHandler : CThread, public ANNOUNCEMENT::IAnnouncer
{
public:
  CLibInputHandler();
  ~CLibInputHandler() override;

  void Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                const std::string& sender,
                const std::string& message,
                const CVariant& data) override;

  void Start();

  bool SetKeymap(const std::string& layout);

private:
  void Process() override;
  void ProcessPowerEvents();
  void ProcessEvent(libinput_event *ev);
  void DeviceAdded(libinput_device *dev);
  void DeviceRemoved(libinput_device *dev);

  udev* m_udev{nullptr};
  libinput* m_li{nullptr};
  int m_liFd{-1};

  // Only the input thread calls libinput after startup. The announcement
  // thread posts requests without waiting for an input callback to finish.
  int m_powerFd{-1};
  std::mutex m_powerMutex;
  std::vector<bool> m_sleepRequests;
  std::atomic<bool> m_powerPending{false};

  std::unique_ptr<CLibInputKeyboard> m_keyboard;
  std::unique_ptr<CLibInputPointer> m_pointer;
  std::unique_ptr<CLibInputSettings> m_settings;
  std::unique_ptr<CLibInputTouch> m_touch;
  std::vector<libinput_device*> m_devices;
};

