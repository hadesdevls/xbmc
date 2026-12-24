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
 * \brief An address of HTTP as libcurl takes it: its spaces, and the bytes outside ASCII of its
 * path, encoded with '%'.
 *
 * An address written by hand or by an add-on (a .strm file, a playlist, the answer of a plugin)
 * may carry a space, or a letter outside ASCII, as it is. libcurl refuses an address with a space
 * ("URL using bad/illegal format or missing URL"), so such a file could not be opened at all. The
 * bytes outside ASCII of the path it sends encoded with '%', those of the query as they are, and
 * the address it reports as the one it read (CURLINFO_EFFECTIVE_URL) is the one it sent: an
 * address written with them was taken for a redirect to another (CHttpSourceMemory).
 *
 * Encoded() gives the address with each space after the server as %20, and each byte outside
 * ASCII of the path as %XX, in the upper case hexadecimal digits that libcurl writes. Nothing else
 * changes: the scheme, the server and its user details, a '%' already there (the result of
 * Encoded() is its own result), the other bytes of the query, and an address that is not of HTTP
 * or HTTPS. What libcurl takes today it is sent byte for byte as before.
 */
namespace XFILE::HTTP_ADDRESS
{
//! An address of HTTP or HTTPS, the scheme in any case
inline bool IsHttp(std::string_view address)
{
  const auto startsWith = [address](std::string_view scheme)
  {
    if (address.size() < scheme.size())
      return false;
    for (std::size_t i = 0; i < scheme.size(); ++i)
    {
      char c = address[i];
      if (c >= 'A' && c <= 'Z')
        c = static_cast<char>(c - 'A' + 'a');
      if (c != scheme[i])
        return false;
    }
    return true;
  };
  return startsWith("http://") || startsWith("https://");
}

inline std::string Encoded(std::string_view address)
{
  if (!IsHttp(address))
    return std::string(address);
  const std::size_t serverStart = address.find("://") + 3;
  const std::size_t serverEnd = address.find_first_of("/?#", serverStart);
  if (serverEnd == std::string_view::npos)
    return std::string(address);

  static constexpr char HEX[] = "0123456789ABCDEF";
  std::string out(address.substr(0, serverEnd));
  out.reserve(address.size() + 8);
  bool inPath = true;
  for (std::size_t i = serverEnd; i < address.size(); ++i)
  {
    const auto c = static_cast<unsigned char>(address[i]);
    if (c == '?' || c == '#')
      inPath = false;
    if (c == ' ' || (inPath && c >= 0x80))
    {
      out += '%';
      out += HEX[c >> 4];
      out += HEX[c & 0x0F];
    }
    else
      out += static_cast<char>(c);
  }
  return out;
}
} // namespace XFILE::HTTP_ADDRESS
