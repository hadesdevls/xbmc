/*
 *      Initial code sponsored by: Voddler Inc (voddler.com)
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "OverlayRenderer.h"

#include "ActiveAreaZoom.h"
#include "GUIInfoManager.h"
#include "OverlayRendererUtil.h"
#include "OverlayShape.h"
#include "ServiceBroker.h"
#include "StereoPictureDepth.h"
#include "addons/Skin.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlay.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayImage.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayLibass.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayPip.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlaySpu.h"
#include "cores/VideoPlayer/DVDCodecs/Overlay/DVDOverlayStereoUtils.h"
#include "cores/VideoPlayer/DVDSubtitles/DVDSubtitlesLibass.h"
#include "dialogs/GUIDialogPlayerProcessInfo.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "settings/DisplaySettings.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <span>
#include <utility>

using namespace KODI;
using namespace OVERLAY;

COverlay::COverlay()
{
  m_x = 0.0f;
  m_y = 0.0f;
  m_width = 0.0f;
  m_height = 0.0f;
  m_type = TYPE_NONE;
  m_align = ALIGN_SCREEN;
  m_pos = POSITION_RELATIVE;
}

COverlay::~COverlay() = default;

namespace
{
/*! \brief Measure the transparent border around a bitmap overlay's visible pixels */
OVERLAY::SContentInset MeasureContentInset(const CDVDOverlayImage& o)
{
  OVERLAY::SContentInset inset;

  if (o.width <= 0 || o.height <= 0 || o.pixels.empty())
    return inset;

  int minX = o.width;
  int maxX = -1;
  int minY = o.height;
  int maxY = -1;

  std::vector<bool> opaque;
  opaque.reserve(o.palette.size());
  for (const uint32_t entry : o.palette)
    opaque.push_back(((entry >> PIXEL_ASHIFT) & 0xff) != 0);

  for (int row = 0; row < o.height; ++row)
  {
    const uint8_t* line = o.pixels.data() + static_cast<size_t>(row) * o.linesize;
    int first = -1;
    int last = -1;

    for (int col = 0; col < o.width; ++col)
    {
      bool visible;
      if (opaque.empty())
      {
        uint32_t pixel;
        std::memcpy(&pixel, line + static_cast<size_t>(col) * 4, sizeof(pixel));
        visible = ((pixel >> PIXEL_ASHIFT) & 0xff) != 0;
      }
      else
      {
        const uint8_t index = line[col];
        visible = index < opaque.size() && opaque[index];
      }

      if (!visible)
        continue;

      if (first < 0)
        first = col;
      last = col;
    }

    if (first < 0)
      continue;

    minX = std::min(minX, first);
    maxX = std::max(maxX, last);
    if (minY > row)
      minY = row;
    maxY = row;
  }

  if (maxY < 0)
    return inset;

  const float width = static_cast<float>(o.width);
  const float height = static_cast<float>(o.height);
  inset.left = static_cast<float>(minX) / width;
  inset.right = static_cast<float>(o.width - 1 - maxX) / width;
  inset.top = static_cast<float>(minY) / height;
  inset.bottom = static_cast<float>(o.height - 1 - maxY) / height;
  return inset;
}

// Keep both stacks inside a shared region. The renderer has already chosen the normal
// margins. Only adjust them if the stacks overlap or reach the opposite edge.
struct SBitmapAnchors
{
  float top;
  float bottom;
  float topGap;
  float bottomGap;
};

template<typename Group>
void FitBitmapStacks(std::span<const Group> groups,
                     SUBTITLES::BARS::Span view,
                     SUBTITLES::BARS::Span picture,
                     SBitmapAnchors& layout,
                     bool clearAbove = false)
{
  if (groups.empty())
    return;

  const bool top = !clearAbove && groups.front().toTop;
  const bool bottom = !groups.back().toTop;
  const float first = std::max(view.y1, picture.y1);
  const float last = std::min(view.y2, picture.y2);
  const float start = top ? layout.top : first;
  const float end = bottom ? layout.bottom : last;
  float height = 0.0f;
  for (const auto& group : groups)
    height += group.rect.Height();

  // Only gaps within each stack are mandatory. Ignore roundoff at a shared boundary.
  const float gaps = static_cast<float>(groups.size() - 1);
  const float spacing = top ? layout.topGap : layout.bottomGap;
  const float fixed = top && bottom ? gaps - 1 : gaps;
  const float frame = view.y2 - view.y1;
  const float tolerance = std::numeric_limits<float>::epsilon() * frame * (gaps + 1);
  if (end - start + tolerance >= height + fixed * spacing || height > frame)
    return;

  // Close the gaps before using the bars. Never shrink a bitmap.
  const bool fits = last - first >= height;
  const float spare = (fits ? last - first : frame) - height;
  const float edge = fits ? std::min(SUBTITLES::BARS::GapOf(frame), spare * 0.5f) : 0.0f;
  const float low = fits ? first + edge : view.y1;
  const float high = fits ? last - edge : view.y2;
  const float gap = gaps > 0.0f ? std::min(spacing, (spare - 2 * edge) / gaps) : 0.0f;
  const float span = height + gaps * gap;
  const float y = std::clamp((start + end - span) * 0.5f, low, std::max(low, high - span));
  if (top)
  {
    layout.top = y;
    layout.topGap = gap;
  }
  if (bottom)
  {
    layout.bottom = y + span;
    layout.bottomGap = gap;
  }
}

// Placement is vertical only. Keep the row interval and the original item index.
struct SBitmapRows
{
  float y1;
  float y2;

  float Height() const { return y2 - y1; }
};

// Decide on the visible group once, before applying any shift. Known bars and an
// explicitly observed full edge are different from a frame we have not measured.
struct SBitmapArea
{
  float first{0.0f};
  float last{0.0f};
  float tolerance{0.0f};
  bool topKnown{false};
  bool bottomKnown{false};
  bool upperSpace{false};
  bool lowerSpace{false};

  bool Select(SUBTITLES::BARS::BitmapRule rule, const SBitmapRows& r) const
  {
    if (!(first < last && r.y1 < r.y2) || !std::isfinite(r.y1) || !std::isfinite(r.y2))
      return false;
    const bool outside = ((topKnown || upperSpace) && r.y1 < first - tolerance) ||
                         ((bottomKnown || lowerSpace) && r.y2 > last + tolerance);
    if (rule == SUBTITLES::BARS::BitmapRule::OUTSIDE)
      return outside;
    return rule == SUBTITLES::BARS::BitmapRule::INSIDE && topKnown && bottomKnown && !outside;
  }
};

SBitmapArea BitmapArea(const CRect& source,
                       const CRect& dest,
                       const CRect& view,
                       const SUBTITLES::BARS::Bar& upper,
                       const SUBTITLES::BARS::Bar& lower)
{
  namespace BARS = SUBTITLES::BARS;
  if (!(source.Height() > 0 && dest.Height() > 0 && view.Height() > 0) ||
      !std::isfinite(source.Height()) || !std::isfinite(dest.Height()) ||
      !std::isfinite(view.Height()) || dest.y2 <= view.y1 || dest.y1 >= view.y2)
    return {};

  const auto valid = [&](const BARS::Bar& b)
  {
    return b.height >= 0 && b.rows >= 0 &&
           (b.height == 0 ? b.rows == 0 : b.rows < b.height && source.y2 <= b.height);
  };
  if (!valid(upper) || !valid(lower) ||
      (upper.height && lower.height && upper.height != lower.height))
    return {};

  const BARS::Rect src{source.x1, source.y1, source.x2, source.y2};
  const BARS::Rect dst{dest.x1, dest.y1, dest.x2, dest.y2};
  const float epsilon = 8.0f * std::numeric_limits<float>::epsilon() * view.Height();
  const auto known = [](const BARS::Bar& b)
  {
    return b.height > 0 && (b.rows ? b.how != nullptr : b.fillsEdge);
  };
  const bool top = known(upper);
  const bool bottom = known(lower);
  // Use the original destination, even when larger than the view. A zoomed
  // picture cropped by the screen does not provide evidence of a black bar.
  return {top ? BARS::PictureTop(src, dst, dst, upper) : dest.y1,
          bottom ? BARS::PictureBottom(src, dst, dst, lower) : dest.y2,
          epsilon, top, bottom, dest.y1 > view.y1, dest.y2 < view.y2};
}

// A run between two fixed groups cannot cross either of them. Solve one run
// at a time in authored order. If the required heights cannot fit, leave it
// alone. Never resize, split or discard a group to satisfy a position request.
template<typename Group, typename Shift>
void PositionSelected(std::span<const Group> groups,
                      SUBTITLES::BARS::Span view,
                      SUBTITLES::BARS::Span preferred,
                      const SBitmapAnchors& anchors,
                      const Shift& shift)
{
  for (size_t i = 0; i < groups.size();)
  {
    if (!groups[i].selected)
    {
      ++i;
      continue;
    }

    const size_t first = i;
    float height = 0.0f;
    while (i < groups.size() && groups[i].selected)
      height += groups[i++].rect.Height();

    float low = first ? std::max(view.y1, groups[first - 1].rect.y2) : view.y1;
    float high = i < groups.size() ? std::min(view.y2, groups[i].rect.y1) : view.y2;
    if (high - low < height)
      continue;
    if (std::min(high, preferred.y2) - std::max(low, preferred.y1) >= height)
    {
      low = std::max(low, preferred.y1);
      high = std::min(high, preferred.y2);
    }

    const bool before = first && low == groups[first - 1].rect.y2;
    const bool after = i < groups.size() && high == groups[i].rect.y1;
    const float gaps = static_cast<float>(i - first - 1 + before + after);
    const float gap = gaps > 0 ? std::min(anchors.topGap, (high - low - height) / gaps) : 0.0f;
    if (before)
      low += gap;
    if (after)
      high -= gap;

    SBitmapAnchors run{std::clamp(anchors.top, low, std::max(low, high)),
                       std::clamp(anchors.bottom, low, std::max(low, high)), gap, gap};
    const auto chosen = groups.subspan(first, i - first);
    FitBitmapStacks(chosen, {low, high}, {low, high}, run);

    float top = run.top;
    for (const Group& g : chosen)
    {
      if (g.toTop)
      {
        shift(g, top - g.rect.y1);
        top += g.rect.Height() + run.topGap;
      }
    }
    float bottom = run.bottom;
    for (size_t n = i; n-- > first;)
    {
      const Group& g = groups[n];
      if (!g.toTop)
      {
        shift(g, bottom - g.rect.y2);
        bottom -= g.rect.Height() + run.bottomGap;
      }
    }
  }
}

