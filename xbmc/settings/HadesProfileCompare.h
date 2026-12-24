/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "settings/HadesProfiles.h"

#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

/*!
 * \file
 * \brief Two picture profiles compared while a video plays: the video goes from one to the other with a key, and
 *        keeps the one that it had unless the person at the TV keeps another. The rules, without Kodi (a host test
 *        runs them); their place in the player is in HadesProfilesKodi.cpp and dialogs/GUIDialogHadesCompare.cpp.
 */
namespace KODI::SETTINGS::PROFILES::COMPARE
{

//! How the picture of the video goes out now: which settings of a profile reach it
enum class Route
{
  UNKNOWN, //!< not known yet: any setting may
  AS_IT_IS, //!< Kodi or the bridge draws it as it is: the display maps it
  HDR_TUNNEL, //!< HDR as it is in the transport of Dolby Vision, bit for bit
  DV_STANDARD, //!< native Dolby Vision that the TV maps
  DV_LOW_LATENCY, //!< native Dolby Vision that Hades maps
  DV_AS_HDR10, //!< rebuilt and mapped to an HDR10 display
  DV_AS_SDR,
  HDR10_ADAPTED, //!< HDR10 or HDR10+ mapped to the display
  HDR_AS_SDR,
};

/*!
 * \brief Whether a setting of a profile can change the picture of a video that goes out this way
 *
 * Said "no" only where the setting is not read there. One that is read and may still change nothing (a trim pass of
 * a film without trims, a curve where the HDR10+ metadata gives its own) counts as "yes".
 */
inline bool Reaches(Route route, std::string_view setting)
{
  // (how a 4:3 video fills the screen is the place of the picture, whatever goes out)
  if (setting == "videoplayer.stretch43")
    return true;
  // (the upscalers take every picture but the one that goes on bit for bit; Kodi's own scalers, those that Kodi draws)
  if (setting.starts_with("videoplayer.hadesupscaler"))
    return route != Route::HDR_TUNNEL;
  if (setting == "videoplayer.hqscalers")
    return route == Route::UNKNOWN || route == Route::AS_IT_IS;
  // (the light of 3D, where the film's own colour goes)
  if (setting == "videoplayer.hades3dbrighter")
    return route != Route::HDR_TUNNEL && route != Route::DV_STANDARD;
  if (!setting.starts_with("videoscreen."))
    return false;
  setting.remove_prefix(12);
  const auto one = [setting](std::initializer_list<std::string_view> of)
  {
    for (const auto s : of)
      if (s == setting)
        return true;
    return false;
  };
  // (3.0) the picture by hand: the film's own colour wherever Hades has the picture in its hands (of what it draws as it
  // is, SDR alone: whoever asks for a film knows which); the shape of the curve wherever it maps; the times of the scenes
  // and the peak of the film where it maps HDR10
  if (setting.starts_with("hadessat") || setting.starts_with("hadeshue"))
    return route != Route::HDR_TUNNEL && route != Route::DV_STANDARD;
  if (setting.starts_with("hadesmap") || setting == "hadescurve" || setting == "hadesraisedblack")
    return route != Route::HDR_TUNNEL && route != Route::DV_STANDARD && route != Route::AS_IT_IS;
  if (setting.starts_with("hadesscene") || setting == "hadesfilmpeak" || setting == "hadesburntsubs")
    return route == Route::UNKNOWN || route == Route::HDR10_ADAPTED || route == Route::HDR_AS_SDR;
  switch (route)
  {
    case Route::UNKNOWN:
      return true;
    case Route::AS_IT_IS:
      return one({"hadeschromaedges", "hadesdeband", "hadessharpness"});
    case Route::HDR_TUNNEL:
      return false;
    case Route::DV_STANDARD:
      return one({"hadesdvcm40", "hadesdvnotrims", "hadesdvblacklift", "hadesdvbrighter",
                  "hadesdvbrighterstart", "hadesdvbrighteramount"});
    case Route::DV_LOW_LATENCY:
      return one({"hadesdvcm40", "hadesdvnotrims", "hadesdvtrimpasshdr", "hadesdvexpand",
                  "hadesdvbrighterstart", "hadesdvbrighteramount", "hadesdvllcurve"});
    case Route::DV_AS_HDR10:
      return one({"hadesdvnotrims", "hadesdvtrimpasshdr", "hadesdvexpand", "hadesdvbrighterstart",
                  "hadesdvbrighteramount", "hadesdvhdr10curve", "hadessharpness"});
    case Route::DV_AS_SDR:
      return one({"hadesdvnotrims", "hadesdvtrimpass", "hadesdvsdrcurve", "hadessharpness"});
    case Route::HDR10_ADAPTED:
      return one({"hadesdvhdr10curve", "hadeshdr10brightness", "hadeshdr10highlights",
                  "hadeshdr10specks", "hadeschromaedges", "hadessharpness"});
    case Route::HDR_AS_SDR:
      return one({"hadeshdr10brightness", "hadeshdr10highlights", "hadeshdr10specks",
                  "hadeschromaedges", "hadessharpness"});
  }
  return true;
}

/*!
 * \brief Whether two decisions give a video that goes out this way the same picture
 * \param current a setting as it is saved, for one that a decision does not set (nothing: not in this Kodi)
 */
inline bool SamePicture(Route route,
                        const Decision& a,
                        const Decision& b,
                        const std::function<std::optional<int>(const std::string&)>& current)
{
  const auto value = [&current](const Decision& d, const std::string& id)
  {
    const auto given = ValueFor(d, id);
    return given ? given : current ? current(id) : std::nullopt;
  };
  // (where brighter than mastered starts and how much it gives change nothing while it is off)
  const auto off = [&](const char* id)
  { return !value(a, id).value_or(0) && !value(b, id).value_or(0); };
  const bool shapeless =
      route != Route::UNKNOWN && off(route == Route::DV_STANDARD ? "videoscreen.hadesdvbrighter"
                                                                 : "videoscreen.hadesdvexpand");
  for (const std::string& id : Settings())
  {
    if (!Reaches(route, id) || value(a, id) == value(b, id))
      continue;
    if (shapeless &&
        (id == "videoscreen.hadesdvbrighterstart" || id == "videoscreen.hadesdvbrighteramount"))
      continue;
    return false;
  }
  return true;
}

//! One of the two
struct Side
{
  std::shared_ptr<const Decision> decision;
  Chosen chosen; //!< what is kept for the video if this one stays
};

//! The comparison of a video. Nothing here is saved: the caller puts the decision that each call returns in the
//! place of the video's own.
class CComparison
{
public:
  using Choice = std::shared_ptr<const Decision>;

