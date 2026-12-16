/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <algorithm>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

/*!
 * \brief Hades: the resolutions of the display replaced in one step
 *        (CDisplaySettings::ReplaceCustomResolutions())
 *
 * CDisplaySettings::GetResolutionInfo() takes the lock of the list only to find an entry: it
 * gives a reference, which its caller reads after the lock is let go. A list made again in place
 * (ClearCustomResolutions(), then AddResolutionInfo() for each resolution) destroys the entries
 * that such a reference names, or moves them (a vector that grows), while a reader of another
 * thread (a JSON-RPC request, an add-on, a setting) may be copying one: the copy reads freed
 * memory. A window system that makes its resolutions again while Kodi runs (GBM, when the display
 * changed) does that from the application thread.
 *
 * Here the new list is made apart, whole (the entries before firstCustom as they were, then the
 * resolutions of the display, the desktop entry a copy of one of them), and then takes the place
 * of the one before, which is kept, not freed: a reference into it stays valid, of the list
 * before. The caller holds the lock of the list around this, and lets a list before go once it
 * can no longer be read (utils/RetiredKept.h).
 *
 * Only what is done is here, with nothing of Kodi in it, so that it can be tested by itself.
 */
namespace RESOLUTION_LIST
{

/*!
 * \param list the list of resolutions
 * \param resolutions the resolutions of the display, from firstCustom on
 * \param desktop the one of them that the entry at desktopAt is a copy of (as it is given, before
 *        correct()); none: that entry stays as it was
 * \param correct what an entry of the list is made of a resolution (AddResolutionInfo())
 * \param retired where the list before is kept
 */
template<typename Info, typename Correct>
void Replace(std::vector<Info>& list,
             const std::vector<Info>& resolutions,
             std::optional<std::size_t> desktop,
             std::size_t desktopAt,
             std::size_t firstCustom,
             Correct&& correct,
             std::vector<std::vector<Info>>& retired)
{
  std::vector<Info> next(list.begin(), list.begin() + std::min(list.size(), firstCustom));
  next.resize(firstCustom);
  next.reserve(firstCustom + resolutions.size());
  for (const Info& resolution : resolutions)
    next.push_back(correct(resolution));
  if (desktop && *desktop < resolutions.size() && desktopAt < next.size())
    next[desktopAt] = resolutions[*desktop];
  list.swap(next);
  // (moved, not copied: the storage that the references name goes with it)
  retired.emplace_back(std::move(next));
}

} // namespace RESOLUTION_LIST
