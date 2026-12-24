/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "Orders.h"
#include "utils/JSONVariantWriter.h"
#include "utils/Variant.h"

#include <cstddef>
#include <limits>
#include <string>
#include <string_view>

/*!
 * \file
 * \brief Hades: what the phones are told, as JSON ("Hades in your browser"). A file or an add-on gives its names in any
 *        bytes and of any length, and the writer of Kodi writes nothing at all where one of them is not UTF-8
 */
namespace HADESWEB
{

//! In UTF-8, and of `most` bytes and a mark at most: U+FFFD for each byte that is of no letter, and never half a letter
inline std::string Tidy(std::string_view text, size_t most)
{
  if (text.size() <= most && IsUtf8(text))
    return std::string(text);
  std::string out;
  while (!text.empty())
  {
    size_t size = 1;
    while (size <= 4 && !IsUtf8(text.substr(0, size)))
      ++size;
    const std::string_view letter = size <= 4 ? text.substr(0, size) : "\xEF\xBF\xBD";
    if (out.size() + letter.size() > most)
      return out + "\xE2\x80\xA6";
    out += letter;
    text.remove_prefix(size <= 4 ? letter.size() : 1);
  }
  return out;
}

//! ... each text in it
inline CVariant TidyAll(const CVariant& value, size_t most)
{
  CVariant out(value.type());
  if (value.isString())
    return CVariant(Tidy(std::string_view(value.c_str(), value.size()), most));
  if (value.isArray())
    for (auto one = value.begin_array(); one != value.end_array(); ++one)
      out.push_back(TidyAll(*one, most));
  else if (value.isObject())
    for (auto one = value.begin_map(); one != value.end_map(); ++one)
      out[Tidy(one->first, most)] = TidyAll(one->second, most);
  else
    return value;
  return out;
}

//! It, as JSON: always something that is
inline std::string JsonOf(const CVariant& value)
{
  std::string out;
  if (CJSONVariantWriter::Write(value, out, true) ||
      CJSONVariantWriter::Write(TidyAll(value, std::numeric_limits<size_t>::max()), out, true))
    return out;
  return "null";
}

//! ... for a part of what all the phones are told, that goes in one packet: long names are cut where it would be too much
inline std::string JsonToTell(const CVariant& value)
{
  constexpr size_t FITS = 32 * 1024;
  constexpr size_t LONGEST = 120;
  std::string out = JsonOf(value);
  return out.size() <= FITS ? out : JsonOf(TidyAll(value, LONGEST));
}

} // namespace HADESWEB
