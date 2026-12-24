/*
 *  Copyright (C) 2014-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ALSAHControlMonitor.h"

#include "ServiceBroker.h"
#include "cores/AudioEngine/Engines/ActiveAE/ActiveAE.h"
#include "utils/log.h"

#include "platform/linux/FDEventMonitor.h"

CALSAHControlMonitor::CALSAHControlMonitor() = default;

CALSAHControlMonitor::~CALSAHControlMonitor()
{
  Clear();
}

bool CALSAHControlMonitor::Add(const std::string& ctlHandleName,
                               snd_ctl_elem_iface_t interface,
                               unsigned int device,
                               const std::string& name)
{
  snd_hctl_t *hctl = GetHandle(ctlHandleName);

  if (!hctl)
  {
    return false;
  }

  snd_ctl_elem_id_t *id;

  snd_ctl_elem_id_alloca(&id);

  snd_ctl_elem_id_set_interface(id, interface);
  snd_ctl_elem_id_set_name     (id, name.c_str());
  snd_ctl_elem_id_set_device   (id, device);

  snd_hctl_elem_t *elem = snd_hctl_find_elem(hctl, id);

  if (!elem)
  {
    PutHandle(ctlHandleName);
    return false;
  }

  snd_hctl_elem_set_callback(elem, HCTLCallback);

  // Hades: an ELD as the listing of the outputs reads it (CAESinkALSA::EnumerateDevice() adds it
  // right before it reads it), for whether a change of it while the display is reset leaves it as
  // it was (EldNow())
  if (name == "ELD")
  {
    snd_hctl_elem_set_callback_private(elem, this);
    Eld eld;
    eld.readable = ReadEld(elem, eld.listed);
    eld.now = eld.listed;
    std::unique_lock lock(m_eldLock);
    m_elds[ctlHandleName + "/" + std::to_string(device)] = std::move(eld);
  }

  return true;
}

void CALSAHControlMonitor::Clear()
{
  Stop();

  {
    std::unique_lock lock(m_eldLock);
    m_elds.clear();
  }

  for (std::map<std::string, CTLHandle>::iterator it = m_ctlHandles.begin();
       it != m_ctlHandles.end(); ++it)
  {
    snd_hctl_close(it->second.handle);
  }
  m_ctlHandles.clear();
}

void CALSAHControlMonitor::Start()
{
  assert(m_fdMonitorIds.empty());

  std::vector<struct pollfd> pollfds;
  std::vector<CFDEventMonitor::MonitoredFD> monitoredFDs;

  for (std::map<std::string, CTLHandle>::iterator it = m_ctlHandles.begin();
       it != m_ctlHandles.end(); ++it)
  {
    pollfds.resize(snd_hctl_poll_descriptors_count(it->second.handle));
    int fdcount = snd_hctl_poll_descriptors(it->second.handle, &pollfds[0], pollfds.size());

    for (int j = 0; j < fdcount; ++j)
    {
      monitoredFDs.emplace_back(pollfds[j].fd, pollfds[j].events, FDEventCallback, it->second.handle);
    }
  }

  const auto eventMonitor = CServiceBroker::GetPlatform().GetService<CFDEventMonitor>();
  eventMonitor->AddFDs(monitoredFDs, m_fdMonitorIds);
}


void CALSAHControlMonitor::Stop()
{
  const auto eventMonitor = CServiceBroker::GetPlatform().GetService<CFDEventMonitor>();
  eventMonitor->RemoveFDs(m_fdMonitorIds);

  m_fdMonitorIds.clear();
}

int CALSAHControlMonitor::HCTLCallback(snd_hctl_elem_t *elem, unsigned int mask)
{
  /* _REMOVE is a special value instead of a bit and must be checked first */
  if (mask == SND_CTL_EVENT_MASK_REMOVE)
  {
    /* Either the device was removed (which is handled in ALSADeviceMonitor instead)
     * or snd_hctl_close() got called. */
    return 0;
  }

  if (mask & SND_CTL_EVENT_MASK_VALUE)
  {
    // Hades: what changed, and where: the audio of the output is closed, the outputs are listed
    // again and it is opened again (a cut in the sound), which is told without debug logging
    snd_hctl_t* hctl = snd_hctl_elem_get_hctl(elem);
    snd_ctl_t* ctl = hctl ? snd_hctl_ctl(hctl) : nullptr;
    const char* card = ctl ? snd_ctl_name(ctl) : nullptr;
    const char* name = snd_hctl_elem_get_name(elem);
    auto* monitor = static_cast<CALSAHControlMonitor*>(snd_hctl_elem_get_callback_private(elem));
    if (monitor && name && std::string(name) == "ELD")
    {
      // Hades: an ELD (what the display says of its audio): its bytes now, and whether every ELD
      // is as the last listing of the outputs read it. The audio engine lists the outputs again
      // for it, except where it changed while the display was reset and is back as it was listed
      // (ActiveAESuspendedChanges.h): a change of display mode clears the ELD and sets it again
      std::vector<uint8_t> bytes;
      const bool read = ReadEld(elem, bytes);
      const bool asListed = monitor->EldNow(EldKey(elem), read, bytes);
      CLog::Log(LOGINFO,
                "CALSAHControlMonitor - the control \"ELD\" (device {}) of {} changed (what the "
                "display says of its audio): {}; {}",
                snd_hctl_elem_get_device(elem), card ? card : "?",
                !read           ? std::string("it cannot be read")
                : bytes.empty() ? std::string("empty (no display, or its audio data away)")
                                : std::to_string(bytes.size()) + " bytes",
                asListed ? "every ELD is as the outputs were listed"
                         : "an ELD is not as the outputs were listed");
      // Hades: (none while Kodi stops: the engine is let go before these monitors are, and a display turned
      // off with the PC says so just then)
      if (IAE* engine = CServiceBroker::GetActiveAE())
        engine->EldChange(asListed, !asListed && read && bytes.empty());
      return 0;
    }
    CLog::Log(LOGINFO,
              "CALSAHControlMonitor - the control \"{}\" (device {}) of {} changed: the outputs "
              "are listed again",
              name ? name : "?", snd_hctl_elem_get_device(elem), card ? card : "?");

    /*
     * Currently we just re-enumerate on any change.
     * Custom callbacks for handling other control monitoring may be implemented when needed.
     */
    if (IAE* engine = CServiceBroker::GetActiveAE())
      engine->DeviceChange();
  }

  return 0;
}

