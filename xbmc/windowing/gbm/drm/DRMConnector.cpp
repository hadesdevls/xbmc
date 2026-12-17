/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMConnector.h"

#include "utils/RetiredKept.h"
#include "utils/XTimeUtils.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <functional>
#include <map>

using namespace KODI::WINDOWING::GBM;

using namespace std::chrono_literals;

namespace
{

std::map<int, std::string> connectorTypeNames = {
    {DRM_MODE_CONNECTOR_Unknown, "unknown"},
    {DRM_MODE_CONNECTOR_VGA, "VGA"},
    {DRM_MODE_CONNECTOR_DVII, "DVI-I"},
    {DRM_MODE_CONNECTOR_DVID, "DVI-D"},
    {DRM_MODE_CONNECTOR_DVIA, "DVI-A"},
    {DRM_MODE_CONNECTOR_Composite, "composite"},
    {DRM_MODE_CONNECTOR_SVIDEO, "s-video"},
    {DRM_MODE_CONNECTOR_LVDS, "LVDS"},
    {DRM_MODE_CONNECTOR_Component, "component"},
    {DRM_MODE_CONNECTOR_9PinDIN, "9-pin DIN"},
    {DRM_MODE_CONNECTOR_DisplayPort, "DP"},
    {DRM_MODE_CONNECTOR_HDMIA, "HDMI-A"},
    {DRM_MODE_CONNECTOR_HDMIB, "HDMI-B"},
    {DRM_MODE_CONNECTOR_TV, "TV"},
    {DRM_MODE_CONNECTOR_eDP, "eDP"},
    {DRM_MODE_CONNECTOR_VIRTUAL, "Virtual"},
    {DRM_MODE_CONNECTOR_DSI, "DSI"},
    {DRM_MODE_CONNECTOR_DPI, "DPI"},
};

std::map<drmModeConnection, std::string> connectorStatusNames = {
    {DRM_MODE_CONNECTED, "connected"},
    {DRM_MODE_DISCONNECTED, "disconnected"},
    {DRM_MODE_UNKNOWNCONNECTION, "unknown"},
};

// Hades: ms of a steady clock (RetiredKept.h)
int64_t NowMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

} // namespace

CDRMConnector::CDRMConnector(int fd, uint32_t connector)
  : CDRMObject(fd), m_connector(drmModeGetConnector(m_fd, connector))
{
  if (!m_connector)
    throw std::runtime_error("drmModeGetConnector failed: " + std::string{strerror(errno)});

  if (!GetProperties(m_connector->connector_id, DRM_MODE_OBJECT_CONNECTOR))
    throw std::runtime_error("failed to get properties for connector: " +
                             std::to_string(m_connector->connector_id));
}

bool CDRMConnector::CheckConnector()
{
  unsigned retryCnt = 7;
  while (!IsConnected() && retryCnt > 0)
  {
    CLog::LogF(LOGDEBUG, "connector is disconnected");
    retryCnt--;
    KODI::TIME::Sleep(1s);

    // Hades: read again as Refresh() reads it: what was read before is kept (Adopt()), since what
    // points into it may still read it (the selected mode of CDRMUtils is one of its modes), and a
    // read that fails leaves the connector as it was. It used to be freed here, and m_connector left
    // empty by a read that failed (the next IsConnected() read through no pointer).
    Refresh();
  }

  return IsConnected();
}

bool CDRMConnector::Refresh()
{
  std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter> now(
      drmModeGetConnector(m_fd, m_connector->connector_id));
  if (!now)
    return false;

  Adopt(now.release());
  return true;
}

void CDRMConnector::Adopt(drmModeConnector* connector)
{
  std::unique_ptr<drmModeConnector, DrmModeConnectorDeleter> now(connector);
  if (!now)
    return;

  // (the one read before is kept: m_connector is never empty for another thread that reads it)
  m_connector.swap(now);
  m_before.emplace_back(std::move(now));
  m_beforeSince.push_back(NowMs());
  RefreshPropertyValues();
}

void CDRMConnector::ForgetBefore(std::initializer_list<const drmModeModeInfo*> inUse)
{
  const auto held = [&](std::size_t i)
  {
    const drmModeConnector* read = m_before[i].get();
    const drmModeModeInfo* first = read->modes;
    const drmModeModeInfo* end = first ? first + read->count_modes : first;
    return std::ranges::any_of(inUse, [&](const drmModeModeInfo* mode)
                               { return mode && std::less_equal<>()(first, mode) &&
                                        std::less<>()(mode, end); });
  };
  RETIRED_KEPT::LetGo(m_before, m_beforeSince,
                      RETIRED_KEPT::ThatGo(m_beforeSince, NowMs(), held));
}

std::string CDRMConnector::GetType()
{
  auto typeName = connectorTypeNames.find(m_connector->connector_type);
  if (typeName == connectorTypeNames.end())
    return connectorTypeNames[DRM_MODE_CONNECTOR_Unknown];

  return typeName->second;
}

std::string CDRMConnector::GetStatus()
{
  auto statusName = connectorStatusNames.find(m_connector->connection);
  if (statusName == connectorStatusNames.end())
    return connectorStatusNames[DRM_MODE_UNKNOWNCONNECTION];

  return statusName->second;
}

std::string CDRMConnector::GetName()
{
  return GetType() + "-" + std::to_string(m_connector->connector_type_id);
}

std::vector<uint8_t> CDRMConnector::GetEDID() const
{
  // Hades: the EDID property as the connector has it now, not the value read with the connector:
  // a driver puts a new blob there at each probe of a connector (drm_edid_connector_update()
  // replaces the blob), and DRM gives the id of a blob let go to the next blob it makes
  // (idr_alloc(), the lowest free id), so an id kept from before can name the EDID of another
  // display (with three displays on an NVIDIA card, each connector was told the display of
  // another). The id is read again after its blob, and the blob is taken only when the id held.
  // Where the property cannot be read now, the value read with the connector, as before.
  for (int attempt = 0; attempt < 3; ++attempt)
  {
    const std::optional<uint64_t> now = ReadPropertyValue("EDID");
    const uint64_t blob_id = now ? *now : GetPropertyValue("EDID").value_or(0);

    if (blob_id == 0)
    {
      CLog::LogF(LOGDEBUG, "failed to find EDID property for connector: {}",
                 m_connector->connector_id);
      return {};
    }

    drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(m_fd, blob_id);
    if (!blob)
    {
      if (now)
        continue; // (let go in between: the property has another blob now)
      return {};
    }

    auto data = static_cast<uint8_t*>(blob->data);
    auto edid = std::vector<uint8_t>(data, data + blob->length);

    drmModeFreePropertyBlob(blob);

    if (now && ReadPropertyValue("EDID") != now)
      continue; // (replaced while it was read: the id may have named another blob by then)
    return edid;
  }
  return {};
}
