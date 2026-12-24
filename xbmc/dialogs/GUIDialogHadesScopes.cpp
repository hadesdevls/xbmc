/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesScopes.h"

#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/VideoRenderers/HadesScopesService.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUITexture.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/Texture.h"
#include "guilib/WindowIDs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>

using namespace HADES_SCOPES;

namespace
{
// the controls of DialogHadesScopes.xml whose places the pictures are drawn in
constexpr int CONTROL_HISTOGRAM = 10;
constexpr int CONTROL_WAVEFORM = 11;
constexpr int CONTROL_CHART = 12;
constexpr int CONTROL_HISTORY = 13;

//! A string of the analyser (the same number in Estuary)
std::string Text(uint32_t id)
{
  return CGUIUtils::GetHadesString(id, id);
}

//! The start of words in the colour a graph draws its lines in, opaque (Kodi's [COLOR AARRGGBB])
std::string Colour(uint32_t argb)
{
  return StringUtils::Format("[COLOR {:08X}]", argb | 0xFF000000u);
}

//! cd/m2 as it is read: a decimal below 10
std::string Nits(double nits)
{
  return nits < 10.0 ? StringUtils::Format("{:.1f}", nits) : StringUtils::Format("{:.0f}", nits);
}

//! Shown separately so frequent changes do not push clipping or the profile below the text box.
std::string Percentiles(const Shown& shown)
{
  if (shown.state != State::MEASURED || !shown.outStats.valid)
    return {};
  std::string line = "MaxRGB  P95 / P99";
  const auto append = [&](const std::string& side, const Signal& signal, const Stats& st)
  {
    const bool hdr = signal.Hdr();
    line += StringUtils::Format("  ·  [B]{}[/B]  {} / {} {}",
                                side, hdr ? Nits(st.p95) : StringUtils::Format("{:.1f}", st.p95),
                                hdr ? Nits(st.p99) : StringUtils::Format("{:.1f}", st.p99),
                                hdr ? "cd/m²" : "IRE");
  };
  append(Text(60761), shown.output, shown.outStats);
  if (shown.hasInput && shown.inStats.valid)
    append(shown.inputComposed ? CGUIUtils::GetHadesString(63250, 57840) : Text(60762),
           shown.input, shown.inStats);
  if (shown.compare == Compare::MEASURED && shown.compareStats.valid)
    append(CGUIUtils::GetHadesString(63251, 57841), shown.compareSignal, shown.compareStats);
  return line;
}

std::string SignalName(const Signal& s)
{
  const char* transfer = s.transfer == Transfer::PQ ? "PQ" : s.transfer == Transfer::HLG ? "HLG" : "SDR";
  const char* primaries = s.primaries == Primaries::BT2020      ? "BT.2020"
                          : s.primaries == Primaries::P3D65     ? "P3-D65"
                          : s.primaries == Primaries::BT601_625 ? "BT.601 (625)"
                          : s.primaries == Primaries::BT601_525 ? "BT.601 (525)"
                                                                : "BT.709";
  return StringUtils::Format("{} {}, {}", transfer, primaries, Text(s.limited ? 60777 : 60776));
}

//! The numbers of one side (its name): its signal, then its peak and average
std::string NumbersOf(const std::string& side, const Signal& s, const Stats& st)
{
  std::string text = StringUtils::Format("[B]{}[/B]  {}", side, SignalName(s));
  if (!st.valid)
    return text;
  if (s.Hdr())
    text += "[CR]" + StringUtils::Format(Text(60763), Nits(st.peakNits), Nits(st.peak999Nits),
                                         Nits(st.averageNits));
  else
    text += "[CR]" + StringUtils::Format(Text(60764), StringUtils::Format("{:.0f}", st.peakIre),
                                         StringUtils::Format("{:.0f}", st.averageIre));
  return text;
}
//! The comparison without the picture profile (Shown::compare): its numbers and how much the profile
//! changes the light, or why there is none; nothing where no profile changes the mapping
std::string CompareWords(const Shown& shown)
{
  switch (shown.compare)
  {
    case Compare::MEASURED:
    {
      std::string text =
          "[CR]" + NumbersOf(CGUIUtils::GetHadesString(63251, 57841), shown.compareSignal, shown.compareStats);
      // (the light of each, as the numbers above give it)
      const Stats& with = shown.outStats;
      const Stats& without = shown.compareStats;
      if (with.valid && without.valid && without.peakNits > 0.0 && without.averageNits > 0.0)
        text += "[CR]" + StringUtils::Format(
                             CGUIUtils::GetHadesString(63252, 57842),
                             StringUtils::Format("{:+.0f}", (with.peakNits / without.peakNits - 1.0) * 100.0),
                             StringUtils::Format("{:+.0f}",
                                                 (with.averageNits / without.averageNits - 1.0) * 100.0));
      if (shown.compareSceneKept)
        text += "[CR]" + CGUIUtils::GetHadesString(63255, 57845);
      return text;
    }
    case Compare::SAME:
      return "[CR]" + CGUIUtils::GetHadesString(63253, 57843);
    case Compare::SCENE:
      return "[CR]" + CGUIUtils::GetHadesString(63254, 57844);
    default:
      return std::string();
  }
}
} // namespace