// A complete stack either fits beside its picture edge or keeps the placement
// already resolved by the normal subtitle controls. Never move a fixed title,
// exchange lines or squeeze text to make the request fit.
template<typename Group, typename Shift>
void AnchorBitmapStacks(std::span<Group> groups,
                        SUBTITLES::BARS::Span view,
                        const SBitmapArea& area,
                        bool outside,
                        float margin,
                        float userMove,
                        float gap,
                        const Shift& shift)
{
  if (!(view.y1 < view.y2 && area.first < area.last))
    return;
  if (!outside && (!area.topKnown || !area.bottomKnown))
    return;

  for (size_t i = 0; i < groups.size();)
  {
    if (!groups[i].selected)
    {
      ++i;
      continue;
    }
    const size_t first = i;
    const bool top = groups[i].toTop;
    float height = 0.0f;
    while (i < groups.size() && groups[i].selected && groups[i].toTop == top)
      height += groups[i++].rect.Height();
    height += gap * static_cast<float>(i - first - 1);

    if (outside && !(top ? area.topKnown || area.upperSpace : area.bottomKnown || area.lowerSpace))
      continue;

    float low = first ? std::max(view.y1, groups[first - 1].rect.y2) : view.y1;
    float high = i < groups.size() ? std::min(view.y2, groups[i].rect.y1) : view.y2;
    if (outside && top)
      high = std::min(high, area.first);
    else if (outside)
      low = std::max(low, area.last);
    else
    {
      low = std::max(low, area.first);
      high = std::min(high, area.last);
    }

    const float start = top ? area.first + (outside ? -margin - height : margin)
                            : area.last + (outside ? margin : -margin - height) + userMove;
    if (!(start >= low && start + height <= high))
      continue;

    float y = start;
    for (auto& group : groups.subspan(first, i - first))
    {
      const float delta = shift(group, y - group.rect.y1);
      group.rect.y1 += delta;
      group.rect.y2 += delta;
      y = group.rect.y2 + gap;
    }
  }
}
/*!
 * \brief Hades: where the skin says that its controls begin (SubtitleLift.h), on the thread of the interface
 */
std::optional<float> ControlsTop()
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  if (!gui)
    return std::nullopt;
  CGUIInfoManager& info = gui->GetInfoManager();
  // (asked by its name each time: a skin that is loaded again numbers its variables anew, each where it is first used)
  int variable = info.TranslateSkinVariableString(SUBTITLES::LIFT::VARIABLE, INFO::DEFAULT_CONTEXT);
  if (const auto skin = variable == 0 ? gui->GetSkinInfo() : nullptr)
    variable = info.RegisterSkinVariableString(
        skin->CreateSkinVariable(SUBTITLES::LIFT::VARIABLE, INFO::DEFAULT_CONTEXT));
  if (variable == 0)
    return std::nullopt;
  const std::string said = info.GetLabel(variable, INFO::DEFAULT_CONTEXT);
  if (said.empty())
    return std::nullopt;
  const CGUIWindow* home = gui->GetWindowManager().GetWindow(WINDOW_HOME);
  return SUBTITLES::LIFT::TopOf(
      said, home ? static_cast<int>(home->GetProperty("hades.osd.inset").asInteger()) : 0);
}
/*!
 * \brief Hades: whether the pages of the player information are open, which cover the picture but for the line of the
 *        time: a subtitle would be seen through it, in part
 */
bool PagesOverVideo()
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  return gui && gui->GetWindowManager().IsWindowVisible(CGUIDialogPlayerProcessInfo::WindowOfHades());
}
} // unnamed namespace

void OVERLAY::MarkDirty()
{
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
}

unsigned int CRenderer::m_textureid = 1;

CRenderer::CRenderer()
{
  CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->RegisterObserver(this);
}

CRenderer::~CRenderer()
{
  CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->UnregisterObserver(this);
  Flush();
}

void CRenderer::AddOverlay(std::shared_ptr<CDVDOverlay> o, double pts, int index)
{
  std::unique_lock lock(m_section);

  SElement   e;
  e.pts = pts;
  e.overlay_dvd = std::move(o);
  m_buffers[index].push_back(e);
}

bool CRenderer::SetOverlays(
    int index, const std::vector<std::pair<std::shared_ptr<CDVDOverlay>, double>>& overlays)
{
  std::unique_lock lock(m_section);
  if (index < 0 || index >= NUM_BUFFERS)
    return false;

  std::vector<SElement>& buffer{m_buffers[index]};
  if (std::equal(buffer.begin(), buffer.end(), overlays.begin(), overlays.end(),
                 [](const SElement& e, const std::pair<std::shared_ptr<CDVDOverlay>, double>& o)
                 { return e.overlay_dvd == o.first && e.pts == o.second; }))
    return false;

  Release(buffer);
  for (const auto& [overlay, pts] : overlays)
  {
    SElement e;
    e.pts = pts;
    e.overlay_dvd = overlay;
    buffer.push_back(e);
  }
  return true;
}

bool CRenderer::SetNoPicture(const std::shared_ptr<CDVDOverlay>& group)
{
  std::unique_lock lock(m_section);
  if (group == m_noPictureGroup)
    return false;

  m_noPictureGroup = group;
  Release(m_buffers[NO_PICTURE]);
  if (group && group->IsOverlayType(DVDOVERLAY_TYPE_GROUP))
  {
    for (const std::shared_ptr<CDVDOverlay>& o : static_cast<CDVDOverlayGroup&>(*group).m_overlays)
    {
      SElement e;
      e.pts = 0;
      e.overlay_dvd = o;
      m_buffers[NO_PICTURE].push_back(e);
    }
  }
  return true;
}

void CRenderer::Release(std::vector<SElement>& list)
{
  list.clear();
}

void CRenderer::UnInit()
{
  // Hades: a move of subtitles kept (subtitles.hadeskeepposition) is saved with the settings, as the calibration is
  bool saveKept{false};
  {
    std::unique_lock lock(m_section);
    saveKept = m_keptPosition.TakeSave();
  }
  if (m_saveSubtitlePosition)
  {
    m_saveSubtitlePosition = false;
    CDisplaySettings::GetInstance().UpdateCalibrations();
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save();
  }
  else if (saveKept)
    CServiceBroker::GetSettingsComponent()->GetSettings()->Save();

  Flush();
  m_pipPainter.reset(); // (Hades)
}

void CRenderer::Flush()
{
  std::unique_lock lock(m_section);

  for(std::vector<SElement>& buffer : m_buffers)
    Release(buffer);
  m_noPictureGroup.reset();

  Reset();
}

void CRenderer::Reset()
{
  ReleaseCache();
  m_bitmapTallestContent = 0.0f;
  m_bitmapSubtitleStream = 0;
  m_subtitlePosition = 0;
  m_subtitlePosResInfo = -1;
  m_keptPosition.Clear(); // (Hades)
}

void CRenderer::Release(int idx)
{
  std::unique_lock lock(m_section);
  Release(m_buffers[idx]);
}

void CRenderer::ReleaseCache()
{
  m_textureCache.clear();
  m_textureid++;
}

void CRenderer::ReleaseUnused()
{
  for (auto it = m_textureCache.begin(); it != m_textureCache.end(); )
  {
    bool found = false;
    for (auto& buffer : m_buffers)
    {
      for (auto& dvdoverlay : buffer)
      {
        if (dvdoverlay.overlay_dvd && dvdoverlay.overlay_dvd->m_textureid == it->first)
        {
          found = true;
          break;
        }
      }
      if (found)
        break;
    }
    if (!found)
    {
      it = m_textureCache.erase(it);
    }
    else
      ++it;
  }
}

void CRenderer::Render(int idx, float depth)
{
  std::unique_lock lock(m_section);

  for (auto& item : ResolveRenderItems(idx, false))
  {
    if (!item.covered)
      item.overlay->Render(item.state);
  }

  ReleaseUnused();
}

// drawn onto the back buffer right after the video, bypassing the GUI
// FBO's sRGB->HDR conversion
std::optional<CRect> CRenderer::RenderHDROverlays(int idx)
{
  if (!CServiceBroker::GetWinSystem()->IsHdrComposite())
    return std::nullopt;

  std::unique_lock lock(m_section);

  // Hades: the rectangle of the quads drawn, whole (not their content insets), for the level 5 block of
  // a native Dolby Vision frame presented a frame ahead (CWinSystemGbmGLESContext::DVCoverBox()); a
  // subtitle above the controls of the player with its own place, so that the bars do not follow them
  std::optional<CRect> drawn;
  for (auto& item : ResolveRenderItems(idx, true))
  {
    if (!item.covered)
      item.overlay->Render(item.state);
    const SRenderState& s = item.state;
    const bool centred = item.overlay->m_pos == COverlay::POSITION_RELATIVE;
    const CRect quad(centred ? s.x - s.width * 0.5f : s.x, centred ? s.y - s.height * 0.5f : s.y,
                     (centred ? s.x - s.width * 0.5f : s.x) + s.width,
                     (centred ? s.y - s.height * 0.5f : s.y) + s.height + item.lifted);
    if (quad.IsEmpty())
      continue;
    if (drawn)
      drawn->Union(quad);
    else
      drawn = quad;
  }

  ReleaseUnused();
  return drawn;
}

std::vector<CRenderer::SRenderItem> CRenderer::ResolveRenderItems(int idx, bool hdrOverlays)
{
  // during HDR composite the m_isHDROverlay overlays render via
  // RenderHDROverlays instead
  const bool hdrComposite = CServiceBroker::GetWinSystem()->IsHdrComposite();
  const RenderStereoView stereoView =
      CServiceBroker::GetWinSystem()->GetGfxContext().GetStereoView();

  std::vector<SRenderItem> items;
  items.reserve(m_buffers[idx].size());

  for (auto& e : m_buffers[idx])
  {
    if (!e.overlay_dvd)
      continue;

    std::shared_ptr<COverlay> o = Convert(e);
    if (!o || (hdrComposite && o->m_isHDROverlay) != hdrOverlays)
      continue;

    if (!KODI::VIDEO::SUBTITLES::ShouldRenderStereoOverlay(e.overlay_dvd->m_stereoView, stereoView,
                                                           m_stereomode))
      continue;

    auto& item = items.emplace_back();
    GetRenderState(o.get(), item.state);
    item.covered = m_covered && (o->m_isBitmapSubtitle ||
                                 e.overlay_dvd->IsOverlayType(DVDOVERLAY_TYPE_TEXT) ||
                                 e.overlay_dvd->IsOverlayType(DVDOVERLAY_TYPE_SSA));
    item.overlay = std::move(o);
  }

  // No layout work for images without text or when the authored position is final.
  const bool bars = BarsApply();
  if (!items.empty() && (m_bitmapPosition || m_bitmapsInView || bars) && IsLineOfText())
    RepositionBitmapSubtitles(items, bars);

  if (!m_lift.Idle())
    LiftSubtitles(items);

  // Hades: where the subtitles are, for the depth measured around them (the place drawn for the
  // left eye, or for the one picture: the right eye's is the same, shifted by the depth)
  if (stereoView != RenderStereoView::RIGHT)
  {
    CRect area{};
    for (const auto& item : items)
    {
      if (!item.overlay->m_isDiscMenu && !item.overlay->m_isDiscPip)
        area.Union(GetContentRect(*item.overlay, item.state));
    }
    if (!area.IsEmpty())
      m_subtitleArea = area;
  }

  return items;
}