  bool Active() const { return m_before != nullptr; }
  unsigned int Video() const { return m_video; }
  bool Second() const { return m_second; }
  const Side& Of(bool second) const { return m_sides[second]; }
  //! Whether this one is what the video had before: to keep it is to leave the video as it was
  bool WasBefore(bool second) const
  {
    const Choice& d = m_sides[second].decision;
    return Active() && d && d->profile == m_before->profile;
  }

  //! \return the first of the two, for the video, or nothing: a comparison is on, or a part of it is missing
  Choice Begin(unsigned int video, Choice before, Side a, Side b)
  {
    if (Active() || !video || !before || !a.decision || !b.decision || a.decision == b.decision)
      return nullptr;
    m_video = video;
    m_before = std::move(before);
    m_sides[0] = std::move(a);
    m_sides[1] = std::move(b);
    m_second = false;
    return m_sides[0].decision;
  }

  //! \return the other one, or nothing without a comparison
  Choice Switch()
  {
    if (!Active())
      return nullptr;
    m_second = !m_second;
    return m_sides[m_second].decision;
  }

  /*!
   * \brief The comparison ends
   * \param now the decision in the place of the video's own
   * \return the one of before for that place, or nothing where the place is no longer of the comparison (another
   *         decision was made for it, or it is of another video)
   */
  Choice End(const Choice& now)
  {
    Choice back = Active() && now && (now == m_sides[0].decision || now == m_sides[1].decision)
                      ? m_before
                      : nullptr;
    *this = {};
    return back;
  }

private:
  unsigned int m_video = 0;
  Choice m_before;
  Side m_sides[2];
  bool m_second = false;
};

} // namespace KODI::SETTINGS::PROFILES::COMPARE