CGUIDialogHadesScopes::CGUIDialogHadesScopes()
  : CGUIDialog(WINDOW_DIALOG_HADES_SCOPES, "DialogHadesScopes.xml", DialogModalityType::MODELESS)
{
  m_loadType = KEEP_IN_MEMORY;
  m_graphs[0].control = CONTROL_HISTOGRAM;
  m_graphs[1].control = CONTROL_WAVEFORM;
  m_graphs[2].control = CONTROL_CHART;
  m_graphs[3].control = CONTROL_HISTORY;
}

CGUIDialogHadesScopes::~CGUIDialogHadesScopes() = default;

bool CGUIDialogHadesScopes::Allowed()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  if (!settings || !settings->GetSetting(SETTING) || (!m_asked && !settings->GetBool(SETTING)))
    return false;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  if (!player || !player->IsPlayingVideo())
    return false;
  auto* gui = CServiceBroker::GetGUI();
  return gui && gui->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO;
}

CGUIDialogHadesScopes* CGUIDialogHadesScopes::Current()
{
  auto* gui = CServiceBroker::GetGUI();
  return gui ? gui->GetWindowManager().GetWindow<CGUIDialogHadesScopes>(WINDOW_DIALOG_HADES_SCOPES)
             : nullptr;
}

WaveMode CGUIDialogHadesScopes::Waveform(View view)
{
  return view == View::RGB      ? WaveMode::RGB
         : view == View::PARADE ? WaveMode::PARADE
                                : WaveMode::LUMA;
}

void CGUIDialogHadesScopes::SetMeasurement(const char* value)
{
  if (m_measurement == value)
    return;

  m_measurement = value;
  SetProperty("hades.scopes.measurement", m_measurement);
}

void CGUIDialogHadesScopes::SetWaveformTitle(WaveMode mode)
{
  SetProperty("hades.scopes.waveform", Text(mode == WaveMode::RGB      ? 60756
                                            : mode == WaveMode::PARADE ? 60757
                                                                       : 60755));
}

void CGUIDialogHadesScopes::SetWaveform(WaveMode mode, bool opening)
{
  // The worker survives a reopen during the close animation. Open alone
  // cannot change its mode in that case.
  if (HADES_SCOPES::Mode() != mode)
  {
    HADES_SCOPES::SetMode(mode);
    if (m_hasWaveform)
      SetMeasurement("waiting");
    else if (!opening)
      SetWaveformTitle(mode);
  }
  else if (!opening)
    return;

  SetProperty("hades.scopes.mode", mode == WaveMode::RGB      ? "rgb"
                                   : mode == WaveMode::PARADE ? "parade"
                                                              : "luma");
}

void CGUIDialogHadesScopes::Ask()
{
  auto* dialog = Current();
  if (!dialog)
    return;
  m_asked = true;
  Select(View::KEEP);
  if (!dialog->IsDialogRunning())
    m_asked = false;
}

void CGUIDialogHadesScopes::Select(View view)
{
  auto* dialog = Current();
  if (!dialog || !Allowed())
    return;

  if (!dialog->IsDialogRunning() || dialog->m_closing)
  {
    dialog->m_initialView = view;
    dialog->Open();
    dialog->m_initialView = View::LUMA;
  }
  else if (view != View::KEEP)
    dialog->SetWaveform(Waveform(view), false);
}