void CRenderer::LiftSubtitles(std::vector<SRenderItem>& items) const
{
  // (the text has it in its picture: ConvertLibass())
  std::vector<std::pair<float, float>> drawn;
  for (const SRenderItem& item : items)
  {
    if (item.overlay->m_isBitmapSubtitle)
    {
      const CRect area = GetContentRect(*item.overlay, item.state);
      drawn.emplace_back(area.y1, area.y2);
    }
  }
  const SUBTITLES::LIFT::Move move = m_lift.Of(std::move(drawn), m_rv.y1, m_rv.y2);
  if (move.up <= 0.0f)
    return;
  for (SRenderItem& item : items)
  {
    if (item.overlay->m_isBitmapSubtitle &&
        GetContentRect(*item.overlay, item.state).y1 >= move.from)
    {
      item.state.y -= move.up;
      item.lifted = move.up;
    }
  }
}

void CRenderer::GetRenderState(COverlay* o, SRenderState& state) const
{
  state.x = o->m_x;
  state.y = o->m_y;
  state.width = o->m_width;
  state.height = o->m_height;

  COverlay::EPosition pos = o->m_pos;
  COverlay::EAlign align = o->m_align;

  if (pos == COverlay::POSITION_RELATIVE)
  {
    float scale_x = 1.0;
    float scale_y = 1.0;
    float scale_w = 1.0;
    float scale_h = 1.0;

    if (align == COverlay::ALIGN_SCREEN || align == COverlay::ALIGN_SUBTITLE)
    {
      scale_x = m_rv.Width();
      scale_y = m_rv.Height();
      scale_w = scale_x;
      scale_h = scale_y;
    }
    else if (align == COverlay::ALIGN_SCREEN_AR)
    {
      // Align to screen by keeping aspect ratio to fit into the screen area
      float source_width = o->m_source_width > 0 ? o->m_source_width : m_rs.Width();
      float source_height = o->m_source_height > 0 ? o->m_source_height : m_rs.Height();
      // Hades: ... as the screen is shown: the pixels of each eye of a 3D output are shown twice as
      // wide side by side, twice as tall top and bottom (OverlayShape.h)
      const ScreenArScale fit = FitShownScale(
          m_rv.Width(), m_rv.Height(), source_width, source_height,
          CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo().fPixelRatio);
      scale_x = m_rv.Width();
      scale_y = m_rv.Height();
      scale_w = fit.width;
      scale_h = fit.height;
    }
    else if (align == COverlay::ALIGN_VIDEO)
    {
      scale_x = m_rs.Width();
      scale_y = m_rs.Height();
      scale_w = scale_x;
      scale_h = scale_y;
    }

    state.x *= scale_x;
    state.y *= scale_y;
    state.width *= scale_w;
    state.height *= scale_h;

    pos = COverlay::POSITION_ABSOLUTE;
  }

  if (pos == COverlay::POSITION_ABSOLUTE)
  {
    if (align == COverlay::ALIGN_SCREEN || align == COverlay::ALIGN_SCREEN_AR ||
        align == COverlay::ALIGN_SUBTITLE)
    {
      if (align == COverlay::ALIGN_SUBTITLE)
      {
        RESOLUTION_INFO resInfo = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();
        state.x += m_rv.x1 + m_rv.Width() * 0.5f;
        state.y += m_rv.y1 + (resInfo.iSubtitles - resInfo.Overscan.top);
      }
      else
      {
        state.x += m_rv.x1;
        state.y += m_rv.y1;
      }
    }
    else if (align == COverlay::ALIGN_VIDEO)
    {
      float scale_x = m_rd.Width() / m_rs.Width();
      float scale_y = m_rd.Height() / m_rs.Height();

      // Hades: placed in the whole coded picture, of which the renderer draws the part that the
      // file says is shown (SetContainerCrop())
      if (o->m_pos == COverlay::POSITION_ABSOLUTE)
      {
        state.x -= static_cast<float>(m_crop.left);
        state.y -= static_cast<float>(m_crop.top);
      }

      state.x *= scale_x;
      state.y *= scale_y;
      state.width *= scale_x;
      state.height *= scale_y;

      state.x += m_rd.x1;
      state.y += m_rd.y1;
    }
  }

  // Once a graphic exceeds the line limit, no subsequent height can
  // restore text placement until the stream changes.
  if (o->m_isBitmapSubtitle &&
      (m_bitmapSubtitleStream != o->m_subtitleStream || m_bitmapTallestContent <= 1.0f / 3.0f))
    NoteBitmapContentHeight(*o, GetContentRect(*o, state).Height());

  if (o->m_isBitmapSubtitle && m_bitmapZoomPerc != 100 && IsLineOfText())
  {
    const float zoom = static_cast<float>(m_bitmapZoomPerc) / 100.0f;
    const CRect before = GetContentRect(*o, state);
    const bool lowerHalf = before.y1 + before.Height() * 0.5f > m_rv.y1 + m_rv.Height() * 0.5f;

    state.width *= zoom;
    state.height *= zoom;

    // Centre the content and pin the edge it is read against, so resizing
    // does not move the text off its line
    const CRect after = GetContentRect(*o, state);
    state.x += before.x1 + before.Width() * 0.5f - (after.x1 + after.Width() * 0.5f);
    state.y += lowerHalf ? before.y2 - after.y2 : before.y1 - after.y1;
  }

  // Hades: (the window of a disc's commentary is in the plane of the film)
  if (!o->m_isDiscPip)
    state.x += SubtitleDepth(*o);
  else if (m_bitmapsInView)
  {
    // (3.0) ... and whole on the screen where the picture reaches beyond it: its place is one of the coded picture, bars and
    // all
    state.x += ACTIVEAREA::KeptInViewOffset(state.x, state.x + state.width, m_rv.x1, m_rv.x2);
    state.y += ACTIVEAREA::KeptInViewOffset(state.y, state.y + state.height, m_rv.y1, m_rv.y2);
  }
  // Hades: ... and everything goes where the picture of this eye was moved, for the depth of the whole of it
  if (m_pictureDepth != 0.0f)
  {
    CGraphicContext& gfx{CServiceBroker::GetWinSystem()->GetGfxContext()};
    state.x += KODI::STEREODEPTH::EyeMove(gfx.GetStereoMode(), gfx.GetStereoView(), m_pictureDepth,
                                          m_rd.Width());
  }
}

float CRenderer::SubtitleDepth(const COverlay& o) const
{
  // The setting is what places a subtitle the title says nothing about - an external file,
  // a 2D disc, a stream that carries no depth of its own.
  //
  // Hades: and a disc's menu (its interactive graphics, or what BD-J draws), which the setting
  // placed before the disc's depth was read. The offset sequence a disc gives its interactive
  // graphics is a sequence of their own, named by a part of the playlist's stereoscopic table
  // whose layout is not public (neither libbluray nor tsMuxer reads it), so it is not read; the
  // one of the subtitles is not lent to them.
  //
  // Hades: where the disc gives the subtitles no depth (a 3D video of another kind, a disc's
  // stream that follows no offset sequence), the one measured from the picture, where it is
  // measured (CStereoDepthMeter); the disc's offsets come first, and its menus keep the setting.
  if (o.m_isDiscMenu || (!m_subtitlePlaneOffset && !m_measuredDepth))
    return static_cast<float>(GetStereoscopicDepth());

  if (m_subtitlePlaneOffset && (*m_subtitlePlaneOffset == 0 || m_rs.Width() <= 0.0f))
    return 0.0f;

  // Hades: no depth where the video is shown as one picture, as GetStereoscopicDepth() has it
  // for the setting: without 3D output, and in the mono view of a 3D video, which draws the left
  // eye's view alone (CApplication::Render()) and would otherwise shift the subtitle by that
  // eye's offset on a flat picture.
  CGraphicContext& context{CServiceBroker::GetWinSystem()->GetGfxContext()};
  const RenderStereoMode mode{context.GetStereoMode()};
  const RenderStereoView view{context.GetStereoView()};
  if (view == RenderStereoView::OFF || mode == RenderStereoMode::MONO ||
      mode == RenderStereoMode::OFF)
    return 0.0f;

  const float sign{view == RenderStereoView::LEFT ? 1.0f : -1.0f};

  // Hades: a depth measured is a disparity between the eyes, a share of the picture as drawn:
  // half of it to each eye
  if (!m_subtitlePlaneOffset)
    return sign * 0.5f * *m_measuredDepth * m_rd.Width();

  // The plane is drawn over the video and the offset is in the video's pixels, so the two
  // scale alike. Shifting the left eye's copy right and the right eye's left is what puts
  // the subtitle in front of the screen.
  const float scale{m_rd.Width() / m_rs.Width()};

  return sign * static_cast<float>(*m_subtitlePlaneOffset) * scale;
}

CRenderer::SubtitleEvent CRenderer::GetSubtitleEvent() const
{
  std::unique_lock lock(m_section);
  return {m_subtitleVisible, m_subtitleEventCount, m_subtitleArea};
}

void CRenderer::NoteBitmapContentHeight(const COverlay& o, float height) const
{
  if (o.m_subtitleStream != m_bitmapSubtitleStream)
  {
    m_bitmapSubtitleStream = o.m_subtitleStream;
    m_bitmapTallestContent = 0.0f;
  }

  // Not clipped to the view: video zoom scales the content with m_rd
  const float videoHeight = m_rd.Height() > 0.0f ? m_rd.Height() : m_rv.Height();
  if (videoHeight > 0.0f)
    m_bitmapTallestContent = std::max(m_bitmapTallestContent, height / videoHeight);
}

bool CRenderer::IsLineOfText() const
{
  // A disc that composes its subtitles into one growing bitmap crosses this test
  // mid-presentation, so the tallest content seen in the stream decides.
  return m_bitmapTallestContent > 0.0f && m_bitmapTallestContent <= 1.0f / 3.0f;
}

CRect CRenderer::GetContentRect(const COverlay& o, const SRenderState& state)
{
  // POSITION_RELATIVE places the quad by its centre, everything else by its top left
  const float x1 = o.m_pos == COverlay::POSITION_RELATIVE ? state.x - state.width * 0.5f : state.x;
  const float y1 = o.m_pos == COverlay::POSITION_RELATIVE ? state.y - state.height * 0.5f : state.y;

  return {x1 + o.m_contentInset.left * state.width, y1 + o.m_contentInset.top * state.height,
          x1 + state.width - o.m_contentInset.right * state.width,
          y1 + state.height - o.m_contentInset.bottom * state.height};
}

