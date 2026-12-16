/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "platform/Platform.h"

#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <alsa/asoundlib.h>

class CALSAHControlMonitor : public IPlatformService
{
public:
  CALSAHControlMonitor();
  ~CALSAHControlMonitor();

  bool Add(const std::string& ctlHandleName,
           snd_ctl_elem_iface_t interface,
           unsigned int device,
           const std::string& name);

  void Clear();

  void Start();
  void Stop();

private:
  static int HCTLCallback(snd_hctl_elem_t *elem, unsigned int mask);
  static void FDEventCallback(int id, int fd, short revents, void *data);

  snd_hctl_t* GetHandle(const std::string& ctlHandleName);
  void PutHandle(const std::string& ctlHandleName);

  //! Hades: the bytes of an ELD control now (empty where it has none: no display, or its audio
  //! data away); false where it cannot be read
  static bool ReadEld(snd_hctl_elem_t* elem, std::vector<uint8_t>& bytes);
  //! Hades: "<control name>/<device>" of an element (the ELD of one PCM)
  static std::string EldKey(snd_hctl_elem_t* elem);
  //! Hades: an ELD changed: what it is now is kept, and the return says whether every ELD read by
  //! the last listing of the outputs is as it was read (CActiveAE::EldChange())
  bool EldNow(const std::string& key, bool read, const std::vector<uint8_t>& bytes);

  //! Hades: each ELD control monitored, as the listing of the outputs read it (Add()) and as its
  //! last event left it; m_eldLock (the events come on the thread of the FD event monitor, the
  //! listing on the sink's)
  struct Eld
  {
    std::vector<uint8_t> listed;
    std::vector<uint8_t> now;
    bool readable = false;
  };
  std::map<std::string, Eld> m_elds;
  std::mutex m_eldLock;

  struct CTLHandle
  {
    snd_hctl_t *handle;
    int useCount = 0;

    explicit CTLHandle(snd_hctl_t *handle_) : handle(handle_) {}
    CTLHandle() : handle(NULL) {}
  };

  std::map<std::string, CTLHandle> m_ctlHandles;

  std::vector<int> m_fdMonitorIds;
};