bool CGUIDialogHadesScopes::Dismiss(bool fromBack)
{
  auto* dialog = Current();
  if (!dialog || !dialog->IsDialogRunning())
    return false;

  if (fromBack)
  {
    const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
    if (!player || player->IsInMenu() ||
        CServiceBroker::GetGUI()->GetWindowManager().HasModalDialog(false))
      return false;
  }

  if (!dialog->m_closing)
    dialog->Close();
  return true;
}

void CGUIDialogHadesScopes::Cycle()
{
  auto* dialog = Current();
  if (!dialog)
    return;
  if (!dialog->IsDialogRunning() || dialog->m_closing)
  {
    if (Allowed())
      dialog->Open();
    return;
  }
  if (!Allowed())
  {
    dialog->Close();
    return;
  }
  switch (HADES_SCOPES::Mode())
  {
    case WaveMode::LUMA:
      dialog->SetWaveform(WaveMode::RGB, false);
      break;
    case WaveMode::RGB:
      dialog->SetWaveform(WaveMode::PARADE, false);
      break;
    default:
      dialog->Close();
      break;
  }
}

bool CGUIDialogHadesScopes::CanBeActivated() const
{
  return Allowed();
}

bool CGUIDialogHadesScopes::LoadXML(const std::string& strPath, const std::string& strLowerPath)
{
  // The skin's own dialog, if it has one; else the one of system/hades, in the coordinates of 1080p
  // (as CGUIDialogHadesPlayerInfo::LoadXML())
  if (CFileUtils::Exists(strPath) || (!strLowerPath.empty() && CFileUtils::Exists(strLowerPath)))
    return CGUIDialog::LoadXML(strPath, strLowerPath);
  RESOLUTION_INFO res;
  ADDON::CSkinInfo::TranslateResolution("1080i", res);
  SetCoordsRes(res);
  const std::string path = CSpecialProtocol::TranslatePath(FALLBACK_XML);
  CLog::Log(LOGINFO, "Hades: the skin has no {}: the dialog of system/hades ({})",
            GetProperty("xmlfile").asString(), path);
  return CGUIDialog::LoadXML(path, path);
}

void CGUIDialogHadesScopes::OnInitWindow()
{
  const WaveMode mode = Waveform(m_initialView);
  m_initialView = View::LUMA;
  if (!m_windowLoaded || !Allowed())
  {
    Close(true);
    return;
  }

  m_generation = 0;
  m_changed = true;
  // the words that do not change, and those of a dialog that has measured nothing yet
  SetProperty("hades.scopes.heading", Text(60750));
  SetProperty("hades.scopes.chart", Text(60758));
  // what the lines of the chart and of the history are, each name in the colour of its lines
  SetProperty("hades.scopes.chartlegend",
              StringUtils::Format(Text(60759), Colour(DRAW::GAMUT_709), Colour(DRAW::GAMUT_P3),
                                  Colour(DRAW::GAMUT_2020), Colour(DRAW::INPUT), "[/COLOR]"));
  SetProperty("hades.scopes.history",
              StringUtils::Format(Text(60760), Colour(DRAW::LUMA), Colour(DRAW::AVERAGE),
                                  Colour(DRAW::IN_PEAK), "[/COLOR]"));
  HADES_SCOPES::Open(mode);
  SetWaveform(mode, true);
  Words(Shown{});
  CGUIDialog::OnInitWindow();
}

void CGUIDialogHadesScopes::OnDeinitWindow(int nextWindowID)
{
  m_asked = false;
  HADES_SCOPES::Close();
  SetProperty("hades.scopes.mode", "");
  SetMeasurement("");
  SetProperty("hades.scopes.percentiles", "");
  for (Graph& graph : m_graphs)
    graph.texture.reset();
  m_marks.texture.reset();
  CGUIDialog::OnDeinitWindow(nextWindowID);
}

void CGUIDialogHadesScopes::FrameMove()
{
  // (the video stopped, the setting was turned off, the interface came over the video)
  if (!m_closing && !Allowed())
  {
    Close();
    CGUIDialog::FrameMove();
    return;
  }
  Shown shown;
  if (HADES_SCOPES::Take(shown, m_generation))
  {
    m_generation = shown.generation;
    Show(shown);
  }
  CGUIDialog::FrameMove();
}