void CRenderer::RepositionBitmapSubtitles(std::vector<SRenderItem>& items, bool bars) const
{
  // Keep the common case of a few bitmaps local, like the groups below.
  struct Bitmap
  {
    size_t index;
    SBitmapRows rows;
  };
  std::array<Bitmap, 4> localSubs;
  std::vector<Bitmap> moreSubs;
  std::span<Bitmap> subs{localSubs};
  size_t used = 0;
  for (size_t i = 0; i < items.size(); ++i)
  {
    const COverlay& o = *items[i].overlay;
    if (!o.m_isBitmapSubtitle)
      continue;
    if (used == subs.size())
    {
      size_t total = used + 1;
      for (size_t n = i + 1; n < items.size(); ++n)
        total += items[n].overlay->m_isBitmapSubtitle;
      moreSubs.resize(total);
      std::copy(subs.begin(), subs.end(), moreSubs.begin());
      subs = moreSubs;
    }
    const CRect rect = GetContentRect(o, items[i].state);
    subs[used++] = {i, {rect.y1, rect.y2}};
  }

  if (used == 0)
    return;
  subs = subs.first(used);

  if (used == 2 && subs[0].rows.y1 > subs[1].rows.y1)
    std::swap(subs[0], subs[1]);
  else if (used > 2)
    std::sort(subs.begin(), subs.end(),
              [](const auto& a, const auto& b) { return a.rows.y1 < b.rows.y1; });

  // m_rd reaches outside the screen when the video is zoomed
  CRect picture{m_rd};
  picture.Intersect(m_rv);
  if (picture.Height() <= 0.0f)
    picture = m_rv;

  // Group only objects close enough to be one block of text, so a translated
  // sign is not dragged along with the dialogue
  const float groupGap = picture.Height() * 0.15f;
  const float pictureMiddle = picture.y1 + picture.Height() * 0.5f;

  const RESOLUTION_INFO resInfo = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();

  // BOTTOM/TOP_INSIDE measure from the picture, as CDVDSubtitlesLibass does
  // for text subtitles via MarginsMode::INSIDE_VIDEO
  const bool insideVideo = m_subtitleAlign == SUBTITLES::Align::BOTTOM_INSIDE ||
                           m_subtitleAlign == SUBTITLES::Align::TOP_INSIDE;
  const bool topPosition = m_subtitleAlign == SUBTITLES::Align::TOP_INSIDE ||
                           m_subtitleAlign == SUBTITLES::Align::TOP_OUTSIDE;
  const CRect& edges = insideVideo ? picture : m_rv;

  // m_subtitlePosition is the libass baseline in view coordinates with the
  // margin already subtracted, so Align::MANUAL calibration is honoured
  float bottomTarget =
      insideVideo ? edges.y2 - static_cast<float>(m_subtitleVerticalMargin)
                  : m_rv.y1 + static_cast<float>(m_subtitlePosition - resInfo.Overscan.top);
  const float topTarget = edges.y1 + static_cast<float>(m_subtitleVerticalMargin);

  struct SGroup
  {
    size_t first;
    size_t last;
    SBitmapRows rect;
    bool toTop;
    bool selected;
  };
  // One group per bitmap at most. A sign and a few lines need no heap storage here.
  std::array<SGroup, 4> local;
  std::vector<SGroup> extra;
  std::span<SGroup> slots{local};
  if (subs.size() > slots.size())
  {
    extra.resize(subs.size());
    slots = extra;
  }
  size_t count = 0;
  std::optional<SUBTITLES::BARS::Span> middle;
  size_t aboveMiddle = 0;

  for (size_t first = 0; first < subs.size();)
  {
    size_t last = first;
    SBitmapRows group = subs[first].rows;
    while (last + 1 < subs.size() && subs[last + 1].rows.y1 <= group.y2 + groupGap)
    {
      ++last;
      group.y1 = std::min(group.y1, subs[last].rows.y1);
      group.y2 = std::max(group.y2, subs[last].rows.y2);
    }

    const bool lowerHalf = group.y1 + group.Height() * 0.5f > pictureMiddle;
    const bool straddles = group.y1 < pictureMiddle && group.y2 > pictureMiddle;

    // A cue the disc put at the top stays there, clear of whatever it avoids at the bottom
    if (!straddles)
      slots[count++] = {first, last, group, topPosition || !lowerHalf, false};
    else
    {
      // The groups are sorted and disjoint. At most one crosses the middle and stays put.
      middle = {group.y1, group.y2};
      aboveMiddle = count;
    }

    first = last + 1;
  }
  const auto groups = slots.first(count);
  const std::span<const SGroup> all{groups};
  const float stackGap = picture.Height() * 0.02f;
  float clearGap = stackGap;

  namespace BARS = SUBTITLES::BARS;
  BARS::Span active{m_rv.y1, m_rv.y2};
  if (bars && m_barsInPicture && !groups.empty())
  {
    const BARS::Rect source{m_rs.x1, m_rs.y1, m_rs.x2, m_rs.y2};
    const BARS::Rect dest{m_rd.x1, m_rd.y1, m_rd.x2, m_rd.y2};
    const BARS::Rect view{m_rv.x1, m_rv.y1, m_rv.x2, m_rv.y2};
    active = {BARS::PictureTop(source, dest, view, m_barsTop),
              BARS::PictureBottom(source, dest, view, m_bars)};
  }

  // The two optional conditions apply only to the normal position. Keep the
  // independent bar and visibility requests even for a group left in place.
  const bool filtered = m_bitmapPosition && m_bitmapWhen != 0;
  const bool atEdge = m_bitmapPosition && (m_bitmapEdge == 1 || m_bitmapEdge == 2) &&
                      !m_barsOn && m_subtitleAlign != SUBTITLES::Align::MANUAL;
  SBitmapArea area;
  if ((filtered || atEdge) && !m_barsMenu && (m_stereomode.empty() || m_stereomode == "mono"))
  {
    const auto rule = BARS::BitmapRuleOf(m_bitmapPosition, m_bitmapWhen);
    area = BitmapArea(m_rs, m_rd, m_rv, m_barsTop, m_bars);
    for (auto& g : groups)
      g.selected = !filtered || area.Select(rule, g.rect);
  }

  // Hades: subtitles in the black bars (SubtitleBars.h): the lowest group of lines bound for the
  // bottom goes into the room under the picture where it fits there with the gaps, its bottom where
  // the bottom of two lines goes (the tallest group placed so far is the room of two lines); a group
  // that does not fit stays as the rest of this function places it
  size_t inBar = groups.size();
  float topBelow = -1.0f; // (Hades: the top of the place under the bar above the picture, where there is one)
  if (bars)
  {
    for (size_t i = groups.size(); i-- > 0;)
    {
      if (groups[i].toTop)
        continue;
      SGroup& g = groups[i];
      const float gap = SUBTITLES::BARS::GapOf(m_rv.Height());
      // (Hades: or inside the picture, just above the bar, where it reaches into it, by the margin from the
      // bars: subtitles.hadesbars, subtitles.hadesbarsmargin)
      const SUBTITLES::BARS::Place place = BarsPlace(g.rect.Height(), "picture", BarsPictureMargin());
      // With bitmap positioning on, the stack can move a line into the bar even if the disc
      // placed it inside the picture. Check that destination as well as the original bounds.
      if (m_bitmapPosition && place.above && bottomTarget > place.pictureBottom)
        bottomTarget = place.blockBottom;
      float bottom =
          m_barsInPicture ? SUBTITLES::BARS::GroupBottomAbove(place, g.rect.y2)
                          : SUBTITLES::BARS::GroupBottom(place, g.rect.Height(), m_barsTallest, gap);
      if (bottom >= 0.0f)
      {
        // With authored positions, raising the lowest group can push others into the top
        // bar or across a stationary title. Reserve room for them before clearing the line.
        if ((!m_bitmapPosition || filtered) && place.above)
        {
          const float firstRow = middle ? middle->y2 : m_rv.y1;
          SBitmapAnchors room{firstRow, bottom, stackGap, stackGap};
          FitBitmapStacks(all.subspan(aboveMiddle), {firstRow, m_rv.y2}, active, room, true);
          bottom = room.bottom;
          clearGap = room.bottomGap;
        }
        m_barsTallest = std::max(m_barsTallest, g.rect.Height());
        const float offset = bottom - g.rect.y2;
        for (size_t k = g.first; k <= g.last; ++k)
          items[subs[k].index].state.y += offset;
        g.rect.y1 += offset;
        g.rect.y2 += offset;
        inBar = i;
        // (Hades: raised inside the picture where nothing is stacked: the groups above that it would
        // now cover go up as much as clears them, ClearAbove(); with the position of picture
        // subtitles on, the stacking below does it)
        if (offset < 0.0f && (!m_bitmapPosition || filtered) && i > 0)
        {
          std::vector<SUBTITLES::BARS::Span> above;
          for (size_t n = 0; n < i; ++n)
            above.push_back({groups[n].rect.y1, groups[n].rect.y2});
          const std::vector<float> clear = SUBTITLES::BARS::ClearAbove(
              above, g.rect.y1, clearGap, m_rv.y1);
          for (size_t n = 0; n < i; ++n)
          {
            if (clear[n] == 0.0f)
              continue;
            SGroup& up = groups[n];
            for (size_t k = up.first; k <= up.last; ++k)
              items[subs[k].index].state.y += clear[n];
            up.rect.y1 += clear[n];
            up.rect.y2 += clear[n];
          }
        }
      }
      break;
    }
    // Hades: ... and inside the picture, the highest group of lines, where the disc put it at the top,
    // goes just under the bar above the picture where it reaches into it, as the lowest goes just above
    // the bar under it (subtitles.hadesinpicture, PlaceBelow(); issue #40): no further than clears the
    // next group under it, which is not moved. With the position of picture subtitles on, the stacking
    // below starts there (topBelow).
    if (m_barsInPicture && !groups.empty() && groups.front().toTop)
    {
      SGroup& g = groups.front();
      const SUBTITLES::BARS::Place place = BarsPlaceTop(g.rect.Height(), BarsPictureMargin());
      if (place.below)
        topBelow = place.blockTop;
      const float next = groups.size() > 1 ? groups[1].rect.y1 : m_rv.y2;
      float offset = m_bitmapPosition && !filtered
                         ? 0.0f
                         : BARS::TopGroupOffset(place, g.rect.y1, g.rect.y2, next, clearGap);
      if (offset > 0.0f)
      {
        // A fixed title in the middle is not part of the stack. Leave the requested
        // position alone unless the sign would cross that title or the lower bar.
        const float limit = middle && aboveMiddle == 1 ? std::min(active.y2, middle->y1) : active.y2;
        if (g.rect.y2 + offset > limit)
        {
          const float spare = std::max(0.0f, limit - active.y1 - g.rect.Height());
          const float gap = std::min(BARS::GapOf(m_rv.Height()), spare * 0.5f);
          offset = std::max(0.0f, limit - gap - g.rect.y2);
        }
        for (size_t k = g.first; k <= g.last; ++k)
          items[subs[k].index].state.y += offset;
        g.rect.y1 += offset;
        g.rect.y2 += offset;
      }
    }
    if (!m_bitmapPosition && !m_bitmapsInView)
      return;
  }

  // Hades: kept on the screen only (the zoom to the active area draws the picture's bars beyond
  // it, ActiveAreaZoom.h): a line of text that reaches beyond the screen is moved back onto it, no
  // further; one that is on it stays where the disc put it, and one taller than the screen as it is
  if (!m_bitmapPosition || (filtered && m_bitmapsInView))
  {
    for (size_t n = 0; n < groups.size(); ++n)
    {
      if (n == inBar)
        continue;
      SGroup& g = groups[n];
      const float offset = ACTIVEAREA::KeptInViewOffset(g.rect.y1, g.rect.y2, m_rv.y1, m_rv.y2);
      for (size_t i = g.first; i <= g.last; ++i)
        items[subs[i].index].state.y += offset;
      if (filtered)
      {
        g.rect.y1 += offset;
        g.rect.y2 += offset;
      }
    }
    if (!filtered)
      return;
  }

  // Blocks bound for the same edge are stacked in authored order rather than overlaid
  const auto shift = [&](const SGroup& g, float offset)
  {
    // Combined video and subtitle zoom can make a block taller than the visible band.
    // Keep as much in view as possible, favoring the edge the user chose.
    const auto [low, high] = std::minmax({m_rv.y1 - g.rect.y1, m_rv.y2 - g.rect.y2});
    offset = std::clamp(offset, low, high);
    for (size_t i = g.first; i <= g.last; ++i)
      items[subs[i].index].state.y += offset;
    return offset;
  };

  // An explicit black-bar request and manual calibration have their own
  // anchors. Resolve the ordinary stacks first, to keep their exact fallback.
  const auto applyEdge = [&]
  {
    if (!atEdge)
      return;
    for (auto& g : groups)
    {
      const auto& item = items[subs[g.first].index];
      const float y = GetContentRect(*item.overlay, item.state).y1;
      g.rect = {y, y + g.rect.Height()};
    }

    // Keep a move made during playback, including one saved across movies.
    const float move = m_subtitleAlign == SUBTITLES::Align::BOTTOM_OUTSIDE
                           ? static_cast<float>(m_subtitlePosition - resInfo.Overscan.top -
                                                static_cast<int>(m_rv.Height()) + m_subtitleVerticalMargin)
                           : 0.0f;
    const float margin = std::max<float>(m_subtitleVerticalMargin, BARS::GapOf(m_rv.Height()));
    const auto anchor = [&](std::span<SGroup> stack, BARS::Span view)
    {
      AnchorBitmapStacks(stack, view, area, m_bitmapEdge == 2, margin, move, stackGap, shift);
    };
    if (middle)
    {
      anchor(groups.first(aboveMiddle), {m_rv.y1, std::min(middle->y1, m_rv.y2)});
      anchor(groups.subspan(aboveMiddle), {std::max(middle->y2, m_rv.y1), m_rv.y2});
    }
    else
      anchor(groups, {m_rv.y1, m_rv.y2});
  };

  // (Hades: under the bar above the picture, subtitles inside the picture)
  const float upper = topBelow >= 0.0f ? std::max(topTarget, topBelow) : topTarget;
  const float lower = inBar < groups.size() ? groups[inBar].rect.y2 : bottomTarget;
  SBitmapAnchors layout{upper, lower, stackGap, stackGap};
  if (filtered)
  {
    // An explicit bar placement already owns that group. Unselected groups
    // and the stationary title in the middle bound the remaining runs.
    if (inBar < groups.size())
      groups[inBar].selected = false;
    if (middle)
    {
      PositionSelected(all.first(aboveMiddle), {m_rv.y1, std::min(middle->y1, m_rv.y2)},
                       active, layout, shift);
      PositionSelected(all.subspan(aboveMiddle), {std::max(middle->y2, m_rv.y1), m_rv.y2},
                       active, layout, shift);
    }
    else
      PositionSelected(all, {m_rv.y1, m_rv.y2}, active, layout, shift);
    applyEdge();
    return;
  }
  if (active.y1 > m_rv.y1 || active.y2 < m_rv.y2)
  {
    if (middle)
    {
      FitBitmapStacks(all.first(aboveMiddle), {m_rv.y1, middle->y1}, active, layout);
      FitBitmapStacks(all.subspan(aboveMiddle), {middle->y2, m_rv.y2}, active, layout);
    }
    else
      FitBitmapStacks(all, {m_rv.y1, m_rv.y2}, active, layout);
    if (layout.bottom != lower || layout.bottomGap != stackGap)
      inBar = groups.size();
  }

  float nextTop = layout.top;
  for (const SGroup& g : groups)
  {
    if (g.toTop)
      nextTop = g.rect.y2 + shift(g, nextTop - g.rect.y1) + layout.topGap;
  }

  // (Hades: above a group placed in the room under the picture, where one is)
  float nextBottom =
      inBar < groups.size() ? groups[inBar].rect.y1 - layout.bottomGap : layout.bottom;
  for (size_t n = groups.size(); n-- > 0;)
  {
    const SGroup& g = groups[n];
    if (!g.toTop && n != inBar)
      nextBottom = g.rect.y1 + shift(g, nextBottom - g.rect.y2) - layout.bottomGap;
  }
  applyEdge();
}

