/*
 *  Copyright (C) 2012 Denis Yantarev
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DBusUtil.h"
#include "powermanagement/IPowerSyscall.h"

#include <chrono>
#include <string>

class CLogindUPowerSyscall : public CAbstractPowerSyscall
{
public:
  CLogindUPowerSyscall();
  ~CLogindUPowerSyscall() override;
  bool Powerdown() override;
  bool Suspend() override;
  bool Hibernate() override;
  bool Reboot() override;
  bool CanPowerdown() override;
  bool CanSuspend() override;
  bool CanHibernate() override;
  bool CanReboot() override;
  int BatteryLevel() override;
  bool PumpPowerEvents(IPowerEventsCallback *callback) override;
  // we don't require UPower because everything except the battery level works fine without it
  static bool HasLogind();
private:
  CDBusConnection m_connection;
  bool m_canPowerdown;
  bool m_canSuspend;
  bool m_canHibernate;
  bool m_canReboot;
  bool m_hasUPower;
  bool m_lowBattery;
  int m_batteryLevel;
  int m_delayLockSleepFd = -1; // file descriptor for the logind sleep delay lock
  int m_delayLockShutdownFd = -1; // file descriptor for the logind powerdown delay lock
  // Hades: between OnSleep() and OnWake()
  bool m_sleeping = false;
  // Hades: a logind that came back on the bus while Kodi was asleep is asked, with systemd, whether
  // the sleep is over (CheckSleepAfterRestart())
  struct SleepCheck
  {
    bool active = false;
    std::chrono::steady_clock::time_point next; // when the questions are asked (again)
    std::chrono::steady_clock::time_point deadline; // ... asked again when not all answered by then
    dbus_uint32_t preparingSerial = 0;
    dbus_uint32_t stateSerial = 0;
    dbus_uint32_t jobSerial = 0;
    int preparing = -1; // logind's PreparingForSleep: -1 no answer yet, 0, 1, 2 an error
    int state = -1; // sleep.target: -1 no answer yet, 0 still in a sleep, 1 not, 2 an error
    int job = -1; // ... its job: -1 no answer yet, 0 none, 1 one, 2 an error
    bool told = false; // kodi.log told that the sleep is not over
  };
  SleepCheck m_sleepCheck;
  void UpdateBatteryLevel();
  bool HandleMessage(DBusMessage* msg, IPowerEventsCallback* callback);
  void Sleep(IPowerEventsCallback* callback);
  void Wake(IPowerEventsCallback* callback);
  void StartSleepCheck();
  void StopSleepCheck();
  bool TakeSleepCheckAnswer(DBusMessage* msg);
  void CheckSleepAfterRestart(IPowerEventsCallback* callback);
  dbus_uint32_t AskProperty(const char* destination,
                            const char* object,
                            const char* interface,
                            const char* property);
  void InhibitDelayLockSleep();
  void InhibitDelayLockShutdown();
  int InhibitDelayLock(const char *what);
  void ReleaseDelayLockSleep();
  void ReleaseDelayLockShutdown();
  void ReleaseDelayLock(int lockFd, const char *what);
  static bool LogindSetPowerState(const char *state);
  static bool LogindCheckCapability(const char *capability);
};
