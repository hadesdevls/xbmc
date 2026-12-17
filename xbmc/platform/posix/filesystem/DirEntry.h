/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cerrno>

#include <dirent.h>

namespace XFILE
{
/*!
 * \brief Hades: read the next entry of an open directory stream and tell the end of the
 *        directory from a failure
 *
 * readdir() returns NULL both at the end of the directory and when it fails, and says which only
 * through errno, which it leaves alone at the end. A file system that cannot read a part of a
 * directory (a damaged index of NTFS, a device that fails in the middle) used to end the listing
 * for a caller that only looks at the pointer: a folder that looks complete and lacks files.
 *
 * \param dir the open directory stream
 * \param entry the next entry, or nullptr at the end or after a failure
 * \return 0, or the errno of the failure when no entry came because readdir() failed
 */
inline int ReadNextDirEntry(DIR* dir, dirent*& entry)
{
  errno = 0;
  entry = readdir(dir);
  return entry ? 0 : errno;
}
} // namespace XFILE
