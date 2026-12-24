/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <string>
#include <string_view>

/*!
 * \brief The codes that an i1Display asks for before it reads
 *
 * Hades does not have them. They are in the driver of those meters in ArgyllCMS, which Debian
 * distributes: if the owner of the meter says so, that one file is brought from there (or given by
 * them), its sum is checked, the table is taken from it and kept on this computer, and the rest is
 * thrown away. They go to hades-meter when a meter asks for one, and to nowhere else: neither a log
 * nor a message has them.
 */
namespace KODI::WINDOWING::GBM::MEASURE::CODES
{

// The archive that hades-meter is built from (LibreELEC's packages/graphics/argyll)
constexpr const char* ADDRESS = "https://snapshot.debian.org/archive/debian/20260707T142919Z/"
                                "pool/main/a/argyll/argyll_3.5.0+repack.orig.tar.xz";
constexpr const char* SHA256 = "34144953b2d33133f95955d2a2c13402a879cc9361925bc478910ed5e72d9598";
constexpr size_t BYTES = 6622868;

constexpr size_t MOST = 20; //!< what hades-meter takes
constexpr size_t MOST_BYTES = 1024;

//! The codes of an archive whose sum was checked, a line each, as hades-meter takes them; empty: none
std::string FromArchive(std::string_view archive);
//! ... of the source of the driver
std::string FromSource(std::string_view source);
//! Whether a text is as those: what is on the disk may be anything
bool AreCodes(std::string_view text);

std::string Load(const std::string& path); //!< empty: there are none
bool Save(const std::string& path, std::string_view codes);
bool Forget(const std::string& path); //!< true too if there were none

} // namespace KODI::WINDOWING::GBM::MEASURE::CODES
