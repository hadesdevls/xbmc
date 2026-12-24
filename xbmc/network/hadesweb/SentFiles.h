/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <deque>
#include <string>
#include <utility>

#include <unistd.h>

namespace HADESWEB
{

//! Hades: the files that came from the phones for the film that plays ("Hades in your browser"). They are kept in memory
//! (/run), so only the last ones are: a phone could send others without end
class CSentFiles
{
public:
  static constexpr size_t MOST = 16;

  void Add(std::string path)
  {
    m_files.push_back(std::move(path));
    for (; m_files.size() > MOST; m_files.pop_front())
      unlink(m_files.front().c_str());
  }

private:
  std::deque<std::string> m_files;
};

} // namespace HADESWEB
