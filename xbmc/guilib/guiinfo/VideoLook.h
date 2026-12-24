/*
 *  Copyright (C) 2026 LibreELEC Hades
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "FileItem.h"
#include "utils/Artwork.h"
#include "utils/StreamDetails.h"
#include "video/VideoInfoTag.h"

namespace KODI::GUILIB::GUIINFO
{

/*!
 * \brief Hades: Adds to the video that plays what was looked for beside its file meanwhile.
 *
 * What something else changed in that time stays as it is.
 *
 * \param item the video that plays, as it is now
 * \param before the same video, as it was when the look began
 * \param found the same video, with what the look found
 */
inline void TakeWhatWasFound(CFileItem& item, const CFileItem& before, const CFileItem& found)
{
  // (a picture that was known and is not there any more goes)
  KODI::ART::Artwork art = item.GetArt();
  const auto of = [](const KODI::ART::Artwork& from, const std::string& type)
  {
    const auto it = from.find(type);
    return it == from.end() ? std::string() : it->second;
  };
  for (const KODI::ART::Artwork* types : {&found.GetArt(), &before.GetArt()})
  {
    for (const auto& [type, url] : *types)
    {
      const std::string now = of(found.GetArt(), type);
      if (of(art, type) != of(before.GetArt(), type) || of(art, type) == now)
        continue;
      if (now.empty())
        art.erase(type);
      else
        art[type] = now;
    }
  }
  if (art != item.GetArt())
    item.SetArt(art);

  if (found.HasVideoInfoTag() && found.GetVideoInfoTag()->HasStreamDetails())
  {
    const CVideoInfoTag none;
    const CVideoInfoTag& had = before.HasVideoInfoTag() ? *before.GetVideoInfoTag() : none;
    const CVideoInfoTag& has = *found.GetVideoInfoTag();
    CVideoInfoTag& tag = *item.GetVideoInfoTag();
    if (tag.m_streamDetails == had.m_streamDetails)
      tag.m_streamDetails = has.m_streamDetails;
    if (tag.GetStaticDuration() == had.GetStaticDuration())
      tag.SetDuration(has.GetStaticDuration());
  }

  for (const auto& [name, value] : found.GetProperties())
  {
    if (item.GetProperty(name) == before.GetProperty(name))
      item.SetProperty(name, value);
  }
}

} // namespace KODI::GUILIB::GUIINFO