void CGUIDialogHadesScopes::Upload(Graph& graph, const Image& image)
{
  if (image.width <= 0 || image.height <= 0 ||
      image.pixels.size() != static_cast<size_t>(image.width) * image.height)
  {
    graph.texture.reset();
    return;
  }
  const auto width = static_cast<unsigned int>(image.width);
  const auto height = static_cast<unsigned int>(image.height);
  if (!graph.texture || graph.texture->GetWidth() != width || graph.texture->GetHeight() != height)
    graph.texture = CTexture::CreateTexture(width, height, XB_FMT_A8R8G8B8);
  if (!graph.texture)
    return;
  // (0xAARRGGBB in the bytes of the machine: B, G, R, A, as XB_FMT_A8R8G8B8 is)
  graph.texture->Update(width, height, width * 4, XB_FMT_A8R8G8B8,
                        reinterpret_cast<const unsigned char*>(image.pixels.data()), true);
}

void CGUIDialogHadesScopes::Show(const Shown& shown)
{
  const bool measured = shown.state == State::MEASURED;
  const Image none;
  Upload(m_graphs[0], measured ? shown.histogram : none);
  Upload(m_graphs[1], measured ? shown.waveform : none);
  Upload(m_graphs[2], measured ? shown.chart : none);
  Upload(m_graphs[3], measured ? shown.history : none);
  Upload(m_marks, measured && shown.anyMarks ? shown.marks : none);
  m_video = CRect(shown.videoX1, shown.videoY1, shown.videoX2, shown.videoY2);
  Words(shown);
  m_changed = true;
}

void CGUIDialogHadesScopes::Words(const Shown& shown)
{
  const bool measured = shown.state == State::MEASURED;
  // A drawing already in flight can still show the previous waveform.
  // Keep its title with the drawing and never report it as the new view.
  m_hasWaveform = measured;
  const WaveMode requested = HADES_SCOPES::Mode();
  const WaveMode visible = measured ? shown.mode : requested;
  switch (shown.state)
  {
    case State::MEASURED:
      SetMeasurement(visible != requested ? "waiting" : shown.late ? "late" : "measured");
      break;
    case State::NO_COMPUTE:
      SetMeasurement("no-compute");
      break;
    case State::OWN_PLANE:
      SetMeasurement("separate-plane");
      break;
    case State::STOPPED:
      SetMeasurement("stopped");
      break;
    case State::WAITING:
      SetMeasurement("waiting");
      break;
  }
  // the titles of the graphs
  if (measured && shown.hasInput)
    SetProperty("hades.scopes.histogram", Text(60754));
  else
    SetProperty("hades.scopes.histogram", Text(shown.output.Hdr() ? 60752 : 60753));
  SetWaveformTitle(visible);
  // the numbers: the output, the input, the display, the clipping; the profile on a line of its own
  std::string numbers;
  std::string status;
  std::string profile;
  switch (shown.state)
  {
    case State::WAITING:
      status = Text(60780);
      break;
    case State::NO_COMPUTE:
      status = StringUtils::Format(Text(60771), shown.why);
      break;
    case State::OWN_PLANE:
      status = Text(60770);
      break;
    case State::STOPPED:
      status = Text(60772);
      break;
    case State::MEASURED:
    {
      numbers = NumbersOf(Text(60761), shown.output, shown.outStats);
      // (Hades maps Low-Latency to the display; the display maps the rest of native Dolby Vision)
      if (shown.displayMaps)
        numbers += "[CR]" + (shown.lowLatency ? CGUIUtils::GetHadesString(63256, 57846) : Text(60767));
      // (of Dolby Vision that Hades maps, the picture as composed, before its mapping)
      if (shown.hasInput)
        numbers += "[CR]" + NumbersOf(shown.inputComposed ? CGUIUtils::GetHadesString(63250, 57840)
                                                          : Text(60762),
                                      shown.input, shown.inStats);
      else if (shown.dolbyVisionMapped)
        numbers += "[CR]" + Text(60768);
      else
        numbers += "[CR]" + Text(60769);
      if (shown.output.transfer == Transfer::PQ && shown.limitNits > 0.0)
        numbers += "[CR]" + StringUtils::Format(Text(60765), Nits(shown.limitNits));
      if (shown.outStats.valid && !shown.clippingPending)
        numbers += "[CR]" + StringUtils::Format(Text(60766),
                                                StringUtils::Format("{:.1f}", shown.outStats.highPercent),
                                                StringUtils::Format("{:.1f}", shown.outStats.lowPercent));
      // the picture as the settings saved would map it, where the picture profile changes them
      numbers += CompareWords(shown);
      if (shown.profilesOn)
        profile = shown.profile.empty()
                      ? Text(60779)
                      : StringUtils::Format(Text(60778), shown.profile, shown.profileSettings);
      // (frames late for more than a second hold the passes off: what is shown is from before them)
      if (shown.late)
        status = CGUIUtils::GetHadesString(63100, 57750);
      else
      {
        status = StringUtils::Format(Text(60773), shown.intervalMs, shown.samples);
        status += "  ·  " + (shown.gpuMs >= 0.0
                                 ? StringUtils::Format(Text(60774), StringUtils::Format("{:.2f}", shown.gpuMs),
                                                       StringUtils::Format("{:.2f}", shown.cpuMs))
                                 : StringUtils::Format(Text(60775),
                                                       StringUtils::Format("{:.2f}", shown.cpuMs)));
      }
      break;
    }
  }
  SetProperty("hades.scopes.percentiles", Percentiles(shown));
  SetProperty("hades.scopes.numbers", numbers);
  SetProperty("hades.scopes.status", status);
  SetProperty("hades.scopes.profile", profile);
}