bool CRenderer::HasVisibleOverlay(int idx) const
{
  std::unique_lock lock(m_section);
  if (idx < 0 || idx >= NUM_BUFFERS)
    return false;

  for (const auto& e : m_buffers[idx])
  {
    if (!e.overlay_dvd)
      continue;

    const CDVDOverlay& o = *e.overlay_dvd;
    // PGS/DVB and DVD SPU: ProcessOverlays inserts these into m_buffers
    // only at PTS values where the bitmap is on screen, so finding one
    // here means it is visible.
    if (o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE) || o.IsOverlayType(DVDOVERLAY_TYPE_SPU) ||
        o.IsOverlayType(DVDOVERLAY_TYPE_PIP))
      return true;

    // libass (TEXT/SSA): the container stays in m_buffers for the whole
    // video (iPTSStopTime=DVD_NOPTS_VALUE). Visibility means
    // ass_render_frame returned images for the current PTS, cached by
    // PrepareOverlays in e.renderedImages.
    if (o.IsOverlayType(DVDOVERLAY_TYPE_TEXT) || o.IsOverlayType(DVDOVERLAY_TYPE_SSA))
    {
      if (e.renderedImages != nullptr)
        return true;
    }
  }
  return false;
}

bool CRenderer::BarsApply() const
{
  // Hades: subtitles in the black bars (SubtitleBars.h): only at the bottom (Bottom of video or of
  // screen: not the user's own Manual place, nor the top), not for 3D (each eye has its place and
  // depth), not while a menu of a disc is shown
  return m_barsOn && !m_barsMenu &&
         (m_subtitleAlign == SUBTITLES::Align::BOTTOM_INSIDE ||
          m_subtitleAlign == SUBTITLES::Align::BOTTOM_OUTSIDE) &&
         (m_stereomode.empty() || m_stereomode == "mono") && m_rv.Height() > 0.0f;
}

SUBTITLES::BARS::Place CRenderer::BarsPlaceTop(float need, float margin) const
{
  namespace BARS = SUBTITLES::BARS;
  const BARS::Rect source{m_rs.x1, m_rs.y1, m_rs.x2, m_rs.y2};
  const BARS::Rect dest{m_rd.x1, m_rd.y1, m_rd.x2, m_rd.y2};
  const BARS::Rect view{m_rv.x1, m_rv.y1, m_rv.x2, m_rv.y2};
  BARS::Place place =
      BARS::PlaceBelow(source, dest, view, m_barsTop, need, margin, BARS::GapOf(m_rv.Height()));
  // A cropped film can have room for the bitmap but not the requested margin.
  if (!place.below && place.room > 0.0f)
  {
    const float end = BARS::PictureBottom(source, dest, view, m_bars);
    const float spare = end - place.pictureTop - need;
    if (spare >= 0.0f)
    {
      place.below = true;
      place.blockTop = end - need - std::min(BARS::GapOf(m_rv.Height()), spare * 0.5f);
      place.why = nullptr;
    }
  }
  // (a line in kodi.log where the bar above changes)
  if (m_barsTopSaid != m_barsTop.rows)
  {
    m_barsTopSaid = m_barsTop.rows;
    CLog::Log(LOGINFO,
              "Subtitles inside the picture: {}; a group of lines of a picture subtitle that the disc put at "
              "the top {}",
              m_barsTop.rows > 0
                  ? StringUtils::Format("the bar above the picture is {} of its {} rows ({})", m_barsTop.rows,
                                        m_barsTop.height, m_barsTop.how ? m_barsTop.how : "")
                  : std::string("no bar found above the picture (yet: a bright scene shows it)"),
              place.below ? "goes just under it where it reaches into it"
                          : StringUtils::Format("stays where the disc put it: {}", place.why ? place.why : ""));
  }
  return place;
}

