/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <map>
#include <optional>
#include <string>

namespace XFILE
{
/*!
 * \brief The headers that the options of an address set in a CCurlFile, undone when the file is
 * given another address
 *
 * The options after the '|' of an address (Authorization, the API key of an add-on, any header)
 * became headers of the file for good: a CCurlFile that then asked for another address sent them
 * there too, to whatever server it was on. One file asks for many addresses where its user keeps it
 * (CCurlHttpClient, the scrapers, a directory over HTTP). The headers of the options are now those
 * of their address: each one is noted with what the file held under its name before (a header that
 * its user set), and put back as it was when the file is given the next address
 * (CCurlFile::ParseAndCorrectUrl()). A header that the user of the file sets itself
 * (CCurlFile::SetRequestHeader()) stays for every address, as before.
 */
class COptionHeaders
{
public:
  using Headers = std::map<std::string, std::string>;

  //! A header of the options of the address: set, with what the file held under its name before
  //! noted the first time
  void Set(Headers& headers, const std::string& name, const std::string& value)
  {
    if (!m_before.contains(name))
    {
      const auto held = headers.find(name);
      m_before.emplace(name, held != headers.end() ? std::optional<std::string>{held->second}
                                                   : std::nullopt);
    }
    headers[name] = value;
  }

  //! What the options of the address set, undone: each header as the file held it before them
  void Undo(Headers& headers)
  {
    for (const auto& [name, before] : m_before)
    {
      if (before.has_value())
        headers[name] = *before;
      else
        headers.erase(name);
    }
    m_before.clear();
  }

  //! A header that the user of the file sets itself: its own from now on, kept for every address
  void Forget(const std::string& name) { m_before.erase(name); }

  //! The headers of the file cleared by its user: nothing of the options to undo
  void Clear() { m_before.clear(); }

private:
  std::map<std::string, std::optional<std::string>> m_before;
};
} // namespace XFILE