bool CALSAHControlMonitor::ReadEld(snd_hctl_elem_t* elem, std::vector<uint8_t>& bytes)
{
  // (as CAESinkALSA::GetELD() reads it)
  bytes.clear();
  snd_ctl_elem_info_t* info;
  snd_ctl_elem_info_alloca(&info);
  if (snd_hctl_elem_info(elem, info) < 0 || !snd_ctl_elem_info_is_readable(info) ||
      snd_ctl_elem_info_get_type(info) != SND_CTL_ELEM_TYPE_BYTES)
    return false;
  snd_ctl_elem_value_t* value;
  snd_ctl_elem_value_alloca(&value);
  if (snd_hctl_elem_read(elem, value) < 0)
    return false;
  const unsigned int count = snd_ctl_elem_info_get_count(info);
  const auto* data = static_cast<const uint8_t*>(snd_ctl_elem_value_get_bytes(value));
  if (count && data)
    bytes.assign(data, data + count);
  return true;
}

std::string CALSAHControlMonitor::EldKey(snd_hctl_elem_t* elem)
{
  snd_hctl_t* hctl = snd_hctl_elem_get_hctl(elem);
  snd_ctl_t* ctl = hctl ? snd_hctl_ctl(hctl) : nullptr;
  const char* card = ctl ? snd_ctl_name(ctl) : nullptr;
  return std::string(card ? card : "?") + "/" + std::to_string(snd_hctl_elem_get_device(elem));
}

bool CALSAHControlMonitor::EldNow(const std::string& key,
                                  bool read,
                                  const std::vector<uint8_t>& bytes)
{
  std::unique_lock lock(m_eldLock);
  const auto it = m_elds.find(key);
  if (it == m_elds.end())
    return false; // (an ELD that the listing did not read: not as listed)
  it->second.readable = it->second.readable && read;
  it->second.now = bytes;
  for (const auto& [eldKey, eld] : m_elds)
  {
    if (!eld.readable || eld.now != eld.listed)
      return false;
  }
  return true;
}

void CALSAHControlMonitor::FDEventCallback(int id, int fd, short revents, void *data)
{
  /* Run ALSA event handling when the FD has events */
  snd_hctl_t *hctl = (snd_hctl_t *)data;
  snd_hctl_handle_events(hctl);
}

snd_hctl_t* CALSAHControlMonitor::GetHandle(const std::string& ctlHandleName)
{
  if (!m_ctlHandles.count(ctlHandleName))
  {
    snd_hctl_t *hctl;

    if (snd_hctl_open(&hctl, ctlHandleName.c_str(), 0) != 0)
    {
      CLog::Log(LOGWARNING, "CALSAHControlMonitor::GetHandle - snd_hctl_open() failed for \"{}\"",
                ctlHandleName);
      return NULL;
    }
    if (snd_hctl_load(hctl) != 0)
    {
      CLog::Log(LOGERROR, "CALSAHControlMonitor::GetHandle - snd_hctl_load() failed for \"{}\"",
                ctlHandleName);
      snd_hctl_close(hctl);
      return NULL;
    }

    snd_hctl_nonblock(hctl, 1);

    m_ctlHandles[ctlHandleName] = CTLHandle(hctl);
  }

  m_ctlHandles[ctlHandleName].useCount++;
  return m_ctlHandles[ctlHandleName].handle;
}

void CALSAHControlMonitor::PutHandle(const std::string& ctlHandleName)
{
  if (--m_ctlHandles[ctlHandleName].useCount == 0)
  {
    snd_hctl_close(m_ctlHandles[ctlHandleName].handle);
    m_ctlHandles.erase(ctlHandleName);
  }
}
