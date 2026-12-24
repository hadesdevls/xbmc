/*
 *  Copyright (C) 2005-2020 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DRMObject.h"

#include "utils/log.h"

#include <algorithm>
#include <array>

using namespace KODI::WINDOWING::GBM;

namespace
{

constexpr std::array<std::pair<uint32_t, const char*>, 8> DrmModeObjectTypes = {
    {{DRM_MODE_OBJECT_CRTC, "crtc"},
     {DRM_MODE_OBJECT_CONNECTOR, "connector"},
     {DRM_MODE_OBJECT_ENCODER, "encoder"},
     {DRM_MODE_OBJECT_MODE, "mode"},
     {DRM_MODE_OBJECT_PROPERTY, "property"},
     {DRM_MODE_OBJECT_FB, "framebuffer"},
     {DRM_MODE_OBJECT_BLOB, "blob"},
     {DRM_MODE_OBJECT_PLANE, "plane"}}};
}

CDRMObject::CDRMObject(int fd) : m_fd(fd)
{
}

std::string CDRMObject::GetTypeName() const
{
  auto name = std::find_if(DrmModeObjectTypes.begin(), DrmModeObjectTypes.end(),
                           [this](const auto& p) { return p.first == m_type; });
  if (name != DrmModeObjectTypes.end())
    return name->second;

  return "invalid type";
}

std::string CDRMObject::GetPropertyName(uint32_t propertyId) const
{
  auto prop = std::find_if(m_propsInfo.begin(), m_propsInfo.end(),
                           [&propertyId](const auto& p) { return p->prop_id == propertyId; });
  if (prop != m_propsInfo.end())
    return prop->get()->name;

  return "invalid property";
}

uint32_t CDRMObject::GetPropertyId(std::string_view name) const
{
  auto property = std::find_if(m_propsInfo.begin(), m_propsInfo.end(),
                               [&name](const auto& prop) { return prop->name == name; });

  if (property != m_propsInfo.end())
    return property->get()->prop_id;

  return 0;
}

bool CDRMObject::GetProperties(uint32_t id, uint32_t type)
{
  m_props.reset(drmModeObjectGetProperties(m_fd, id, type));
  if (!m_props)
    return false;

  m_id = id;
  m_type = type;

  for (uint32_t i = 0; i < m_props->count_props; i++)
    m_propsInfo.emplace_back(std::unique_ptr<drmModePropertyRes, DrmModePropertyResDeleter>(
        drmModeGetProperty(m_fd, m_props->props[i])));

  return true;
}

bool CDRMObject::SupportsPropertyBit(std::string_view name, std::string_view bitName) const
{
  auto property = std::find_if(m_propsInfo.begin(), m_propsInfo.end(),
                               [&name](const auto& prop) { return prop->name == name; });
  if (property == m_propsInfo.end())
    return false;
  auto prop = property->get();
  if (!static_cast<bool>(drm_property_type_is(prop, DRM_MODE_PROP_BITMASK)))
    return false;
  for (int j = 0; j < prop->count_enums; j++)
    if (prop->enums[j].name == bitName)
      return true;
  return false;
}

std::optional<uint64_t> CDRMObject::GetPropertyEnumValue(std::string_view name,
                                                         std::string_view valueName) const
{
  auto property = std::find_if(m_propsInfo.begin(), m_propsInfo.end(),
                               [&name](const auto& prop) { return prop->name == name; });

  if (property == m_propsInfo.end())
    return {};

  auto prop = property->get();

  if (!static_cast<bool>(drm_property_type_is(prop, DRM_MODE_PROP_ENUM)))
    return {};

  for (int j = 0; j < prop->count_enums; j++)
  {
    if (prop->enums[j].name != valueName)
      continue;

    return std::make_optional<uint64_t>(prop->enums[j].value);
  }

  return {};
}

std::optional<std::string> CDRMObject::GetPropertyEnumName(std::string_view name,
                                                           uint64_t value) const
{
  auto property =
      std::ranges::find_if(m_propsInfo, [&name](const auto& prop) { return prop->name == name; });

  if (property == m_propsInfo.end())
    return {};

  auto prop = property->get();

  if (!static_cast<bool>(drm_property_type_is(prop, DRM_MODE_PROP_ENUM)))
    return {};

  for (int j = 0; j < prop->count_enums; j++)
  {
    if (prop->enums[j].value == value)
      return std::string(prop->enums[j].name);
  }

  return {};
}

std::optional<uint64_t> CDRMObject::GetPropertyValue(std::string_view name) const
{
  auto property =
      std::ranges::find_if(m_propsInfo, [&name](const auto& prop) { return prop->name == name; });

  if (property == m_propsInfo.end())
    return {};

  return m_props->prop_values[std::ranges::distance(m_propsInfo.begin(), property)];
}

bool CDRMObject::CachePropertyValue(uint32_t propertyId, uint64_t value)
{
  for (size_t i = 0; i < m_propsInfo.size(); i++)
  {
    if (m_propsInfo[i]->prop_id == propertyId)
    {
      m_props->prop_values[i] = value;
      return true;
    }
  }
  return false;
}

std::optional<std::pair<uint64_t, uint64_t>> CDRMObject::GetRangePropertyLimits(
    std::string_view name) const
{
  auto property =
      std::ranges::find_if(m_propsInfo, [&name](const auto& prop) { return prop->name == name; });

  if (property == m_propsInfo.end())
    return {};

  auto prop = property->get();

  if (!static_cast<bool>(drm_property_type_is(prop, DRM_MODE_PROP_RANGE)))
    return {};

  if (prop->count_values != 2)
    return {};

  return std::make_pair(prop->values[0], prop->values[1]);
}

bool CDRMObject::SetProperty(std::string_view name, uint64_t value)
{
  auto property = std::find_if(m_propsInfo.begin(), m_propsInfo.end(),
                               [&name](const auto& prop) { return prop->name == name; });

  if (property != m_propsInfo.end())
  {
    if (drmModeObjectSetProperty(m_fd, m_id, m_type, property->get()->prop_id, value))
    {
      // (Hades: said, with what the kernel said)
      CLog::LogF(LOGWARNING, "the {} {} could not set its property {} to {}: {}", GetTypeName(),
                 m_id, name, value, strerror(errno));
      return false;
    }
    return CachePropertyValue(property->get()->prop_id, value);
  }

  return false;
}

std::optional<uint64_t> CDRMObject::ReadPropertyValue(std::string_view name) const
{
  const uint32_t propertyId = GetPropertyId(name);
  if (!propertyId || !m_id)
    return {};

  std::unique_ptr<drmModeObjectProperties, DrmModeObjectPropertiesDeleter> props(
      drmModeObjectGetProperties(m_fd, m_id, m_type));
  if (!props)
    return {};

  for (uint32_t i = 0; i < props->count_props; i++)
  {
    if (props->props[i] == propertyId)
      return props->prop_values[i];
  }
  return {};
}

std::vector<uint8_t> CDRMObject::ReadPropertyBlob(std::string_view name) const
{
  const std::optional<uint64_t> blobId = ReadPropertyValue(name);
  if (!blobId || *blobId == 0 || *blobId > UINT32_MAX)
    return {};
  std::vector<uint8_t> bytes;
  if (drmModePropertyBlobPtr blob = drmModeGetPropertyBlob(m_fd, static_cast<uint32_t>(*blobId)))
  {
    const auto* data = static_cast<const uint8_t*>(blob->data);
    bytes.assign(data, data + blob->length);
    drmModeFreePropertyBlob(blob);
  }
  return bytes;
}

bool CDRMObject::RefreshPropertyValues()
{
  if (!m_id || !m_props)
    return false;

  std::unique_ptr<drmModeObjectProperties, DrmModeObjectPropertiesDeleter> props(
      drmModeObjectGetProperties(m_fd, m_id, m_type));
  if (!props)
    return false;

  // (by the id of each: the values kept are in the order in which they were read first)
  for (uint32_t i = 0; i < props->count_props; i++)
    CachePropertyValue(props->props[i], props->prop_values[i]);
  return true;
}

std::vector<std::string> CDRMObject::GetPropertyBitmaskNames(std::string_view name,
                                                             uint64_t value) const
{
  std::vector<std::string> names;
  auto property =
      std::ranges::find_if(m_propsInfo, [&name](const auto& prop) { return prop->name == name; });

  if (property == m_propsInfo.end())
    return names;

  auto prop = property->get();

  if (!static_cast<bool>(drm_property_type_is(prop, DRM_MODE_PROP_BITMASK)))
    return names;

  // The value of an enum of a bitmask property is the number of its bit.
  for (uint64_t bit = 0; bit < 64; bit++)
  {
    if (!(value & (uint64_t{1} << bit)))
      continue;
    for (int j = 0; j < prop->count_enums; j++)
    {
      if (prop->enums[j].value == bit)
      {
        names.emplace_back(prop->enums[j].name);
        break;
      }
    }
  }
  return names;
}

std::optional<bool> CDRMObject::IsPropertyImmutable(std::string_view name) const
{
  auto property =
      std::ranges::find_if(m_propsInfo, [&name](const auto& prop) { return prop->name == name; });

  if (property == m_propsInfo.end())
    return {};

  // Hades: immutable is a flag of a property, not a type: drm_property_type_is() compares the type
  // alone (the legacy and extended type bits of its flags) and was never true for it. An immutable
  // zpos (i915's planes, amdgpu's primary and cursor planes) was taken as one that Kodi may set.
  return (property->get()->flags & DRM_MODE_PROP_IMMUTABLE) != 0;
}

bool CDRMObject::SupportsProperty(std::string_view name)
{
  auto property = std::find_if(m_propsInfo.begin(), m_propsInfo.end(),
                               [&name](const auto& prop) { return prop->name == name; });

  if (property != m_propsInfo.end())
    return true;

  return false;
}
