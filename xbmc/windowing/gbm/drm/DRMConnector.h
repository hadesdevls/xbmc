/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DRMObject.h"

#include <initializer_list>
#include <string>

namespace KODI
{
namespace WINDOWING
{
namespace GBM
{

class CDRMConnector : public CDRMObject
{
public:
  explicit CDRMConnector(int fd, uint32_t connector);
  CDRMConnector(const CDRMConnector&) = delete;
  CDRMConnector& operator=(const CDRMConnector&) = delete;
  ~CDRMConnector() = default;

  std::string GetType();
  std::string GetStatus();
  std::string GetName();

  uint32_t GetEncoderId() const { return m_connector->encoder_id; }
  uint32_t* GetConnectorId() const { return &m_connector->connector_id; }
  int GetModesCount() const { return m_connector->count_modes; }
  drmModeModeInfoPtr GetModeForIndex(int index) const { return &m_connector->modes[index]; }

  bool IsConnected() { return m_connector->connection == DRM_MODE_CONNECTED; }
  //! Waits for a display that is not connected, 7 s at most, reading the connector again once a
  //! second as Refresh() does (Hades: what was read before is kept); whether one is connected
  bool CheckConnector();

  std::vector<uint8_t> GetEDID() const;

  //! Hades: the encoders that can drive this connector (what the driver lists for it)
  std::vector<uint32_t> GetEncoderIds() const
  {
    return {m_connector->encoders, m_connector->encoders + m_connector->count_encoders};
  }
  /*!
   * \brief Hades: the connector as it is now, its display probed (its modes, its EDID, whether
   *        it is connected), and the values of its properties as the kernel has them
   *
   * For an output that Kodi does not show itself on (CDRMUtils::PlanOutputMove()): what this
   * object knew of it may be of when Kodi started. What it read before is kept, not freed: a mode
   * of it, or a field, may still be read by another thread that asked before (it goes only by
   * ForgetBefore()).
   */
  bool Refresh();
  //! Hades: ... the same with the connector read already (drmModeGetConnector()), which this
  //! takes: what was read before is kept, as there (CWinSystemGbm::RefreshModes(), for the output
  //! in use)
  void Adopt(drmModeConnector* connector);
  //! Hades: of what was read before, what can no longer be read goes: older than the 16 reads
  //! after it, and read again a minute ago or more (utils/RetiredKept.h); never a read that one of
  //! inUse is a mode of (the selected mode of CDRMUtils, which may be a mode of a read before). They
  //! were kept until Kodi ended. Called by CDRMUtils, which has the selected mode.
  void ForgetBefore(std::initializer_list<const drmModeModeInfo*> inUse);

private:
  struct DrmModeConnectorDeleter
  {
    void operator()(drmModeConnector* p) { drmModeFreeConnector(p); }
  };

  std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter> m_connector;
  //! Hades: what was read of it before Refresh() (see there), and when each was read again (ms of
  //! a steady clock)
  std::vector<std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter>> m_before;
  std::vector<int64_t> m_beforeSince;
};

} // namespace GBM
} // namespace WINDOWING
} // namespace KODI
