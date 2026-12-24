/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDCodecs/Overlay/DVDOverlay.h"
#include "DVDOverlayContainer.h"
#include "OverlayFrameMatch.h"
#include "SubtitleFileTime.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

// The overlays a picture shows (subtitles, the menus of a disc), picked when it is decoded
// (CVideoPlayerVideo::ProcessOverlays()) and, while the clock stands (a pause), picked again for
// the pictures held for the screen when subtitles are turned off or on, moved in time or another
// track is chosen, since no new picture comes to show the change
// (CRenderManager::RefreshOverlaysInPause()).

namespace KODI::VIDEOPLAYER
{
//! Whether subtitles are shown and their delay, as the player set them last, and the number of
//! that setting (a change gives another)
struct SubtitleChoice
{
  bool on{false};
  double delay{0.0};
  uint64_t stamp{0};
};

//! The overlays a picture may show, and what they were picked with
struct OverlayPick
{
  bool valid{false};
  double pts{0.0}; //!< the picture's time
  double duration{0.0}; //!< how long it lasts
  bool on{false}; //!< SubtitleChoice::on
  double delay{0.0}; //!< SubtitleChoice::delay
  bool pipText{false}; //!< those of a commentary, in the place of the film's
  uint64_t choice{0}; //!< SubtitleChoice::stamp
  uint64_t changes{0}; //!< CDVDOverlayContainer::Changes()
  uint64_t generation{0}; //!< CDVDOverlayContainer::Generation()
  //! those on screen at the picture's time, whether subtitles are shown or not, as the container
  //! has them
  VecOverlays candidates;
};

//! What a picture draws: each overlay with the time it is drawn at
using ShownOverlays = std::vector<std::pair<std::shared_ptr<CDVDOverlay>, double>>;

//! Whether an overlay is on screen with a picture at pts that lasts duration: at the middle of
//! the picture (OverlayFrameMatch.h), less the subtitle delay unless it is forced, and for a line
//! of a subtitle file on the time of the title (CDVDOverlayContainer::TimeFor())
inline bool OnScreenWith(const CDVDOverlayContainer& container,
                         const CDVDOverlay& overlay,
                         double pts,
                         double duration,
                         double delay,
                         std::optional<double>* usedTitleShift = nullptr)
{
  const double matchPts{OverlayMatchTime(pts, duration)};
  const double matchTime{overlay.bForced ? matchPts : matchPts - delay};
  return OverlayShownAt(overlay.iPTSStartTime, overlay.iPTSStopTime,
                        container.TimeFor(overlay, matchTime, usedTitleShift));
}

//! The overlays of the container on screen with a picture at pts that lasts duration, under the
//! lock of the container
inline OverlayPick PickOverlays(CDVDOverlayContainer& container,
                                double pts,
                                double duration,
                                const SubtitleChoice& choice,
                                std::vector<SUBTITLE_FILE_TIME::Placement>* pgsPlacements = nullptr)
{
  OverlayPick pick;
  pick.valid = true;
  pick.pts = pts;
  pick.duration = duration;
  pick.on = choice.on;
  pick.delay = choice.delay;
  pick.choice = choice.stamp;

  std::unique_lock lock(container);
  pick.changes = container.Changes();
  pick.generation = container.Generation();
  // the window of a disc's commentary (CDiscPip), under the subtitles and the menus
  for (const std::shared_ptr<CDVDOverlay>& overlay : container.GetPip())
  {
    if (OnScreenWith(container, *overlay, pts, duration, choice.delay))
      pick.candidates.push_back(overlay);
  }
  // ... and its subtitles, which are shown in the place of the others while there is a commentary.
  // Where subtitles are hidden, the forced ones are the film's
  const VecOverlays* const pipText{
      choice.on ? container.GetPipTextAt(OverlayMatchTime(pts, duration)) : nullptr};
  pick.pipText = pipText != nullptr;
  if (pipText)
  {
    for (const std::shared_ptr<CDVDOverlay>& overlay : *pipText)
    {
      if (OnScreenWith(container, *overlay, pts, duration, choice.delay))
        pick.candidates.push_back(overlay);
    }
  }
  for (const std::shared_ptr<CDVDOverlay>& overlay : *container.GetOverlays())
  {
    if (pipText && !overlay->IsDiscMenu())
      continue;
    if (!pgsPlacements)
    {
      if (OnScreenWith(container, *overlay, pts, duration, choice.delay))
        pick.candidates.push_back(overlay);
      continue;
    }

    CDVDOverlayGroup* pgs = overlay->IsOverlayType(DVDOVERLAY_TYPE_GROUP)
                                ? static_cast<CDVDOverlayGroup*>(overlay.get())
                                : nullptr;
    if (pgs && !pgs->IsExternalPgs())
      pgs = nullptr;

    std::optional<double> shift;
    if (OnScreenWith(container, *overlay, pts, duration, choice.delay, pgs ? &shift : nullptr))
    {
      pick.candidates.push_back(overlay);
      if (pgs && shift && std::isfinite(*shift) && (choice.on || overlay->bForced) &&
          std::isfinite(overlay->iPTSStartTime) && overlay->iPTSStartTime != DVD_NOPTS_VALUE &&
          pgs->ReportPgsPlacementOnce())
      {
        pgsPlacements->push_back(SUBTITLE_FILE_TIME::PlacementOf(
            overlay->iPTSStartTime, overlay->FileOffset(), *shift,
            overlay->bForced ? 0.0 : choice.delay, pts));
      }
    }
  }
  return pick;
}

//! What a picture draws of what it picked: the forced overlays, and the others where subtitles
//! are shown; a group as its overlays, each drawn at the picture's time if it is forced, at it
//! less the subtitle delay if not
inline ShownOverlays Shown(const OverlayPick& pick)
{
  ShownOverlays shown;
  const auto add = [&shown, &pick](const std::shared_ptr<CDVDOverlay>& overlay)
  { shown.emplace_back(overlay, overlay->bForced ? pick.pts : pick.pts - pick.delay); };

  for (const std::shared_ptr<CDVDOverlay>& overlay : pick.candidates)
  {
    if (!overlay->bForced && !pick.on)
      continue;
    if (overlay->IsOverlayType(DVDOVERLAY_TYPE_GROUP))
    {
      for (const std::shared_ptr<CDVDOverlay>& part :
           static_cast<const CDVDOverlayGroup&>(*overlay).m_overlays)
        add(part);
    }
    else
      add(overlay);
  }
  return shown;
}

//! Whether a picture held for the screen while the clock stands picks again: subtitles were
//! turned off or on or moved in time, or the overlays of the container changed, since it picked
inline bool PicksAgain(const OverlayPick& pick, const SubtitleChoice& choice, uint64_t changes)
{
  return pick.valid && (pick.choice != choice.stamp || pick.changes != changes);
}

//! A picture held for the screen picks again: what the container has on screen at its time now.
//! Where nothing was taken out of the container but by the time of a later picture
//! (CDVDOverlayContainer::CleanUp(): the same generation) and the delay is the same, what the
//! picture had picked and the container has no more is still on screen with it: what it had, in
//! its order, still on screen or gone from the container, then what is new, in the container's
//! order; the menus of a disc after the subtitles, as the container keeps them
inline OverlayPick PickAgain(CDVDOverlayContainer& container,
                             const OverlayPick& before,
                             const SubtitleChoice& choice)
{
  const auto has = [](const VecOverlays& overlays, const std::shared_ptr<CDVDOverlay>& overlay)
  { return std::find(overlays.begin(), overlays.end(), overlay) != overlays.end(); };

  std::unique_lock lock(container);
  OverlayPick pick{PickOverlays(container, before.pts, before.duration, choice)};
  if (pick.generation != before.generation || pick.delay != before.delay ||
      pick.pipText != before.pipText)
    return pick;

  VecOverlays held{*container.GetOverlays()};
  held.insert(held.end(), container.GetPip().begin(), container.GetPip().end());
  if (const VecOverlays* const pipText{container.GetPipText()})
    held.insert(held.end(), pipText->begin(), pipText->end());
  VecOverlays candidates;
  for (const std::shared_ptr<CDVDOverlay>& overlay : before.candidates)
  {
    if (has(pick.candidates, overlay) || !has(held, overlay))
      candidates.push_back(overlay);
  }
  for (const std::shared_ptr<CDVDOverlay>& overlay : pick.candidates)
  {
    if (!has(before.candidates, overlay))
      candidates.push_back(overlay);
  }
  std::stable_partition(candidates.begin(), candidates.end(),
                        [](const std::shared_ptr<CDVDOverlay>& overlay)
                        { return !overlay->IsDiscMenu(); });
  std::stable_partition(candidates.begin(), candidates.end(),
                        [](const std::shared_ptr<CDVDOverlay>& overlay)
                        { return overlay->IsOverlayType(DVDOVERLAY_TYPE_PIP); });
  pick.candidates = std::move(candidates);
  return pick;
}
} // namespace KODI::VIDEOPLAYER