SUBTITLES::BARS::Place CRenderer::BarsPlace(float need, const char* kind, float margin) const
{
  namespace BARS = SUBTITLES::BARS;
  const BARS::Rect source{m_rs.x1, m_rs.y1, m_rs.x2, m_rs.y2};
  const BARS::Rect dest{m_rd.x1, m_rd.y1, m_rd.x2, m_rd.y2};
  const BARS::Rect view{m_rv.x1, m_rv.y1, m_rv.x2, m_rv.y2};
  // (Hades: or inside the picture, just above the bar: subtitles.hadesinpicture)
  BARS::Place place =
      m_barsInPicture ? BARS::PlaceAbove(source, dest, view, m_bars, need, margin,
                                         BARS::GapOf(m_rv.Height()))
                      : BARS::PlaceIn(source, dest, view, m_bars, need, BARS::GapOf(m_rv.Height()));
  // As in BarsPlaceTop(), use the available margin for a bitmap. Text has its own layout.
  if (m_barsInPicture && !place.above && place.room > 0.0f && std::strcmp(kind, "picture") == 0)
  {
    const float first = BARS::PictureTop(source, dest, view, m_barsTop);
    const float spare = place.pictureBottom - first - need;
    if (spare >= 0.0f)
    {
      place.above = true;
      place.blockBottom = first + need + std::min(BARS::GapOf(m_rv.Height()), spare * 0.5f);
      place.why = nullptr;
    }
  }
  // (a line in kodi.log where what is done changes: the bar, the room, and whether it holds them;
  // compared field by field, nothing made at each frame)
  const long room = std::lround(place.room);
  const bool placed = place.inBar || place.above;
  if (!m_barsSaid.kind || std::strcmp(m_barsSaid.kind, kind) != 0 ||
      m_barsSaid.rows != m_bars.rows || m_barsSaid.height != m_bars.height ||
      m_barsSaid.room != room || m_barsSaid.inBar != placed)
  {
    m_barsSaid = {kind, m_bars.rows, m_bars.height, room, placed};
    if (m_barsInPicture)
      CLog::Log(LOGINFO,
                "Subtitles inside the picture: {}; {} {} go {}",
                m_bars.rows > 0
                    ? StringUtils::Format("the bar under the picture is {} of its {} rows ({})",
                                          m_bars.rows, m_bars.height, m_bars.how ? m_bars.how : "")
                    : std::string("no bar found inside the picture (yet: a bright scene shows it)"),
                std::string(kind) == "text" ? "two lines of" : "these lines of", kind,
                place.above ? StringUtils::Format("just above the bottom of the picture, {:.0f} px "
                                                  "above the bottom of the screen, so that nothing "
                                                  "is drawn over the bar",
                                                  m_rv.y2 - place.blockBottom)
                            : StringUtils::Format("where they are: {}", place.why ? place.why : ""));
    else if (m_bars.rows > 0)
      CLog::Log(
          LOGINFO,
          "Subtitles in the bars: the bar under the picture is {} of its {} rows ({}); the room "
          "under the picture on the screen is {:.0f} px, {} {} need {:.0f} px: {}",
          m_bars.rows, m_bars.height, m_bars.how ? m_bars.how : "", place.room,
          std::string(kind) == "text" ? "two lines of" : "these lines of", kind, need,
          place.inBar ? "they go into it" : place.why);
    else
      CLog::Log(
          LOGINFO,
          "Subtitles in the bars: no bar found inside the picture (yet: a bright scene shows it); "
          "the room under the picture on the screen is {:.0f} px, {} {} need {:.0f} px: {}",
          place.room, std::string(kind) == "text" ? "two lines of" : "these lines of", kind, need,
          place.inBar ? "they go into it"
          : place.why ? place.why
                      : "");
  }
  return place;
}

std::optional<double> CRenderer::BarsTextPosition(const CDVDOverlayLibass& overlay,
                                                  const SUBTITLES::STYLE::style& style) const
{
  // Hades: subtitles in the black bars (SubtitleBars.h): the text that Kodi styles itself (SubRip,
  // WebVTT and the like: an adapted subtitle); styled ASS subtitles keep the places of their author.
  // The bottom of the box of the lower line goes where the bottom of two lines goes, less its border
  // and shadow under it. libass puts the bottom of the box at the line position p (in % of the frame,
  // from its bottom margin to its top: ass_render.c) of y = sb (1 - p / 100), sb the bottom of the
  // frame less the vertical margin of the style (MarginV of ApplyStyle(), in units of a frame 720
  // high), the frame being the screen.
  namespace BARS = SUBTITLES::BARS;
  if (!BarsApply() || overlay.IsForcedMargins())
    return std::nullopt;
  const auto handler = overlay.GetLibassHandler();
  if (!handler || handler->GetSubtitleType() != ADAPTED)
    return std::nullopt;
  BARS::Border border = BARS::Border::OUTLINE_NO_SHADOW;
  if (style.borderStyle == SUBTITLES::STYLE::BorderType::OUTLINE)
    border = BARS::Border::OUTLINE;
  else if (style.borderStyle == SUBTITLES::STYLE::BorderType::BOX)
    border = BARS::Border::BOX;
  else if (style.borderStyle == SUBTITLES::STYLE::BorderType::SQUARE_BOX)
    border = BARS::Border::SQUARE_BOX;
  const float frame = m_rv.Height();
  const BARS::TextSize text = BARS::TextOf(static_cast<int>(style.fontSize), style.lineSpacing,
                                           style.fontBorderSize, style.shadowSize, border, frame);
  // (Hades: inside the picture, the margin from the bars above the bottom of the picture, as "Bottom of
  // video" leaves the vertical margin under a picture without bars: subtitles.hadesbars and, 2.0, its own
  // margin, subtitles.hadesbarsmargin, in the units of the vertical margin)
  const float margin = BARS::TextMarginOf(SUBTITLES::STYLE::VIEWPORT_HEIGHT,
                                          static_cast<double>(m_barsMarginPerc), frame);
  const BARS::Place place = BarsPlace(text.twoLines, "text", margin);
  if (!place.inBar && !place.above)
    return std::nullopt;
  const double bottom = static_cast<double>(place.blockBottom - text.below - m_rv.y1);
  const double sb =
      static_cast<double>(frame) * (1.0 - static_cast<double>(style.marginVertical) / 720.0);
  if (sb <= 0.0)
    return std::nullopt;
  return 100.0 * (1.0 - bottom / sb);
}

void CRenderer::SetVideoRect(CRect &source, CRect &dest, CRect &view)
{
  if (m_rv != view) // Screen resolution is changed
  {
    m_rv = view;
    OnViewChange();
  }
  m_rs = source;
  m_rd = dest;
}

void CRenderer::OnViewChange()
{
  m_isSettingsChanged = true;
  m_isViewChanged = true;
}

void CRenderer::SetStereoMode(const std::string &stereomode)
{
  m_stereomode = stereomode;
  // The first frame can carry level 5 before PrepareOverlays() first runs.
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings();
  LoadBitmapOptions(*settings, settings->GetAlignment());
}

void CRenderer::SetSubtitleVerticalPosition(const int value, bool save)
{
  std::optional<int> kept;
  {
    std::unique_lock lock(m_section);
    m_subtitlePosition = value;

    if (save && m_subtitleAlign == SUBTITLES::Align::MANUAL)
    {
      m_subtitlePosResInfo = POSRESINFO_SAVE_CHANGES;
      // We save the value to XML file settings when playback is stopped
      // to avoid saving to disk too many times
      m_saveSubtitlePosition = true;
    }

    // Hades: a move of the user, kept where subtitles.hadeskeepposition is on (SubtitleKeptPosition.h): not the
    // position that ResetSubtitlePosition() gives the player, which gives it back
    if (m_positionIsPlayers)
      kept = m_keptPosition.Moved(value, save && m_subtitleAlign == SUBTITLES::Align::MANUAL,
                                  KeepsPosition());
  }
  // (outside the lock of the renderer; saved to the file when the playback stops, UnInit())
  if (kept)
    CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->SetKeptPosition(*kept);
}

bool CRenderer::KeepsPosition() const
{
  // (only where the actions move subtitles, CPlayerController: Manual and Bottom of screen)
  return (m_subtitleAlign == SUBTITLES::Align::MANUAL ||
          m_subtitleAlign == SUBTITLES::Align::BOTTOM_OUTSIDE) &&
         CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->IsKeepPositionEnabled();
}

int CRenderer::KeptPositionBottom(int overscanBottom, int guiHeight) const
{
  // (as CPlayerController: in Bottom of screen the position does not include the vertical margin)
  if (m_subtitleAlign != SUBTITLES::Align::BOTTOM_OUTSIDE)
    return overscanBottom;
  return overscanBottom +
         static_cast<int>(
             static_cast<float>(guiHeight) / 100 *
             CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->GetVerticalMarginPerc());
}

void CRenderer::ResetSubtitlePosition()
{
  // In the 'pos' var the vertical margin has been substracted because
  // we need to know the actual text baseline position on screen
  int pos{0};
  m_saveSubtitlePosition = false;
  RESOLUTION_INFO resInfo = CServiceBroker::GetWinSystem()->GetGfxContext().GetResInfo();

  if (m_subtitleAlign == SUBTITLES::Align::MANUAL)
  {
    // The position must be fixed to match the subtitle calibration bar
    m_subtitleVerticalMargin = static_cast<int>(
        static_cast<float>(resInfo.iHeight) / 100 *
        CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->GetVerticalMarginPerc());

    m_subtitlePosResInfo = resInfo.iSubtitles;
    pos = resInfo.iSubtitles - m_subtitleVerticalMargin;
  }
  else
  {
    // The position must be relative to the screen frame
    m_subtitleVerticalMargin = static_cast<int>(
        static_cast<float>(m_rv.Height()) / 100 *
        CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->GetVerticalMarginPerc());

    m_subtitlePosResInfo = static_cast<int>(m_rv.Height());
    pos = static_cast<int>(m_rv.Height()) - m_subtitleVerticalMargin + resInfo.Overscan.top;
  }

  // Hades: a renderer whose position is not the subtitles' keeps it to itself: given to the
  // player, it would replace the one the user set (the debug information, ctrl+shift+o, did that
  // when it opened: its renderer is not given the settings and is at the default position)
  if (!m_positionIsPlayers)
    return;

  // Hades: "Keep subtitles where you move them" (subtitles.hadeskeepposition, off by default: Kodi's position as it
  // is): a move of the user, kept as an offset from Kodi's position in parts of the height that it is measured on,
  // in every video and every display mode (SubtitleKeptPosition.h)
  const int height{m_subtitleAlign == SUBTITLES::Align::MANUAL ? resInfo.iHeight
                                                               : static_cast<int>(m_rv.Height())};
  pos = m_keptPosition.Reset(
      pos, height, KeepsPosition(),
      CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()->GetKeptPosition(),
      resInfo.Overscan.top, KeptPositionBottom(resInfo.Overscan.bottom, resInfo.iHeight));

  // Update player value (and callback to CRenderer::SetSubtitleVerticalPosition)
  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  m_keptPosition.SetResetting(true);
  appPlayer->SetSubtitleVerticalPosition(pos, false);
  m_keptPosition.SetResetting(false);
}

