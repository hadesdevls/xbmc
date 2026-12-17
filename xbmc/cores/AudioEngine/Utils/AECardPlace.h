/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

/*!
 * Hades: where a sound card is, from the way of its device in sysfs (the link
 * "/sys/class/sound/card<N>/device" resolved, which CAESinkALSA reads): the nearest PCI device on
 * that way, and whether a USB bus is on it. Only the path is read here.
 */
namespace AE::CARD_PLACE
{
//! "0000:01:00.1", as sysfs names a PCI device
inline bool IsPciAddress(std::string_view name)
{
  if (name.size() != 12 || name[4] != ':' || name[7] != ':' || name[10] != '.')
    return false;
  for (std::size_t i = 0; i < name.size(); ++i)
  {
    if (i != 4 && i != 7 && i != 10 && !std::isxdigit(static_cast<unsigned char>(name[i])))
      return false;
  }
  return true;
}

//! "usb3": Linux names the root hub of USB bus N "usb<N>" (drivers/usb/core/usb.c, usb_alloc_dev())
inline bool IsUsbBus(std::string_view name)
{
  return name.size() > 3 && name.starts_with("usb") &&
         name.find_first_not_of("0123456789", 3) == std::string_view::npos;
}

struct Place
{
  std::string pciDevice; //!< the folder of the nearest PCI device; empty where there is none
  bool onUsb{false}; //!< a USB bus between the device of the card and that PCI device
};

/*!
 * The device of an HD Audio card is the controller itself
 * ("/sys/devices/pci0000:00/0000:00:01.1/0000:01:00.1"); the one of a SOF machine driver is a
 * platform device under it; the one of a USB sound card is its USB interface (sound/usb/card.c,
 * snd_card_new(&intf->dev, ...)), under the root hub of its bus and the USB controller
 * (".../0000:66:00.3/usb5/5-1/5-1:1.0").
 */
inline Place PlaceOf(std::string_view device)
{
  Place place;
  while (device.size() > 1)
  {
    const std::size_t slash = device.find_last_of('/');
    if (slash == std::string_view::npos)
      break;
    const std::string_view part = device.substr(slash + 1);
    if (IsUsbBus(part))
      place.onUsb = true;
    if (IsPciAddress(part))
    {
      place.pciDevice = std::string(device);
      break;
    }
    device = device.substr(0, slash);
  }
  return place;
}
} // namespace AE::CARD_PLACE