void CGUIDialogHadesScopes::DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  CGUIDialog::DoProcess(currentTime, dirtyregions);
  // new pictures: their places are drawn again (the interface is otherwise kept as it was)
  if (!m_changed)
    return;
  m_changed = false;
  for (const Graph& graph : m_graphs)
  {
    const CRect place = PlaceOf(graph);
    if (!place.IsEmpty())
      dirtyregions.emplace_back(place);
  }
  if (!m_video.IsEmpty())
    dirtyregions.emplace_back(m_video);
}

CRect CGUIDialogHadesScopes::PlaceOf(const Graph& graph)
{
  const CGUIControl* control = GetControl(graph.control);
  return control && control->IsVisible() ? control->GetRenderRegion() : CRect();
}

void CGUIDialogHadesScopes::Draw(const Graph& graph,
                                 const CRect& where,
                                 KODI::UTILS::COLOR::Color color)
{
  if (!graph.texture || where.IsEmpty() || !graph.texture->GetTextureWidth() ||
      !graph.texture->GetTextureHeight())
    return;
  const CRect coords(0.0f, 0.0f,
                     static_cast<float>(graph.texture->GetWidth()) / graph.texture->GetTextureWidth(),
                     static_cast<float>(graph.texture->GetHeight()) /
                         graph.texture->GetTextureHeight());
  CGUITexture::DrawQuad(where, color, graph.texture.get(), &coords);
}

void CGUIDialogHadesScopes::Render()
{
  CGUIDialog::Render();
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  // the pictures blend: drawn in the pass from back to front, over the window's own controls (as
  // CGUIWindowScreensaverDim draws its quad)
  const RENDER_ORDER order = gfx.GetRenderOrder();
  if (order == RENDER_ORDER_FRONT_TO_BACK)
    return;
  if (order == RENDER_ORDER_BACK_TO_FRONT)
    gfx.SetRenderOrder(RENDER_ORDER_ALL_BACK_TO_FRONT);
  // (faded with the window as it opens and closes)
  const KODI::UTILS::COLOR::Color color = gfx.MergeAlpha(0xFFFFFFFF);
  for (const Graph& graph : m_graphs)
    Draw(graph, PlaceOf(graph), color);
  // the clip marks over the picture of the video, in the pixels of the output (as the interface's)
  if (m_marks.texture && !m_video.IsEmpty())
  {
    CRect video = m_video;
    video.Intersect(CRect(0.0f, 0.0f, static_cast<float>(gfx.GetWidth()),
                          static_cast<float>(gfx.GetHeight())));
    Draw(m_marks, video, color);
  }
  gfx.SetRenderOrder(order);
}