void CRenderer::CreateSubtitlesStyle()
{
  m_overlayStyle = std::make_shared<SUBTITLES::STYLE::style>();
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()};

  m_overlayStyle->fontName = settings->GetFontName();
  m_overlayStyle->fontSize = static_cast<double>(settings->GetFontSize());

  SUBTITLES::FontStyle fontStyle = settings->GetFontStyle();
  if (fontStyle == SUBTITLES::FontStyle::BOLD_ITALIC)
    m_overlayStyle->fontStyle = SUBTITLES::STYLE::FontStyle::BOLD_ITALIC;
  else if (fontStyle == SUBTITLES::FontStyle::BOLD)
    m_overlayStyle->fontStyle = SUBTITLES::STYLE::FontStyle::BOLD;
  else if (fontStyle == SUBTITLES::FontStyle::ITALIC)
    m_overlayStyle->fontStyle = SUBTITLES::STYLE::FontStyle::ITALIC;

  m_overlayStyle->fontColor = settings->GetFontColor();
  m_overlayStyle->fontBorderSize = settings->GetBorderSize();
  m_overlayStyle->fontBorderColor = settings->GetBorderColor();
  m_overlayStyle->fontOpacity = settings->GetFontOpacity();

  SUBTITLES::BackgroundType backgroundType = settings->GetBackgroundType();
  if (backgroundType == SUBTITLES::BackgroundType::NONE)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::OUTLINE_NO_SHADOW;
  else if (backgroundType == SUBTITLES::BackgroundType::SHADOW)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::OUTLINE;
  else if (backgroundType == SUBTITLES::BackgroundType::BOX)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::BOX;
  else if (backgroundType == SUBTITLES::BackgroundType::SQUAREBOX)
    m_overlayStyle->borderStyle = SUBTITLES::STYLE::BorderType::SQUARE_BOX;

  m_overlayStyle->backgroundColor = settings->GetBackgroundColor();
  m_overlayStyle->backgroundOpacity = settings->GetBackgroundOpacity();

  m_overlayStyle->shadowColor = settings->GetShadowColor();
  m_overlayStyle->shadowOpacity = settings->GetShadowOpacity();
  m_overlayStyle->shadowSize = settings->GetShadowSize();

  SUBTITLES::Align subAlign = settings->GetAlignment();
  if (subAlign == SUBTITLES::Align::TOP_INSIDE || subAlign == SUBTITLES::Align::TOP_OUTSIDE)
    m_overlayStyle->alignment = SUBTITLES::STYLE::FontAlign::TOP_CENTER;
  else
    m_overlayStyle->alignment = SUBTITLES::STYLE::FontAlign::SUB_CENTER;

  m_overlayStyle->assOverrideFont = settings->IsOverrideFonts();

  SUBTITLES::OverrideStyles overrideStyles = settings->GetOverrideStyles();
  if (overrideStyles == SUBTITLES::OverrideStyles::POSITIONS)
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::POSITIONS;
  else if (overrideStyles == SUBTITLES::OverrideStyles::STYLES)
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::STYLES;
  else if (overrideStyles == SUBTITLES::OverrideStyles::STYLES_POSITIONS)
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::STYLES_POSITIONS;
  else
    m_overlayStyle->assOverrideStyles = SUBTITLES::STYLE::OverrideStyles::DISABLED;

  // Changing vertical margin while in playback causes side effects when you
  // rewind the video, displaying the previous text position (test Libass 15.2)
  // for now vertical margin setting will be disabled during playback
  m_overlayStyle->marginVertical =
      static_cast<int>(SUBTITLES::STYLE::VIEWPORT_HEIGHT / 100 *
                       static_cast<double>(settings->GetVerticalMarginPerc()));

  m_overlayStyle->blur = settings->GetBlurSize();
  m_overlayStyle->lineSpacing = settings->GetLineSpacing();
}

void CRenderer::PrepareOverlays(int idx)
{
  // (Hades: asked before the lock, which the thread of the player takes too)
  const std::optional<float> controls = m_positionIsPlayers ? ControlsTop() : std::nullopt;
  const bool covered = m_positionIsPlayers && PagesOverVideo();

  std::unique_lock lock(m_section);
  if (idx < 0 || idx >= NUM_BUFFERS)
    return;

  UpdateSubtitleStyle();
  SubtitleResolution resolution;
  UpdateSubtitlePosition(resolution);

  // (Hades: the way of subtitles above the controls of the player goes on frame by frame)
  bool doMarkDirty = m_lift.Follow(controls, KODI::SUBTITLES::LIFT::CLift::Clock::now());
  if (std::exchange(m_covered, covered) != covered)
    doMarkDirty = true;
  bool newSubtitle = false;
  const CDVDOverlay* pip = nullptr; // (Hades: the window of a disc: no subtitle)
  m_visible.Begin();
  m_textDrawn.reset();
  for (auto& e : m_buffers[idx])
  {
    // Clear last frame's cached output; libass may have invalidated the
    // pointer on its next ass_render_frame call.
    // (assDetectChange is consumed by ConvertLibass, not here.)
    e.renderedImages = nullptr;
    e.lift = {};

    if (!e.overlay_dvd)
      continue;

    CDVDOverlay& o = *e.overlay_dvd;

    // PGS/DVB and DVD SPU: only added to m_buffers at their visible PTS,
    // so finding one means it is on screen now. m_textureid == 0 is the
    // "new arrival" signal (also true every frame for animated PGS where
    // each frame is a fresh CDVDOverlay). Disappearance is caught after
    // the loop by the set of the subtitles on screen (Hades: m_visible).
    if (o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE) || o.IsOverlayType(DVDOVERLAY_TYPE_SPU))
    {
      m_visible.Bitmap(&o);
      if (o.m_textureid == 0)
        doMarkDirty = true;
      continue;
    }

    if (o.IsOverlayType(DVDOVERLAY_TYPE_PIP))
      pip = &o;

    if (!o.IsOverlayType(DVDOVERLAY_TYPE_TEXT) && !o.IsOverlayType(DVDOVERLAY_TYPE_SSA))
      continue;

    CDVDOverlayLibass& ovAss = static_cast<CDVDOverlayLibass&>(o);
    if (!ovAss.GetLibassHandler())
      continue;

    const SUBTITLES::STYLE::renderOpts rOpts{GetRenderOptions(ovAss, *m_overlayStyle, resolution)};
    e.renderedFrameWidth = rOpts.frameWidth;
    e.renderedFrameHeight = rOpts.frameHeight;

    // Pull the libass output for this PTS. Cached on the SElement until
    // ConvertLibass consumes it later in this frame's GUI walk.
    int currentChange = 0;
    e.renderedImages =
        ovAss.GetLibassHandler()->RenderImage(e.pts, rOpts, m_overlayStyle, &currentChange);
    if (e.renderedImages)
      m_visible.Text();
    // Hades: the lines of it that go above the controls of the player
    if (!m_lift.Idle())
    {
      std::vector<std::pair<float, float>> drawn;
      for (const ASS_Image* img = e.renderedImages; img; img = img->next)
      {
        if (img->w > 0 && img->h > 0)
          drawn.emplace_back(static_cast<float>(img->dst_y), static_cast<float>(img->dst_y + img->h));
      }
      e.lift = m_lift.Of(std::move(drawn), 0.0f, rOpts.frameHeight);
    }
    // Hades: where the text is drawn (TextDrawn()): libass's frame is the screen (GetRenderOptions()).
    // Its own place where it is above the controls, so that the bars of level 5 do not follow them
    for (const ASS_Image* img = e.renderedImages; img; img = img->next)
    {
      if (img->w <= 0 || img->h <= 0)
        continue;
      const CRect r(m_rv.x1 + static_cast<float>(img->dst_x), m_rv.y1 + static_cast<float>(img->dst_y),
                    m_rv.x1 + static_cast<float>(img->dst_x + img->w),
                    m_rv.y1 + static_cast<float>(img->dst_y + img->h));
      if (m_textDrawn)
        m_textDrawn->Union(r);
      else
        m_textDrawn = r;
    }
    if (currentChange > 0)
    {
      // Persist on the overlay so a skipped GUI render does not drop the change.
      ovAss.m_pendingChange = currentChange;
      doMarkDirty = true;
    }
    // Hades: libass says 2 where what it draws is another text, not only moved: another subtitle
    if (e.renderedImages && currentChange == 2)
      newSubtitle = true;
  }

  // PGS/DVB/SPU disappearance: arrival is caught by m_textureid==0 in
  // the loop above. Without this, a PGS subtitle ending leaves its
  // cached bitmap on the GUI plane until something else dirties.
  // Hades: ... as does one of several that ends, or text subtitles that are turned off: the set of
  // the subtitles on screen is not that of the frame before (the GUI pass that is left out where
  // nothing is dirty relies on it, CDVGuiReuse)
  const bool visible = m_visible.Visible();
  if (m_visible.Changed())
  {
    doMarkDirty = true;
    newSubtitle = true;
  }
  // Hades: a subtitle that appears or changes is another one, for its depth (GetSubtitleEvent())
  if (newSubtitle && visible)
    ++m_subtitleEventCount;
  m_subtitleVisible = visible;

  if (std::exchange(m_pipVisible, pip) != pip || (pip && pip->m_textureid == 0))
    doMarkDirty = true;

  if (doMarkDirty)
    MarkDirty();
}

std::shared_ptr<COverlay> CRenderer::ConvertLibass(SElement& e)
{
  // If no images not execute the renderer
  if (!e.renderedImages)
    return nullptr;

  CDVDOverlayLibass& o = static_cast<CDVDOverlayLibass&>(*e.overlay_dvd);

  if (o.m_textureid)
  {
    if (o.m_pendingChange == 0)
    {
      std::map<unsigned int, std::shared_ptr<COverlay>>::iterator it =
          m_textureCache.find(o.m_textureid);
      // (Hades: and with its lines where they go now)
      if (it != m_textureCache.end() && it->second->m_lifted == e.lift)
        return it->second;
    }
  }

  // Hades: the lines that the controls of the player would cover are drawn above them. The list is
  // libass's, which compares it with its next one: it gets their own places back.
  std::vector<ASS_Image*> lifted;
  for (ASS_Image* img = e.lift.up > 0.0f ? e.renderedImages : nullptr; img; img = img->next)
  {
    if (static_cast<float>(img->dst_y) >= e.lift.from)
      lifted.push_back(img);
  }
  for (ASS_Image* img : lifted)
    img->dst_y -= static_cast<int>(e.lift.up);
  std::shared_ptr<COverlay> overlay =
      COverlay::Create(e.renderedImages, e.renderedFrameWidth, e.renderedFrameHeight);
  for (ASS_Image* img : lifted)
    img->dst_y += static_cast<int>(e.lift.up);
  if (overlay)
    overlay->m_lifted = e.lift;

  m_textureCache[m_textureid] = overlay;
  o.m_textureid = m_textureid;
  m_textureid++;
  o.m_pendingChange = 0; // consume
  return overlay;
}

std::shared_ptr<COverlay> CRenderer::Convert(SElement& e)
{
  if (!e.overlay_dvd)
    return nullptr;

  CDVDOverlay& o = *e.overlay_dvd;
  std::shared_ptr<COverlay> r = NULL;

  if (o.IsOverlayType(DVDOVERLAY_TYPE_TEXT) || o.IsOverlayType(DVDOVERLAY_TYPE_SSA))
  {
    CDVDOverlayLibass& ovAss = static_cast<CDVDOverlayLibass&>(o);
    if (!ovAss.GetLibassHandler())
      return nullptr;

    // Build the COverlay from libass output PrepareOverlays cached on e
    // earlier this frame; avoids re-entering libass during render.
    r = ConvertLibass(e);

    if (!r)
      return nullptr;
  }
  else if (o.m_textureid)
  {
    std::map<unsigned int, std::shared_ptr<COverlay>>::iterator it =
        m_textureCache.find(o.m_textureid);
    if (it != m_textureCache.end())
      r = it->second;
  }

  if (r)
  {
    return r;
  }

  if (o.IsOverlayType(DVDOVERLAY_TYPE_IMAGE))
  {
    CDVDOverlayImage& ovImage = static_cast<CDVDOverlayImage&>(o);
    r = COverlay::Create(ovImage, m_rs);
    if (r)
      r->m_isDiscMenu = o.IsDiscMenu();
    if (r && o.IsBitmapSubtitle() && !o.IsDiscMenu())
    {
      r->m_isBitmapSubtitle = true;
      r->m_subtitleStream = o.GetSubtitleStream();
      r->m_contentInset = MeasureContentInset(ovImage);
    }
  }
  else if (o.IsOverlayType(DVDOVERLAY_TYPE_SPU))
  {
    r = COverlay::Create(static_cast<CDVDOverlaySpu&>(o));
    // COverlayTexture already crops an SPU to its visible pixels
    if (r && o.IsBitmapSubtitle() && !o.IsDiscMenu())
    {
      r->m_isBitmapSubtitle = true;
      r->m_subtitleStream = o.GetSubtitleStream();
    }
  }
#if defined(HAS_GLES)
  else if (o.IsOverlayType(DVDOVERLAY_TYPE_PIP)) // (Hades)
    r = COverlay::Create(static_cast<const CDVDOverlayPip&>(o), m_pipPainter);
#endif

  m_textureCache[m_textureid] = r;
  o.m_textureid = m_textureid;
  m_textureid++;

  return r;
}

