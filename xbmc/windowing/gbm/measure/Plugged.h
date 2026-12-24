/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <map>
#include <string>
#include <vector>

/*!
 * \file
 * \brief Hades: the colour meters that are plugged in, as the kernel lists the USB devices. Nothing is asked of any of
 *        them, and their names are those of the table here, not what a device says of itself.
 *
 * Pure logic but for the folder that it reads: a host test runs it (tools/regress of LibreELEC, hades-meter).
 */
namespace KODI::WINDOWING::GBM::MEASURE
{

//! {the device's place in USB: the name of the model}
using MetersInUsb = std::map<std::string, std::string>;

//! \param folder where the kernel lists them
MetersInUsb MetersPlugged(const std::string& folder = "/sys/bus/usb/devices");

//! The names of those that are in `now` and were not `before`
std::vector<std::string> NewOnes(const MetersInUsb& before, const MetersInUsb& now);

} // namespace KODI::WINDOWING::GBM::MEASURE
