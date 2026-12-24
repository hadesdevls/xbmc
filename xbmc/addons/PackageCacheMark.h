/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <string>
#include <string_view>

/*!
 * \brief When a package of the add-on cache may be installed without fetching it again
 *
 * An add-on is installed from a ZIP that CAddonInstallJob first copies into
 * special://home/addons/packages/, named by the file name of the address it came from. When its
 * repository gives a digest, the package is fetched again and checked against it every time. When
 * the repository gives none, a package already in the cache under that name was installed as it
 * was, whoever had put it there: a package of another repository, of another address, or a file
 * changed since.
 *
 * A package fetched without a digest is now kept in the add-on database with a mark of what was
 * asked for (the add-on, its version, the repository and the address) and of the file that came
 * (its SHA-256). It is used again only for that same add-on, version, repository and address, and
 * only while it is that same file; anything else is fetched again. The digests that repositories
 * give are kept in the same column, and a mark is never one of them, so a package kept with a
 * mark is not offered as a version to go back to (as a package fetched without a digest never
 * was).
 */
namespace ADDON::PACKAGE_CACHE
{

//! What a package is fetched for
struct Source
{
  std::string id; //!< the add-on asked for
  std::string version; //!< its version, as its repository gives it
  std::string repository; //!< the repository it is fetched from (empty when none)
  std::string location; //!< the address it is fetched from
};

/*!
 * \brief The mark kept for a package fetched without a digest
 * \param source what the package was fetched for
 * \param sha256 the SHA-256 of the file that came, in hexadecimal
 * \return each field with its length, so that no two sources give the same mark; empty when the
 *         add-on, the version, the address or the digest is empty, and such a package is never
 *         used again
 */
inline std::string Mark(const Source& source, std::string_view sha256)
{
  if (source.id.empty() || source.version.empty() || source.location.empty() || sha256.empty())
    return {};

  std::string mark{"hades-fetched:1"};
  const auto add = [&mark](std::string_view name, std::string_view value)
  {
    mark += ' ';
    mark += name;
    mark += ':';
    mark += std::to_string(value.size());
    mark += ':';
    mark += value;
  };
  add("sha256", sha256);
  add("id", source.id);
  add("version", source.version);
  add("repository", source.repository);
  add("location", source.location);
  return mark;
}

/*!
 * \brief Whether a package of the cache is installed as it is
 * \param kept what the add-on database keeps for this add-on and file name (empty if nothing)
 * \param source what the package is wanted for now
 * \param sha256 the SHA-256 of the file in the cache now, in hexadecimal
 * \return true only when the mark kept is the one this package would be given now: no mark, a
 *         digest of a repository, or a mark of another add-on, version, repository, address or
 *         file, and the package is fetched again
 */
inline bool MayReuse(std::string_view kept, const Source& source, std::string_view sha256)
{
  const std::string now = Mark(source, sha256);
  return !now.empty() && kept == now;
}

} // namespace ADDON::PACKAGE_CACHE