void CRenderer::Notify(const Observable& obs, const ObservableMessage msg)
{
  switch (msg)
  {
    case ObservableMessageSettingsChanged:
    {
      m_isSettingsChanged = true;
      break;
    }
    case ObservableMessagePositionChanged:
    {
      std::unique_lock lock(m_section);
      m_subtitlePosResInfo = POSRESINFO_UNSET;
      break;
    }
    default:
      break;
  }
}

void CRenderer::LoadBitmapOptions(const SUBTITLES::CSubtitlesSettings& settings,
                                  SUBTITLES::Align align)
{
  m_bitmapPosition = settings.IsBitmapPositionEnabled();
  m_bitmapWhen = m_bitmapPosition ? settings.GetBitmapWhen() : 0;
  m_bitmapEdge = m_bitmapPosition && align != SUBTITLES::Align::MANUAL ? settings.GetBitmapEdge() : 0;
  const auto rule = SUBTITLES::BARS::BitmapRuleOf(m_bitmapPosition, m_bitmapWhen);
  using Rule = SUBTITLES::BARS::BitmapRule;
  const bool needed = rule == Rule::INSIDE || rule == Rule::OUTSIDE ||
                      (rule == Rule::ALWAYS && (m_bitmapEdge == 1 || m_bitmapEdge == 2));
  m_bitmapAreaWanted.store(needed && (m_stereomode.empty() || m_stereomode == "mono"),
                           std::memory_order_relaxed);
}

void CRenderer::LoadSettings()
{
  const auto settings{CServiceBroker::GetSettingsComponent()->GetSubtitlesSettings()};
  const SUBTITLES::HorizontalAlign horizontalAlign{settings->GetHorizontalAlignment()};
  const SUBTITLES::Align align{settings->GetAlignment()};
  const float verticalMarginPerc{settings->GetVerticalMarginPerc()};

  // Reset only when a baseline input changed, else a hand-set position is lost
  const bool resetPosition{!m_overlayStyle || m_isViewChanged || align != m_subtitleAlign ||
                           verticalMarginPerc != m_subtitleVerticalMarginPerc};
  m_isViewChanged = false;

  m_subtitleHorizontalAlign = horizontalAlign;
  m_subtitleAlign = align;
  m_subtitleVerticalMarginPerc = verticalMarginPerc;
  m_bitmapZoomPerc = settings->GetBitmapZoomPerc();
  LoadBitmapOptions(*settings, align);
  m_barsMarginPerc = settings->GetBarsMarginPerc(); // (Hades, 2.0)

  // Hades: the light and the saturation of a bitmap subtitle are put into its texture when it is
  // made (OVERLAY::BitmapSubtitleLight(), BitmapSubtitleSaturation()), so a change makes them again
  const int bitmapBrightnessPerc{settings->GetBitmapBrightnessPerc()};
  const int bitmapSaturationPerc{settings->GetBitmapSaturationPerc()};
  if (bitmapBrightnessPerc != m_bitmapBrightnessPerc ||
      bitmapSaturationPerc != m_bitmapSaturationPerc)
  {
    m_bitmapBrightnessPerc = bitmapBrightnessPerc;
    m_bitmapSaturationPerc = bitmapSaturationPerc;
    ReleaseCache();
  }

  if (resetPosition)
    ResetSubtitlePosition();
}

SUBTITLES::STYLE::renderOpts CRenderer::GetRenderOptions(const CDVDOverlayLibass& overlay,
                                                         const SUBTITLES::STYLE::style& style,
                                                         const SubtitleResolution& resolution) const
{
  SUBTITLES::STYLE::renderOpts rOpts;

  // Hades: subtitles in the black bars: where the text goes into the room under the picture
  const std::optional<double> inBars = BarsTextPosition(overlay, style);

  // Three rects: source (subtitle canvas), video (playing size), frame
  // (render target; may exceed video to include letterbox bars so libass
  // can place subtitles in them).
  rOpts.sourceWidth = m_rs.Width();
  rOpts.sourceHeight = m_rs.Height();
  rOpts.videoWidth = m_rd.Width();
  rOpts.videoHeight = m_rd.Height();
  rOpts.frameWidth = m_rv.Width();
  rOpts.frameHeight = m_rv.Height();

  // Render subtitle of half-sbs and half-ou video in full screen, not in half screen
  if (m_stereomode == "left_right" || m_stereomode == "right_left")
  {
    // only half-sbs video, sbs video don't need to change source size
    if (rOpts.sourceWidth / rOpts.sourceHeight < 1.2f)
      rOpts.sourceWidth = m_rs.Width() * 2;
  }
  else if (m_stereomode == "top_bottom" || m_stereomode == "bottom_top")
  {
    // only half-ou video, ou video don't need to change source size
    if (rOpts.sourceWidth / rOpts.sourceHeight > 2.5f)
      rOpts.sourceHeight = m_rs.Height() * 2;
  }

  rOpts.m_par = resolution.pixelRatio;

  // rOpts.position and margins (set to style) can invalidate the text
  // positions to subtitles type that make use of margins to position text on
  // the screen (e.g. ASS/WebVTT) then we allow to set them when position
  // override setting is enabled only
  if (overlay.IsForcedMargins())
  {
    rOpts.marginsMode = SUBTITLES::STYLE::MarginsMode::DISABLED;
  }
  else if (inBars)
  {
    // (Hades: margins of the frame, the whole screen, as Bottom of screen: the room is in it)
    rOpts.position = *inBars;
  }
  else if (m_subtitleAlign == SUBTITLES::Align::MANUAL)
  {
    // When vertical margins are used Libass apply a displacement in percentage
    // of the height available to line position, this displacement causes
    // problems with subtitle calibration bar on Video Calibration window,
    // so when you moving the subtitle bar of the GUI the text will no longer
    // match the bar, this calculation compensates for the displacement.
    // Note also that the displacement compensation will cause a different
    // default position of the text, different from the other alignment positions
    double posPx = static_cast<double>(m_subtitlePosition - resolution.overscanTop);

    int assPlayResY = overlay.GetLibassHandler()->GetPlayResY();
    double assVertMargin =
        static_cast<double>(style.marginVertical) * (static_cast<double>(assPlayResY) / 720);
    double vertMarginScaled = assVertMargin / assPlayResY * static_cast<double>(rOpts.frameHeight);

    double pos = posPx / (static_cast<double>(rOpts.frameHeight) - vertMarginScaled);
    rOpts.position = 100 - pos * 100;
  }
  else if (m_subtitleAlign == SUBTITLES::Align::BOTTOM_OUTSIDE)
  {
    // To keep consistent the position of text as other alignment positions
    // we avoid apply the displacement compensation
    double posPx =
        static_cast<double>(m_subtitlePosition + m_subtitleVerticalMargin - resolution.overscanTop);
    rOpts.position = 100 - posPx / static_cast<double>(rOpts.frameHeight) * 100;
  }
  else if (m_subtitleAlign == SUBTITLES::Align::BOTTOM_INSIDE ||
           m_subtitleAlign == SUBTITLES::Align::TOP_INSIDE)
  {
    rOpts.marginsMode = SUBTITLES::STYLE::MarginsMode::INSIDE_VIDEO;
  }

  // Set the horizontal text alignment (currently used to improve readability on CC subtitles only)
  // This setting influence style->alignment property
  if (overlay.IsTextAlignEnabled())
  {
    if (m_subtitleHorizontalAlign == SUBTITLES::HorizontalAlign::LEFT)
      rOpts.horizontalAlignment = SUBTITLES::STYLE::HorizontalAlign::LEFT;
    else if (m_subtitleHorizontalAlign == SUBTITLES::HorizontalAlign::RIGHT)
      rOpts.horizontalAlignment = SUBTITLES::STYLE::HorizontalAlign::RIGHT;
    else
      rOpts.horizontalAlignment = SUBTITLES::STYLE::HorizontalAlign::CENTER;
  }

  return rOpts;
}

void CRenderer::UpdateSubtitleStyle()
{
  if (!m_overlayStyle || m_isSettingsChanged)
  {
    m_isSettingsChanged = false;
    LoadSettings();
    CreateSubtitlesStyle();
  }
}

void CRenderer::UpdateSubtitlePosition(SubtitleResolution& resolution)
{
  CWinSystemBase* const winSystem{CServiceBroker::GetWinSystem()};
  RESOLUTION_INFO resInfo = winSystem->GetGfxContext().GetResInfo();
  resolution.pixelRatio = resInfo.fPixelRatio;
  resolution.overscanTop = resInfo.Overscan.top;

  // m_rv is set after this runs on the first frame of a playback.
  if (m_subtitleAlign != SUBTITLES::Align::MANUAL && m_rv.IsEmpty())
    return;

  // Keep track of subtitle position value change,
  // can be changed by GUI Calibration or by window mode/resolution change or
  // by user manual change (e.g. keyboard shortcut).
  // ResetSubtitlePosition() records the calibration line for MANUAL, the frame height
  // otherwise.
  const int posResInfo = m_subtitleAlign == SUBTITLES::Align::MANUAL
                             ? resInfo.iSubtitles
                             : static_cast<int>(m_rv.Height());
  if (m_subtitlePosResInfo != posResInfo)
  {
    if (m_subtitlePosResInfo == POSRESINFO_SAVE_CHANGES)
    {
      // m_subtitlePosition has been changed
      // and has been requested to save the value to resInfo
      resInfo.iSubtitles = m_subtitlePosition + m_subtitleVerticalMargin;
      winSystem->GetGfxContext().SetResInfo(winSystem->GetGfxContext().GetVideoResolution(),
                                            resInfo);
      m_subtitlePosResInfo = m_subtitlePosition + m_subtitleVerticalMargin;
    }
    else
      ResetSubtitlePosition();
  }
}
