/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "filesystem/File.h"

#include <cstddef>
#include <cstdint>
#include <string>

namespace KODI::UTILS
{

/*!
 * \brief Hades: what a small file of the profile says, or nothing where it cannot be read whole
 *
 * An add-on can write there, so the size is looked at before anything is read: a file of more than
 * \p limit bytes is left alone, and the interface does not wait for it nor holds it in memory.
 */
inline std::string ReadSmallFile(const std::string& path, size_t limit)
{
  XFILE::CFile file;
  if (!XFILE::CFile::Exists(path, false) || !file.Open(path, XFILE::READ_TRUNCATED))
    return {};
  const int64_t length = file.GetLength();
  if (length <= 0 || length > static_cast<int64_t>(limit))
    return {};
  std::string text(static_cast<size_t>(length), '\0');
  for (size_t done = 0; done < text.size();)
  {
    const ssize_t read = file.Read(text.data() + done, text.size() - done);
    if (read <= 0)
      return {};
    done += static_cast<size_t>(read);
  }
  return text;
}

} // namespace KODI::UTILS
