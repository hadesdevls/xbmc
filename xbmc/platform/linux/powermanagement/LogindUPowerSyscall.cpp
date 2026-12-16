/*
 *  Copyright (C) 2012 Denis Yantarev
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "LogindUPowerSyscall.h"

#include "UPowerSyscall.h"
#include "utils/StringUtils.h"
#include "utils/log.h"

#include <string.h>

#include <unistd.h>

// logind DBus interface specification:
// http://www.freedesktop.org/wiki/Software/Logind/logind
//
// Inhibitor Locks documentation:
// http://www.freedesktop.org/wiki/Software/Logind/inhibit/

#define LOGIND_DEST  "org.freedesktop.login1"
#define LOGIND_PATH  "/org/freedesktop/login1"
#define LOGIND_IFACE "org.freedesktop.login1.Manager"
// Hades: systemd's unit that every way of sleeping pulls in (CheckSleepAfterRestart())
#define SYSTEMD_DEST "org.freedesktop.systemd1"
#define SLEEP_TARGET_PATH "/org/freedesktop/systemd1/unit/sleep_2etarget"
#define SYSTEMD_UNIT_IFACE "org.freedesktop.systemd1.Unit"

CLogindUPowerSyscall::CLogindUPowerSyscall()
{
  m_lowBattery = false;

  CLog::Log(LOGINFO, "Selected Logind/UPower as PowerSyscall");

  // Check if we have UPower. If not, we avoid any battery related operations.
  m_hasUPower = CUPowerSyscall::HasUPower();

  if (!m_hasUPower)
    CLog::Log(LOGINFO, "LogindUPowerSyscall - UPower not found, battery information will not be available");

  m_canPowerdown = LogindCheckCapability("CanPowerOff");
  m_canReboot    = LogindCheckCapability("CanReboot");
  m_canHibernate = LogindCheckCapability("CanHibernate");
  m_canSuspend   = LogindCheckCapability("CanSuspend");

  InhibitDelayLockSleep();

  m_batteryLevel = 0;
  if (m_hasUPower)
    UpdateBatteryLevel();

  if (!m_connection.Connect(DBUS_BUS_SYSTEM, true))
  {
    return;
  }

  CDBusError error;
  dbus_connection_set_exit_on_disconnect(m_connection, false);
  // Hades: logind's own signal (the bus checks that it comes from the program that has logind's name:
  // a signal of the same name sent by another program is not taken for one), and the changes of
  // the owner of logind's name. systemd starts logind again when it stops (Restart=always), and a
  // logind that stops during a sleep never says that the system woke: CheckSleepAfterRestart().
  dbus_bus_add_match(m_connection,
                     "type='signal',sender='" LOGIND_DEST "',path='" LOGIND_PATH
                     "',interface='" LOGIND_IFACE "',member='PrepareForSleep'",
                     error);

  if (!error)
    dbus_bus_add_match(m_connection,
                       "type='signal',sender='" DBUS_SERVICE_DBUS "',path='" DBUS_PATH_DBUS
                       "',interface='" DBUS_INTERFACE_DBUS "',member='NameOwnerChanged',arg0='"
                       LOGIND_DEST "'",
                       error);

  if (!error && m_hasUPower)
    dbus_bus_add_match(m_connection, "type='signal',interface='org.freedesktop.UPower',member='DeviceChanged'", error);

  dbus_connection_flush(m_connection);

  if (error)
  {
    error.Log("UPowerSyscall: Failed to attach to signal");
    m_connection.Destroy();
  }
}

CLogindUPowerSyscall::~CLogindUPowerSyscall()
{
  ReleaseDelayLockSleep();
  ReleaseDelayLockShutdown();
}

bool CLogindUPowerSyscall::Powerdown()
{
  return LogindSetPowerState("PowerOff");
}

bool CLogindUPowerSyscall::Reboot()
{
  return LogindSetPowerState("Reboot");
}

bool CLogindUPowerSyscall::Suspend()
{
  return LogindSetPowerState("Suspend");
}

bool CLogindUPowerSyscall::Hibernate()
{
  return LogindSetPowerState("Hibernate");
}

bool CLogindUPowerSyscall::CanPowerdown()
{
  return m_canPowerdown;
}

bool CLogindUPowerSyscall::CanSuspend()
{
  return m_canSuspend;
}

bool CLogindUPowerSyscall::CanHibernate()
{
  return m_canHibernate;
}

bool CLogindUPowerSyscall::CanReboot()
{
  return m_canReboot;
}

bool CLogindUPowerSyscall::HasLogind()
{
  // recommended method by systemd devs. The seats directory
  // doesn't exist unless logind created it and therefore is running.
  // see also https://mail.gnome.org/archives/desktop-devel-list/2013-March/msg00092.html
  if (access("/run/systemd/seats/", F_OK) >= 0)
    return true;

  // on some environments "/run/systemd/seats/" doesn't exist, e.g. on flatpak. Try DBUS instead.
  CDBusMessage message(LOGIND_DEST, LOGIND_PATH, LOGIND_IFACE, "ListSeats");
  DBusMessage *reply = message.SendSystem();
  if (!reply)
    return false;

  DBusMessageIter arrIter;
  if (dbus_message_iter_init(reply, &arrIter) && dbus_message_iter_get_arg_type(&arrIter) == DBUS_TYPE_ARRAY)
  {
    DBusMessageIter structIter;
    dbus_message_iter_recurse(&arrIter, &structIter);
    if (dbus_message_iter_get_arg_type(&structIter) == DBUS_TYPE_STRUCT)
    {
      DBusMessageIter strIter;
      dbus_message_iter_recurse(&structIter, &strIter);
      if (dbus_message_iter_get_arg_type(&strIter) == DBUS_TYPE_STRING)
      {
        char *seat;
        dbus_message_iter_get_basic(&strIter, &seat);
        if (StringUtils::StartsWith(seat, "seat"))
        {
            CLog::Log(LOGDEBUG, "LogindUPowerSyscall::HasLogind - found seat: {}", seat);
            return true;
        }
      }
    }
  }
  return false;
}

bool CLogindUPowerSyscall::LogindSetPowerState(const char *state)
{
  CDBusMessage message(LOGIND_DEST, LOGIND_PATH, LOGIND_IFACE, state);
  // The user_interaction boolean parameters can be used to control
  // whether PolicyKit should interactively ask the user for authentication
  // credentials if it needs to.
  message.AppendArgument(false);
  return message.SendSystem() != NULL;
}

bool CLogindUPowerSyscall::LogindCheckCapability(const char *capability)
{
  char *arg;
  CDBusMessage message(LOGIND_DEST, LOGIND_PATH, LOGIND_IFACE, capability);
  DBusMessage *reply = message.SendSystem();
  if(reply && dbus_message_get_args(reply, NULL, DBUS_TYPE_STRING, &arg, DBUS_TYPE_INVALID))
  {
    // Returns one of "yes", "no" or "challenge". If "challenge" is
    // returned the operation is available, but only after authorization.
    return (strcmp(arg, "yes") == 0);
  }
  return false;
}

int CLogindUPowerSyscall::BatteryLevel()
{
  return m_batteryLevel;
}

void CLogindUPowerSyscall::UpdateBatteryLevel()
{
  char** source  = NULL;
  int    length = 0;
  double batteryLevelSum = 0;
  int    batteryCount = 0;

  CDBusMessage message("org.freedesktop.UPower", "/org/freedesktop/UPower", "org.freedesktop.UPower", "EnumerateDevices");
  DBusMessage *reply = message.SendSystem();

  if (!reply)
    return;

  if (!dbus_message_get_args(reply, NULL, DBUS_TYPE_ARRAY, DBUS_TYPE_OBJECT_PATH, &source, &length, DBUS_TYPE_INVALID))
  {
    CLog::Log(LOGWARNING, "LogindUPowerSyscall: failed to enumerate devices");
    return;
  }

  for (int i = 0; i < length; i++)
  {
    CVariant properties = CDBusUtil::GetAll("org.freedesktop.UPower", source[i], "org.freedesktop.UPower.Device");
    bool isRechargeable = properties["IsRechargeable"].asBoolean();

    if (isRechargeable)
    {
      batteryCount++;
      batteryLevelSum += properties["Percentage"].asDouble();
    }
  }

  dbus_free_string_array(source);

  if (batteryCount > 0)
  {
    m_batteryLevel = (int)(batteryLevelSum / (double)batteryCount);
    m_lowBattery = CDBusUtil::GetVariant("org.freedesktop.UPower", "/org/freedesktop/UPower", "org.freedesktop.UPower", "OnLowBattery").asBoolean();
  }
}

bool CLogindUPowerSyscall::PumpPowerEvents(IPowerEventsCallback *callback)
{
  bool result = false;

  if (m_connection)
  {
    dbus_connection_read_write(m_connection, 0);
    // Hades: every message that came since the last call, not one of them (a change of logind's
    // owner comes as two signals, and the answers to the questions after it as three)
    for (int i = 0; i < 64; ++i)
    {
      DBusMessagePtr msg(dbus_connection_pop_message(m_connection));
      if (!msg)
        break;
      if (HandleMessage(msg.get(), callback))
        result = true;
    }
    CheckSleepAfterRestart(callback);
  }

  return result;
}

bool CLogindUPowerSyscall::HandleMessage(DBusMessage* msg, IPowerEventsCallback* callback)
{
  if (dbus_message_is_signal(msg, LOGIND_IFACE, "PrepareForSleep"))
  {
    dbus_bool_t arg;
    // the boolean argument defines whether we are going to sleep (true) or just woke up (false)
    if (!dbus_message_get_args(msg, NULL, DBUS_TYPE_BOOLEAN, &arg, DBUS_TYPE_INVALID))
      return false;
    CLog::Log(LOGDEBUG, "LogindUPowerSyscall: Received PrepareForSleep with arg {}", (int)arg);
    if (arg)
    {
      if (!m_sleeping)
        Sleep(callback);
      else
        // Hades: a logind that came back on the bus during a sleep starts one of its own: its end
        // comes as this signal, with false
        StopSleepCheck();
    }
    else if (m_sleeping)
      Wake(callback);
    else
    {
      // Hades: the end of a sleep whose start Kodi did not see: nothing to resume, and the delay
      // lock that Kodi holds stays as it is (one is taken only where Kodi holds none)
      CLog::Log(LOGINFO, "LogindUPowerSyscall: the end of a sleep that Kodi did not see start: "
                         "nothing to resume");
      if (m_delayLockSleepFd < 0)
        InhibitDelayLockSleep();
    }
    return true;
  }

  // Hades: logind's name has another owner (from the bus itself, which sends that signal)
  if (dbus_message_is_signal(msg, DBUS_INTERFACE_DBUS, "NameOwnerChanged") &&
      dbus_message_has_sender(msg, DBUS_SERVICE_DBUS))
  {
    const char* name = nullptr;
    const char* oldOwner = nullptr;
    const char* newOwner = nullptr;
    if (!dbus_message_get_args(msg, nullptr, DBUS_TYPE_STRING, &name, DBUS_TYPE_STRING, &oldOwner,
                               DBUS_TYPE_STRING, &newOwner, DBUS_TYPE_INVALID) ||
        strcmp(name, LOGIND_DEST) != 0)
      return false;
    if (!*newOwner)
    {
      // (the lock that Kodi holds stays: the logind that comes next reads it again from its state in
      // /run/systemd/inhibit, as it reads the sessions)
      CLog::Log(LOGINFO, "LogindUPowerSyscall: logind left the bus{}",
                m_sleeping ? " during a sleep" : "");
      StopSleepCheck();
    }
    else if (m_sleeping)
    {
      CLog::Log(LOGINFO,
                "LogindUPowerSyscall: logind is on the bus again ({}) during a sleep, which it "
                "will not say the end of: it and systemd are asked whether the sleep is over",
                newOwner);
      StartSleepCheck();
    }
    else
    {
      CLog::Log(LOGINFO, "LogindUPowerSyscall: logind is on the bus again ({}): its sleep delay "
                         "lock is taken again",
                newOwner);
      InhibitDelayLockSleep();
    }
    return true;
  }

  if (TakeSleepCheckAnswer(msg))
    return true;

  if (dbus_message_is_signal(msg, "org.freedesktop.UPower", "DeviceChanged"))
  {
    bool lowBattery = m_lowBattery;
    UpdateBatteryLevel();
    if (m_lowBattery && !lowBattery)
      callback->OnLowBattery();

    return true;
  }

  if (dbus_message_get_type(msg) == DBUS_MESSAGE_TYPE_SIGNAL)
    CLog::Log(LOGDEBUG, "LogindUPowerSyscall - Received unknown signal {}",
              dbus_message_get_member(msg));
  return false;
}

void CLogindUPowerSyscall::Sleep(IPowerEventsCallback* callback)
{
  m_sleeping = true;
  StopSleepCheck();
  callback->OnSleep();
  ReleaseDelayLockSleep();
}

void CLogindUPowerSyscall::Wake(IPowerEventsCallback* callback)
{
  m_sleeping = false;
  StopSleepCheck();
  callback->OnWake();
  InhibitDelayLockSleep();
}

void CLogindUPowerSyscall::StartSleepCheck()
{
  m_sleepCheck = SleepCheck();
  m_sleepCheck.active = true;
  m_sleepCheck.next = std::chrono::steady_clock::now();
}

void CLogindUPowerSyscall::StopSleepCheck()
{
  m_sleepCheck = SleepCheck();
}

dbus_uint32_t CLogindUPowerSyscall::AskProperty(const char* destination,
                                                const char* object,
                                                const char* interface,
                                                const char* property)
{
  DBusMessagePtr call(
      dbus_message_new_method_call(destination, object, DBUS_INTERFACE_PROPERTIES, "Get"));
  dbus_uint32_t serial = 0;
  if (!call ||
      !dbus_message_append_args(call.get(), DBUS_TYPE_STRING, &interface, DBUS_TYPE_STRING,
                                &property, DBUS_TYPE_INVALID) ||
      !dbus_connection_send(m_connection, call.get(), &serial))
    return 0;
  return serial;
}

bool CLogindUPowerSyscall::TakeSleepCheckAnswer(DBusMessage* msg)
{
  const int type = dbus_message_get_type(msg);
  if (!m_sleepCheck.active ||
      (type != DBUS_MESSAGE_TYPE_METHOD_RETURN && type != DBUS_MESSAGE_TYPE_ERROR))
    return false;
  const dbus_uint32_t serial = dbus_message_get_reply_serial(msg);
  int* answer = nullptr;
  if (serial == 0)
    return false;
  if (serial == m_sleepCheck.preparingSerial)
    answer = &m_sleepCheck.preparing;
  else if (serial == m_sleepCheck.stateSerial)
    answer = &m_sleepCheck.state;
  else if (serial == m_sleepCheck.jobSerial)
    answer = &m_sleepCheck.job;
  else
    return false;

  // (an error, or an answer that is not of the type asked for: 2)
  *answer = 2;
  DBusMessageIter outer;
  if (type != DBUS_MESSAGE_TYPE_METHOD_RETURN || !dbus_message_iter_init(msg, &outer) ||
      dbus_message_iter_get_arg_type(&outer) != DBUS_TYPE_VARIANT)
    return true;
  DBusMessageIter value;
  dbus_message_iter_recurse(&outer, &value);
  const int valueType = dbus_message_iter_get_arg_type(&value);
  if (answer == &m_sleepCheck.preparing && valueType == DBUS_TYPE_BOOLEAN)
  {
    dbus_bool_t preparing;
    dbus_message_iter_get_basic(&value, &preparing);
    *answer = preparing ? 1 : 0;
  }
  else if (answer == &m_sleepCheck.state && valueType == DBUS_TYPE_STRING)
  {
    const char* state = nullptr;
    dbus_message_iter_get_basic(&value, &state);
    *answer = strcmp(state, "inactive") == 0 || strcmp(state, "failed") == 0 ? 1 : 0;
  }
  else if (answer == &m_sleepCheck.job && valueType == DBUS_TYPE_STRUCT)
  {
    DBusMessageIter field;
    dbus_message_iter_recurse(&value, &field);
    if (dbus_message_iter_get_arg_type(&field) == DBUS_TYPE_UINT32)
    {
      dbus_uint32_t id;
      dbus_message_iter_get_basic(&field, &id);
      *answer = id != 0 ? 1 : 0;
    }
  }
  return true;
}

// Hades: a logind that stops during a sleep and is started again by systemd does not know of that
// sleep, and never sends its end (PrepareForSleep with false): Kodi would stay asleep, its delay
// lock not taken again. Nor does the new logind's PreparingForSleep tell it: false as soon as it
// starts, also while systemd still carries out the sleep that the logind before started (the job
// of suspend.target, which outlives it), so that Kodi woke before the system slept, and was never
// told of the wake after it. The sleep is over when the new logind prepares no sleep of its own,
// and systemd's sleep.target, which every way of sleeping pulls in (systemd-suspend.service and
// the others), is neither active nor has a job: the sleep that the logind before started is over,
// or never started. Asked each second, without waiting for the answers (they come as messages to
// PumpPowerEvents()); where systemd does not answer, logind's answer alone decides.
void CLogindUPowerSyscall::CheckSleepAfterRestart(IPowerEventsCallback* callback)
{
  auto& check = m_sleepCheck;
  if (!check.active)
    return;
  const auto now = std::chrono::steady_clock::now();
  if (check.preparingSerial != 0)
  {
    if (check.preparing < 0 || check.state < 0 || check.job < 0)
    {
      if (now < check.deadline)
        return;
    }
    else
    {
      const bool systemdTells = check.state != 2 && check.job != 2;
      if (check.preparing == 0 && (!systemdTells || (check.state == 1 && check.job == 0)))
      {
        CLog::Log(LOGINFO, "LogindUPowerSyscall: the sleep is over ({}): Kodi wakes",
                  systemdTells ? "logind prepares none, and systemd's sleep.target is inactive"
                               : "logind prepares none; systemd does not tell");
        Wake(callback);
        return;
      }
      if (check.preparing != 2 && systemdTells && !check.told)
      {
        CLog::Log(LOGINFO, "LogindUPowerSyscall: the sleep is not over: {}",
                  check.preparing == 1 ? "logind prepares one"
                                       : "systemd still carries it out (sleep.target)");
        check.told = true;
      }
    }
    check.preparingSerial = check.stateSerial = check.jobSerial = 0;
  }
  if (now < check.next)
    return;

  check.preparing = check.state = check.job = -1;
  check.preparingSerial = AskProperty(LOGIND_DEST, LOGIND_PATH, LOGIND_IFACE, "PreparingForSleep");
  check.stateSerial = AskProperty(SYSTEMD_DEST, SLEEP_TARGET_PATH, SYSTEMD_UNIT_IFACE, "ActiveState");
  check.jobSerial = AskProperty(SYSTEMD_DEST, SLEEP_TARGET_PATH, SYSTEMD_UNIT_IFACE, "Job");
  if (check.stateSerial == 0)
    check.state = 2;
  if (check.jobSerial == 0)
    check.job = 2;
  check.next = now + std::chrono::seconds(1);
  check.deadline = now + std::chrono::seconds(5);
  dbus_connection_flush(m_connection);
}

void CLogindUPowerSyscall::InhibitDelayLockSleep()
{
  // Hades: a new lock first, and then the one held before let go: never two (a logind that came
  // back on the bus read the one Kodi held again, and one never let go makes every sleep wait for
  // it to time out), and never a moment without one. Where no new one can be taken, the one held
  // stays.
  const int lockFd = InhibitDelayLock("sleep");
  if (lockFd < 0)
    return;
  ReleaseDelayLock(m_delayLockSleepFd, "sleep");
  m_delayLockSleepFd = lockFd;
}

void CLogindUPowerSyscall::InhibitDelayLockShutdown()
{
  m_delayLockShutdownFd = InhibitDelayLock("shutdown");
}

int CLogindUPowerSyscall::InhibitDelayLock(const char *what)
{
#ifdef DBUS_TYPE_UNIX_FD
  CDBusMessage message("org.freedesktop.login1", "/org/freedesktop/login1", "org.freedesktop.login1.Manager", "Inhibit");
  message.AppendArgument(what); // what to inhibit
  message.AppendArgument("XBMC"); // who
  message.AppendArgument(""); // reason
  message.AppendArgument("delay"); // mode

  DBusMessage *reply = message.SendSystem();

  if (!reply)
  {
    CLog::Log(LOGWARNING, "LogindUPowerSyscall - failed to inhibit {} delay lock", what);
    return -1;
  }

  int delayLockFd;
  if (!dbus_message_get_args(reply, NULL, DBUS_TYPE_UNIX_FD, &delayLockFd, DBUS_TYPE_INVALID))
  {
    CLog::Log(LOGWARNING, "LogindUPowerSyscall - failed to get inhibit file descriptor");
    return -1;
  }

  CLog::Log(LOGDEBUG, "LogindUPowerSyscall - inhibit lock taken, fd {}", delayLockFd);
  return delayLockFd;
#else
  CLog::Log(LOGWARNING, "LogindUPowerSyscall - inhibit lock support not compiled in");
  return -1;
#endif
}

void CLogindUPowerSyscall::ReleaseDelayLockSleep()
{
  ReleaseDelayLock(m_delayLockSleepFd, "sleep");
  m_delayLockSleepFd = -1;
}

void CLogindUPowerSyscall::ReleaseDelayLockShutdown()
{
  ReleaseDelayLock(m_delayLockShutdownFd, "shutdown");
  m_delayLockShutdownFd = -1;
}

void CLogindUPowerSyscall::ReleaseDelayLock(int lockFd, const char *what)
{
  if (lockFd != -1)
  {
    close(lockFd);
    CLog::Log(LOGDEBUG, "LogindUPowerSyscall - delay lock {} released", what);
  }
}
