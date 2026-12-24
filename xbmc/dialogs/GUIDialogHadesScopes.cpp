/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesScopes.h"

#include "LangInfo.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/HadesPanelActions.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroup.h"
#include "guilib/GUIFontManager.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUITextLayout.h"
#include "guilib/GUITexture.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/Texture.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "input/keymaps/remote/IRRemoteIDs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/WinSystem.h"

#include <algorithm>
#include <chrono>
#include <cmath>

using namespace HADES_SCOPES;

namespace
{
// ---- the controls of DialogHadesScopes.xml that this moves, or draws in the place of

constexpr int PLATE = 900; //!< a group: the plate and everything on it
constexpr int PLATE_BACK = 901;
constexpr int TITLE = 902;
constexpr int TABS_BACK = 905;
constexpr int TABS_ON = 906;
constexpr int TAB_FIRST = 911; //!< ... to 915, a view each
constexpr int NUMBERS = 920; //!< a group
//! ... with those of the film and of the display, and the arrow between them
constexpr int NUMBER_BIG = 922, ARROW_BIG = 923, SCREEN_BIG = 924;
constexpr int NUMBER_MIDDLE = 926, ARROW_MIDDLE = 927, SCREEN_MIDDLE = 928;
constexpr int LEGEND = 930; //!< whose is each colour, after the title
constexpr int SHARES = 931; //!< how much is in shadow, in between and in the highlights
constexpr int CORNER = 950; //!< a group: the plate in a corner
constexpr int NUMBER_CORNER = 952, ARROW_CORNER = 953, SCREEN_CORNER = 954;
constexpr int PILL = 960; //!< a group: a line of words beside the plate
constexpr int PILL_BACK = 961;
constexpr int PILL_WORDS = 962;
constexpr int PILL_HATCH = 963;
constexpr int PAUSED = 903; //!< after the title

//! The places of each graph: in its view, in its large view, in a corner and with the others. The words along its scale
//! are copies of the label of the next number, and those of the display, or of now, the label after it
constexpr std::array<std::pair<Graph, std::array<int, 4>>, 4> PLACES{{{Graph::LIGHT, {1000, 1100, 1200, 1300}},
                                                                     {Graph::WAVE, {2000, 2100, 2200, 2300}},
                                                                     {Graph::COLOURS, {3000, 3100, 3200, 3300}},
                                                                     {Graph::FILM, {4000, 4100, 4200, 4300}}}};
constexpr size_t TICKS = 9;
//! The bars of BT.709, P3 and BT.2020: in the view of the colours, and in its large one
constexpr std::array<int, 2> GAMUT_BARS{3010, 3110};
//! The names of the three triangles, after each chart that has them, and the dot of the one that the display is
constexpr int NAMES = 20, NAMES_DOT = 25;
constexpr float NAMES_TALL = 14.0f; //!< their capitals

// in the coordinates of 1080p
constexpr float PLATE_LEFT = 48.0f, PLATE_WIDE = 1824.0f, PLATE_TALL = 342.0f, PLATE_LARGE = 580.0f;
constexpr float CORNER_WIDE = 480.0f, CORNER_TALL = 196.0f;
constexpr float MARGIN = 48.0f;
constexpr float PLATE_COLOURS = 400.0f;
constexpr float PILL_TALL = 58.0f, PILL_GAP = 14.0f, PILL_EDGE = 28.0f, PILL_HATCHED = 34.0f;

// ---- the colours

constexpr uint32_t FILM = 0xFFA9B4C8; //!< the light of the film
constexpr uint32_t SCREEN = 0xFFF7F6F2; //!< ... and that of the display
constexpr uint32_t WARM = 0xFFFFDEB3; //!< what changes, and where a limit is
constexpr uint32_t FAINT = 0x20FFFFFF;
//! The dots of the words that say whose each colour is
constexpr std::array<std::pair<int, uint32_t>, 7> DOTS{{{970, FILM},
                                                        {971, SCREEN},
                                                        {972, WARM},
                                                        {974, FILM},
                                                        {975, SCREEN},
                                                        {977, FILM},
                                                        {978, SCREEN}}};

constexpr unsigned int HINT_MS = 7000;
constexpr unsigned int WORDS_EVERY_MS = 450; //!< numbers that change faster cannot be read

//! In milliseconds
unsigned int Now()
{
  using namespace std::chrono;
  return static_cast<unsigned int>(duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

uint32_t Faded(uint32_t colour, uint32_t alpha)
{
  return ((colour >> 24) * alpha / 255) << 24 | (colour & 0xFFFFFFu);
}

//! A string of the analyser (the same number in Estuary)
std::string Text(uint32_t id)
{
  return CGUIUtils::GetHadesString(id, id);
}

//! A number as the language of the interface writes it: a decimal below 10
std::string Number(double value, int decimals = -1)
{
  const std::locale& locale = g_langInfo.GetOriginalLocale();
  if (decimals < 0)
    decimals = value >= 0.005 && value < 0.095                          ? 2
               : value < 9.95 && std::abs(value - std::round(value)) > 0.049 ? 1
                                                                            : 0;
  return fmt::format(locale, "{:.{}Lf}", value, decimals);
}

//! A light of a signal: cd/m2, or in SDR percent of its white
double ValueOf(const Signal& s, double nits)
{
  return s.Hdr() ? nits : 100.0 * std::clamp(NormOfLinear(s, LinearOfNits(s, nits)), 0.0, 1.0);
}
const char* UnitOf(const Signal& s)
{
  return s.Hdr() ? "nits" : "%";
}

//! How far the display reaches along the scale (cd/m2, 0: not known). Native Dolby Vision, only the display knows
double ReachOf(const Shown& s)
{
  return s.displayMaps && !s.lowLatency ? 0.0 : ReachOf(s.output, s.limitNits, s.scale);
}

//! The lights that 95, 99 and 99.9 % of a picture are below
std::string LevelsOf(const Signal& s, const Stats& stats)
{
  return StringUtils::Format("{} / {} / {} {}", Number(stats.p95), Number(stats.p99), Number(ValueOf(s, stats.peak999Nits)),
                             UnitOf(s));
}
//! What goes out is on the screen; or, where that cannot show it all, only sent to it
uint32_t OnScreen(const Shown& s)
{
  return s.verdict.told == Told::BEYOND ? 67248 : 67211;
}
//! ... of the film and of what goes out
std::string Below(const Shown& shown)
{
  if (shown.state != State::MEASURED || !shown.outStats.valid)
    return {};
  std::string text = Text(67236) + "  ";
  const bool film = shown.hasInput && shown.inStats.valid;
  // (what goes to a display that maps it is the film)
  if (shown.displayMaps && !shown.lowLatency)
    return text + Text(67210) + " " +
           (film ? LevelsOf(shown.input, shown.inStats) : LevelsOf(shown.output, shown.outStats));
  if (film)
    text += Text(67210) + " " + LevelsOf(shown.input, shown.inStats) + "  ·  ";
  return text + Text(OnScreen(shown)) + " " + LevelsOf(shown.output, shown.outStats);
}
//! The picture without the profile (Shown::compare): its levels and how much the profile changes the light, or why there
//! is no comparison; nothing where no profile changes the mapping
std::string Compared(const Shown& shown)
{
  switch (shown.state == State::MEASURED ? shown.compare : Compare::NONE)
  {
    case Compare::MEASURED:
    {
      const Stats &with = shown.outStats, &without = shown.compareStats;
      if (!without.valid)
        return {};
      std::string text = CGUIUtils::GetHadesString(63251, 57841) + " " + LevelsOf(shown.compareSignal, without);
      if (with.valid && without.peakNits > 0.0 && without.averageNits > 0.0)
        text += "  ·  " + StringUtils::Format(CGUIUtils::GetHadesString(63252, 57842),
                                              StringUtils::Format("{:+.0f}", (with.peakNits / without.peakNits - 1.0) * 100.0),
                                              StringUtils::Format("{:+.0f}", (with.averageNits / without.averageNits - 1.0) * 100.0));
      return shown.compareSceneKept ? text + "  ·  " + CGUIUtils::GetHadesString(63255, 57845) : text;
    }
    case Compare::SAME:
      return CGUIUtils::GetHadesString(63253, 57843);
    case Compare::SCENE:
      return CGUIUtils::GetHadesString(63254, 57844);
    default:
      return {};
  }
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

float WideOf(CGUIFont* font, const std::string& text)
{
  if (!font)
    return 0.0f;
  // (laid out as it is drawn: a text from right to left has other shapes before that)
  CGUITextLayout layout(font, false);
  layout.Update(text);
  float wide = 0.0f, tall = 0.0f;
  layout.GetTextExtent(wide, tall);
  return wide;
}

std::shared_ptr<CSettings> Settings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

std::shared_ptr<CApplicationPlayer> Player()
{
  return CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
}

constexpr std::array<const char*, 7> VIEW_NAMES{"light", "wave", "waveluma", "waveapart", "colours", "film", "all"};
constexpr std::array<const char*, 3> SIZE_NAMES{"small", "normal", "large"};

const char* NameOf(CGUIDialogHadesScopes::View view)
{
  return VIEW_NAMES[static_cast<size_t>(std::max(static_cast<int>(view) - 1, 0))];
}

//! The tab of a view: the waveform has one, however it is drawn
int TabOf(CGUIDialogHadesScopes::View view)
{
  using View = CGUIDialogHadesScopes::View;
  switch (view)
  {
    case View::WAVE:
    case View::WAVE_LUMA:
    case View::WAVE_APART:
      return 1;
    case View::COLOURS:
      return 2;
    case View::FILM:
      return 3;
    case View::ALL:
      return 4;
    default:
      return 0;
  }
}
} // namespace

// ---- what was drawn, on the GPU

void CGUIDialogHadesScopes::Picture::Take(const Mask& mask)
{
  if (mask.Empty())
  {
    texture.reset();
    return;
  }
  if (!texture)
    texture = CTexture::CreateTexture();
  if (texture && !texture->UploadFromMemory(static_cast<unsigned int>(mask.width), static_cast<unsigned int>(mask.height),
                                            static_cast<unsigned int>(mask.width),
                                            const_cast<unsigned char*>(mask.cover.data()), KD_TEX_FMT_SDR_R8,
                                            KD_TEX_ALPHA_STRAIGHT, KD_TEX_SWIZ_111R))
    texture.reset();
}

void CGUIDialogHadesScopes::Picture::Take(const Image& image)
{
  if (image.pixels.empty())
  {
    texture.reset();
    return;
  }
  if (!texture)
    texture = CTexture::CreateTexture();
  // (0xAARRGGBB in the bytes of the machine: B, G, R, A)
  if (texture && !texture->UploadFromMemory(static_cast<unsigned int>(image.width), static_cast<unsigned int>(image.height),
                                            static_cast<unsigned int>(image.width) * 4,
                                            reinterpret_cast<unsigned char*>(const_cast<uint32_t*>(image.pixels.data())),
                                            KD_TEX_FMT_SDR_BGRA8, KD_TEX_ALPHA_STRAIGHT, KD_TEX_SWIZ_RGBA))
    texture.reset();
}

void CGUIDialogHadesScopes::Picture::Draw(const CRect& where, KODI::UTILS::COLOR::Color color) const
{
  if (texture && !where.IsEmpty())
    CGUITexture::DrawQuad(where, color, texture.get());
}

void CGUIDialogHadesScopes::Picture::DrawHalf(const CRect& where, KODI::UTILS::COLOR::Color color, bool second) const
{
  const CRect half = second ? CRect(0.5f, 0.0f, 1.0f, 1.0f) : CRect(0.0f, 0.0f, 0.5f, 1.0f);
  if (texture && !where.IsEmpty())
    CGUITexture::DrawQuad(where, color, texture.get(), &half);
}

// ---- open and closed

CGUIDialogHadesScopes::CGUIDialogHadesScopes()
  : CGUIDialog(WINDOW_DIALOG_HADES_SCOPES, "DialogHadesScopes.xml", DialogModalityType::MODELESS)
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogHadesScopes::~CGUIDialogHadesScopes() = default;

bool CGUIDialogHadesScopes::Allowed()
{
  const auto settings = Settings();
  if (!settings || !settings->GetSetting(SETTING) || (!m_asked && !settings->GetBool(SETTING)))
    return false;
  return OverVideo();
}

bool CGUIDialogHadesScopes::OverVideo()
{
  const auto player = Player();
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
    dialog->Recall();
    if (view != View::KEEP)
      dialog->m_view = view;
    dialog->Open();
  }
  else if (view != View::KEEP)
    dialog->SetView(view);
}

bool CGUIDialogHadesScopes::Dismiss(bool fromBack)
{
  auto* dialog = Current();
  if (!dialog || !dialog->IsDialogRunning())
    return false;

  if (fromBack)
  {
    const auto player = Player();
    if (!player || player->IsInMenu() ||
        CServiceBroker::GetGUI()->GetWindowManager().HasModalDialog(false))
      return false;
  }

  if (!dialog->m_closing)
    dialog->Close();
  return true;
}

void CGUIDialogHadesScopes::Toggle()
{
  auto* dialog = Current();
  if (!dialog)
    return;
  if (dialog->IsDialogRunning() && !dialog->m_closing)
    dialog->Close();
  else
    CHadesPanelActions::Analyser();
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

void CGUIDialogHadesScopes::OnWindowLoaded()
{
  CGUIDialog::OnWindowLoaded();
  m_aside = Aside::NO; // (its groups are new, and seen)
  m_places.clear();
  for (const auto& [graph, controls] : PLACES)
    for (const int id : controls)
    {
      if (!GetControl(id))
        continue;
      Place place{graph, id, {}, dynamic_cast<CGUILabelControl*>(GetControl(id + 2))};
      auto* tick = dynamic_cast<CGUILabelControl*>(GetControl(id + 1));
      if (auto* group = tick ? dynamic_cast<CGUIControlGroup*>(tick->GetParentControl()) : nullptr)
      {
        place.ticks.push_back(tick);
        while (place.ticks.size() < TICKS)
        {
          auto copy = std::unique_ptr<CGUILabelControl>(tick->Clone());
          copy->SetID(0);
          place.ticks.push_back(copy.get());
          group->AddControl(copy.release());
        }
      }
      m_places.push_back(std::move(place));
    }
}

//! The setting that keeps how the window was: its view, its size and whether it paints over the picture
void CGUIDialogHadesScopes::Remember() const
{
  if (const auto settings = Settings())
  {
    settings->SetString(CSettings::SETTING_VIDEOPLAYER_HADESSCOPESLAST,
                        StringUtils::Format("{},{},{}", NameOf(m_view), SIZE_NAMES[static_cast<size_t>(m_size)],
                                            m_paint ? "paint" : "clear"));
    settings->SetInt(CSettings::SETTING_VIDEOPLAYER_HADESSCOPESCORNER, m_corner);
    settings->Save();
  }
}

void CGUIDialogHadesScopes::Recall()
{
  const auto settings = Settings();
  if (!settings)
    return;
  m_corner = std::clamp(settings->GetInt(CSettings::SETTING_VIDEOPLAYER_HADESSCOPESCORNER), 1, 4);
  const auto parts = StringUtils::Split(settings->GetString(CSettings::SETTING_VIDEOPLAYER_HADESSCOPESLAST), ',');
  if (parts.size() != 3)
    return;
  if (const auto view = std::ranges::find(VIEW_NAMES, parts[0]); view != VIEW_NAMES.end())
    m_view = static_cast<View>(view - VIEW_NAMES.begin() + 1);
  if (const auto size = std::ranges::find(SIZE_NAMES, parts[1]); size != SIZE_NAMES.end())
    m_size = static_cast<Size>(size - SIZE_NAMES.begin());
  m_paint = parts[2] == "paint";
}

void CGUIDialogHadesScopes::OnInitWindow()
{
  if (!m_windowLoaded || !Allowed())
  {
    Close(true);
    return;
  }
  m_generation = 0;
  m_shown = {};
  m_arranged = false;
  m_wordsAt = 0;
  m_hintUntil = Now() + HINT_MS;
  MakeWay();
  // the words that do not change
  for (int i = 0; i < 5; ++i)
    Set(StringUtils::Format("hades.scopes.tab{}", i + 1).c_str(), Text(67200 + i));
  Set("hades.scopes.infilm", Text(67210));
  Set("hades.scopes.brightest", Text(67212));
  Set("hades.scopes.averages", Text(67213));
  Set("hades.scopes.light", Text(67200));
  Set("hades.scopes.red", Text(67238));
  Set("hades.scopes.green", Text(67239));
  Set("hades.scopes.blue", Text(67240));
  Set("hades.scopes.waveheading", Text(67206));
  Set("hades.scopes.filmheading", Text(67227));
  Set("hades.scopes.coloursheading", Text(67202));
  HADES_SCOPES::Open();
  Changed();
  CGUIDialog::OnInitWindow();
}

void CGUIDialogHadesScopes::OnDeinitWindow(int nextWindowID)
{
  m_asked = false;
  HADES_SCOPES::Close();
  Remember();
  Set("hades.scopes.view", "");
  SetMeasurement("");
  for (Picture* picture : {&m_film, &m_display, &m_moved, &m_stay, &m_wave, &m_cells, &m_frame, &m_filmPeak,
                           &m_displayPeak, &m_average, &m_marks, &m_arrow, &m_dot})
    picture->texture.reset();
  m_frameSize = {};
  m_wholeSerial = 0;
  m_shown = {};
  CGUIDialog::OnDeinitWindow(nextWindowID);
}

// ---- the keys

//! Another view, size, corner or paint
void CGUIDialogHadesScopes::Changed()
{
  static constexpr std::array<const char*, 5> VIEWS{"light", "wave", "colours", "film", "all"};
  Set("hades.scopes.view", VIEWS[static_cast<size_t>(TabOf(m_view))]);
  Set("hades.scopes.size", SIZE_NAMES[static_cast<size_t>(Shape())]);
  Set("hades.scopes.mode", m_view == View::WAVE_LUMA ? "luma" : m_view == View::WAVE_APART ? "apart" : "rgb");
  Words();
  m_arranged = false;
  m_changed = true;
}

void CGUIDialogHadesScopes::SetView(View view)
{
  if (view == m_view || view == View::KEEP)
    return;
  m_view = view;
  Changed();
}

void CGUIDialogHadesScopes::Step(int by)
{
  static constexpr std::array<View, 6> STOPS{View::LIGHT, View::WAVE, View::WAVE_APART, View::COLOURS, View::FILM, View::ALL};
  const auto now = std::ranges::find(STOPS, m_view == View::WAVE_LUMA ? View::WAVE : m_view);
  const auto at = static_cast<int>(now - STOPS.begin()), count = static_cast<int>(STOPS.size());
  SetView(STOPS[static_cast<size_t>((at + by + count) % count)]);
}

void CGUIDialogHadesScopes::Resize(int by)
{
  // (all of them at once has one size, besides the corner)
  const bool all = m_view == View::ALL;
  const int size = all ? (by > 0 ? std::max(static_cast<int>(m_size), 1) : 0)
                       : std::clamp(static_cast<int>(m_size) + by, 0, 2);
  if (size == static_cast<int>(m_size))
    return;
  m_size = static_cast<Size>(size);
  Changed();
}

void CGUIDialogHadesScopes::NextCorner()
{
  // round the picture: top left, top right, bottom right, bottom left
  static constexpr std::array<int, 5> NEXT{2, 2, 4, 1, 3};
  m_corner = NEXT[static_cast<size_t>(std::clamp(m_corner, 0, 4))];
  Changed();
}

bool CGUIDialogHadesScopes::OnPlayerAction(const CAction& action)
{
  auto* dialog = Current();
  if (!dialog || !dialog->IsDialogRunning() || dialog->m_closing)
    return false;
  const auto player = Player();
  if (!player || player->IsInMenu() || CServiceBroker::GetGUI()->GetWindowManager().HasModalDialog(false))
    return false;
  return dialog->Key(action);
}

bool CGUIDialogHadesScopes::Key(const CAction& action)
{
  const bool corner = m_size == Size::SMALL;
  // (the arrows and OK as the full screen video has them, and as they are)
  switch (action.GetID())
  {
    case ACTION_MOVE_LEFT:
    case ACTION_STEP_BACK:
    case ACTION_MOVE_RIGHT:
    case ACTION_STEP_FORWARD:
      if (corner)
        return false;
      Step(action.GetID() == ACTION_MOVE_LEFT || action.GetID() == ACTION_STEP_BACK ? -1 : 1);
      return true;
    case ACTION_MOVE_UP:
    case ACTION_BIG_STEP_FORWARD:
    case ACTION_CHAPTER_OR_BIG_STEP_FORWARD:
    case ACTION_CHAPTER_OR_SCENE_OR_BIG_STEP_FORWARD:
      Resize(1);
      return true;
    case ACTION_MOVE_DOWN:
    case ACTION_BIG_STEP_BACK:
    case ACTION_CHAPTER_OR_BIG_STEP_BACK:
    case ACTION_CHAPTER_OR_SCENE_OR_BIG_STEP_BACK:
      if (corner)
        NextCorner();
      else
        Resize(-1);
      return true;
    case ACTION_SHOW_OSD:
    {
      // (the key of the menu gives the same action as OK: that one still opens the bar of the video)
      const unsigned int code = action.GetButtonCode() & 0xFFu;
      if (code == XINPUT_IR_REMOTE_MENU || code == static_cast<unsigned int>('M'))
        return false;
      [[fallthrough]];
    }
    case ACTION_SELECT_ITEM:
      if (corner)
        return false;
      m_paint = !m_paint;
      m_hintUntil = 0;
      Changed();
      return true;
    default:
      return false;
  }
}

// ---- what is shown

void CGUIDialogHadesScopes::Set(const char* name, const std::string& value)
{
  if (GetProperty(name).asString() != value)
    SetProperty(name, value);
}

void CGUIDialogHadesScopes::SetMeasurement(const char* value)
{
  if (m_measurement == value)
    return;
  m_measurement = value;
  SetProperty("hades.scopes.measurement", m_measurement);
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
  MakeWay();
  const unsigned int now = Now();
  Shown shown;
  if (HADES_SCOPES::Take(shown, m_generation))
  {
    const bool other = shown.state != m_shown.state || shown.late != m_shown.late || shown.output != m_shown.output;
    m_generation = shown.generation;
    Take(shown);
    m_wordsDue = true;
    if (other)
      m_wordsAt = 0;
  }
  if (m_wordsDue && (m_wordsAt == 0 || now - m_wordsAt >= WORDS_EVERY_MS))
  {
    m_wordsDue = false;
    m_wordsAt = std::max(now, 1u);
    Words();
  }
  // (the place in the film goes on, also while nothing is measured)
  if (const auto player = Player(); player && (TabOf(m_view) == 3 || m_view == View::ALL))
    if (const int64_t second = player->GetTime() / 1000; second != m_second)
    {
      m_second = second;
      m_arranged = false;
      m_changed = true;
    }
  if (m_hintUntil && static_cast<int>(now - m_hintUntil) >= 0)
  {
    m_hintUntil = 0;
    Words();
  }
  CGUIDialog::FrameMove();
}

void CGUIDialogHadesScopes::Take(const Shown& shown)
{
  m_shown = shown;
  static const Drawn NONE;
  const Drawn& drawn = shown.state == State::MEASURED && shown.drawn ? *shown.drawn : NONE;
  m_film.Take(drawn.film);
  m_display.Take(drawn.display);
  m_moved.Take(drawn.moved);
  m_stay.Take(drawn.stay);
  m_wave.Take(drawn.wave);
  m_cells.Take(drawn.cells);
  // (that of the whole film only where it was drawn again: it is the largest of them)
  static const WholeFilm NO_FILM;
  if (const WholeFilm& whole = drawn.whole ? *drawn.whole : NO_FILM; whole.serial != m_wholeSerial)
  {
    m_wholeSerial = whole.serial;
    m_filmPeak.Take(whole.filmPeak);
    m_displayPeak.Take(whole.displayPeak);
    m_average.Take(whole.average);
  }
  m_marks.Take(drawn.marks);
  m_shown.drawn.reset(); // (it is on the GPU)
  m_video = CRect(shown.videoX1, shown.videoY1, shown.videoX2, shown.videoY2);
  m_changed = true;
}

//! What Hades does with the light, as far as it knows: what was measured, and never what it is worth
std::string CGUIDialogHadesScopes::Sentence() const
{
  switch (m_shown.state)
  {
    case State::WAITING:
      return Text(60780);
    case State::NO_COMPUTE:
      return StringUtils::Format(Text(60771), m_shown.why);
    case State::OWN_PLANE:
      return Text(60770);
    case State::STOPPED:
      return Text(60772);
    default:
      break;
  }
  if (m_shown.late)
    return CGUIUtils::GetHadesString(63100, 57750);
  switch (TabOf(m_view))
  {
    case 1:
      return Text(67207);
    case 2:
      return Text(67231);
    case 3:
      return Text(67227);
    default:
      break;
  }
  if (m_shown.displayMaps && !m_shown.lowLatency)
    return Text(67225);
  if (!m_shown.hasInput)
    return Text(67226);
  const std::string from = StringUtils::Format("{} {}", Number(m_shown.verdict.from), m_shown.scale.percent ? "%" : "nits");
  switch (m_shown.verdict.told)
  {
    case Told::SAME:
      return Text(67218);
    case Told::BEYOND:
      return StringUtils::Format(Text(67235), StringUtils::Format("{} nits", Number(m_shown.limitNits)));
    case Told::LOWERS_ABOVE:
      return StringUtils::Format(Text(67217), from);
    case Told::LOWERS_ALL:
      return Text(67219);
    case Told::LIFTS_ALL:
      return Text(67220);
    case Told::LIFTS_BELOW:
      return StringUtils::Format(Text(67221), from);
    case Told::LOWERS_BELOW:
      return StringUtils::Format(Text(67222), from);
    case Told::LIFTS_ABOVE:
      return StringUtils::Format(Text(67223), from);
    case Told::LOWERS_SOME:
      return Text(67250);
    case Told::LIFTS_SOME:
      return Text(67251);
    case Told::CHANGES:
      return Text(67224);
    default:
      return {};
  }
}

void CGUIDialogHadesScopes::Numbers()
{
  const Shown& s = m_shown;
  const bool measured = s.state == State::MEASURED && s.outStats.valid;
  // what goes to a display that maps it is the film
  const bool own = s.displayMaps && !s.lowLatency;
  const bool whole = TabOf(m_view) == 3;
  const Signal& film = own && !s.hasInput ? s.output : s.input;
  const bool hasFilm = measured && (own || (s.hasInput && s.inStats.valid));
  const bool hasScreen = measured && !own;
  const Stats& in = own && !s.hasInput ? s.outStats : s.inStats;
  const double filmPeak = whole ? (own ? s.shownPeak : s.filmPeak) : in.peakNits;
  const double filmAverage = whole ? (own ? s.shownAverage : s.filmAverage) : AverageOf(film, in);
  const double screenPeak = whole ? s.shownPeak : s.outStats.peakNits;
  const double screenAverage = whole ? s.shownAverage : AverageOf(s.output, s.outStats);
  const auto say = [this](const char* name, bool has, const Signal& signal, double nits)
  { Set(name, has && nits >= 0.0 ? Number(ValueOf(signal, nits)) : std::string()); };
  say("hades.scopes.peak.film", hasFilm, film, filmPeak);
  say("hades.scopes.peak.screen", hasScreen, s.output, screenPeak);
  say("hades.scopes.average.film", hasFilm, film, filmAverage);
  say("hades.scopes.average.screen", hasScreen, s.output, screenAverage);
  const bool both = hasFilm && hasScreen;
  Set("hades.scopes.both", both ? "yes" : "");
  // (their headings, only over a figure)
  Set("hades.scopes.figures",
      (hasFilm && filmPeak >= 0.0) || (hasScreen && screenPeak >= 0.0) ? "yes" : "");
  // (each has its unit where they are not the same)
  Set("hades.scopes.unit.film", hasFilm && (!hasScreen || film.Hdr() != s.output.Hdr()) ? UnitOf(film) : "");
  Set("hades.scopes.unit.screen", hasScreen ? UnitOf(s.output) : "");
  // the picture as the settings saved would map it, where a picture profile changes them
  std::string peak, average;
  if (measured && !whole && s.compare == Compare::MEASURED && s.compareStats.valid)
  {
    peak = StringUtils::Format(Text(67234), Number(ValueOf(s.compareSignal, s.compareStats.peakNits)));
    average = StringUtils::Format(Text(67234), Number(ValueOf(s.compareSignal, AverageOf(s.compareSignal, s.compareStats))));
  }
  Set("hades.scopes.without.peak", peak);
  Set("hades.scopes.without.average", average);
}

void CGUIDialogHadesScopes::Words()
{
  const Shown& s = m_shown;
  const bool measured = s.state == State::MEASURED && s.outStats.valid;
  SetMeasurement(s.state == State::NO_COMPUTE  ? "no-compute"
                 : s.state == State::OWN_PLANE ? "separate-plane"
                 : s.state == State::STOPPED   ? "stopped"
                 : !measured                   ? "waiting"
                 : s.late                      ? "late"
                                               : "measured");
  constexpr std::array<uint32_t, 5> TITLES{67205, 67206, 67208, 67209, 67205};
  const auto player = Player();
  Set("hades.scopes.title", Text(TITLES[static_cast<size_t>(TabOf(m_view))]));
  Set("hades.scopes.paused", player && player->IsPausedPlayback() ? "yes" : "");
  Set("hades.scopes.say", Sentence());
  Set("hades.scopes.onscreen", Text(OnScreen(s)));
  Numbers();
  // where it is at a limit, and what is lost there
  std::string limit, lost;
  const auto part = [](double percent) { return Number(percent, percent >= 0.05 && percent < 10.0 ? 1 : 0); };
  if (measured && !s.clippingPending)
  {
    limit = StringUtils::Format(Text(67215), part(s.outStats.highPercent));
    if (s.lostPercent >= 0.05)
      lost = StringUtils::Format(Text(67216), part(s.lostPercent));
  }
  Set("hades.scopes.limit", limit);
  Set("hades.scopes.lost", lost);
  Set("hades.scopes.painted", m_paint && measured && !limit.empty() ? "yes" : "");
  // (the views that have no room for the sentence: why nothing is measured, here)
  const bool untold = (m_view == View::ALL || Shape() == Size::SMALL) && (!measured || s.late);
  Set("hades.scopes.pill", m_paint && measured
                               ? (limit.empty()  ? Text(60780)
                                  : lost.empty() ? limit
                                                 : limit + "   [COLOR FFFFDEB3]·[/COLOR]   " + lost)
                           : untold                                ? Sentence()
                           : m_hintUntil && Shape() != Size::SMALL ? Text(67233)
                                                                   : std::string());
  std::string shares, cuts;
  if (measured && s.shares.valid)
  {
    const auto [shadows, middle, highlights] = s.shares.Written();
    shares = StringUtils::Format(Text(67229), Number(shadows, 0), Number(middle, 0), Number(highlights, 0));
    const bool hdr = (s.hasInput && s.inStats.valid ? s.input : s.output).Hdr();
    const char* unit = hdr ? "nits" : "%";
    cuts = StringUtils::Format(Text(67230), Number(Rounded(s.shares.low)) + " " + unit,
                               Number(Rounded(s.shares.high)) + " " + unit);
  }
  Set("hades.scopes.shares", shares);
  Set("hades.scopes.cuts", cuts);
  // the colours: of each kind of screen, how much of them is inside
  constexpr std::array<const char*, 3> GAMUTS{"709", "p3", "2020"};
  const bool own = s.displayMaps && !s.lowLatency;
  for (size_t i = 0; i < GAMUTS.size(); ++i)
  {
    const auto inside = [&](const char* whose, double percent)
    {
      Set(StringUtils::Format("hades.scopes.inside.{}.{}", GAMUTS[i], whose).c_str(),
          measured && percent >= 0.0 ? Number(percent, 0) + " %" : std::string());
    };
    // (what goes to a display that maps it is the film)
    inside("film", own && s.inInside[i] < 0.0 ? s.outInside[i] : s.inInside[i]);
    inside("screen", own ? -1.0 : s.outInside[i]);
  }
  Set("hades.scopes.triangle", measured && s.triangle >= 0 ? GAMUTS[static_cast<size_t>(s.triangle)] : "");
  Set("hades.scopes.insidep3", measured && s.outInside[1] >= 0.0
                                   ? StringUtils::Format(Text(67232), "P3", Number(s.outInside[1], 0))
                                   : std::string());
  // the small print: the signals, the light that most of the picture is below, and what measuring costs
  std::string signals, clipped, cost, profile;
  if (measured)
  {
    // (of Dolby Vision that Hades maps, the film is the picture as composed, before its mapping)
    if (s.hasInput && !own)
      signals = (s.inputComposed ? CGUIUtils::GetHadesString(63250, 57840) + ": " : "") + SignalName(s.input) + "  ·  ";
    signals += SignalName(s.output);
    if (s.displayMaps && s.lowLatency)
      signals += "  ·  " + CGUIUtils::GetHadesString(63256, 57846);
    if (!s.clippingPending)
      clipped = StringUtils::Format(Text(60766), Number(s.outStats.highPercent, 1), Number(s.outStats.lowPercent, 1));
    cost = StringUtils::Format(Text(60773), s.intervalMs, s.samples) + "  ·  " +
           (s.gpuMs >= 0.0 ? StringUtils::Format(Text(60774), Number(s.gpuMs, 2), Number(s.cpuMs, 2))
                           : StringUtils::Format(Text(60775), Number(s.cpuMs, 2)));
    if (s.profilesOn)
      profile = s.profile.empty() ? Text(60779) : StringUtils::Format(Text(60778), s.profile, s.profileSettings);
  }
  Set("hades.scopes.signals", signals);
  Set("hades.scopes.below", Below(s));
  Set("hades.scopes.clipped", clipped);
  Set("hades.scopes.compare", Compared(s));
  Set("hades.scopes.cost", cost);
  Set("hades.scopes.profile", profile);
  m_arranged = false;
  m_changed = true;
}

// ---- where it goes

void CGUIDialogHadesScopes::Move(int control, float x, float y)
{
  if (CGUIControl* c = GetControl(control); c && (c->GetXPosition() != x || c->GetYPosition() != y))
    c->SetPosition(x, y);
}

//! There is something of the video itself at the bottom: its subtitles, or its bar with the controls
bool CGUIDialogHadesScopes::MakesRoom() const
{
  const auto player = Player();
  if (player && player->GetSubtitleCount() > 0 && player->GetSubtitleVisible())
    return true;
  auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  if (windows.IsWindowActive(WINDOW_DIALOG_VIDEO_OSD))
    return true;
  // (the bar of a skin is open all the time that a video plays, and may have nothing at the bottom: what it draws says it)
  const auto* bar = windows.GetDialog(WINDOW_DIALOG_SEEK_BAR);
  return bar && bar->IsDialogRunning() && bar->IsVisible() &&
         bar->GetRenderRegion().y2 > 0.6f * static_cast<float>(CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());
}

//! What the place of the plate depends on: whether it goes at the top, how far inside the picture, and the rows of the
//! screen that the picture is between
std::array<float, 4> CGUIDialogHadesScopes::Around() const
{
  // (inside the picture of a scope film on a screen of its shape: hades.osd.insetsteps, docs/skins.md)
  float inset = 0.0f;
  if (const auto* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_HOME))
    for (const std::string& step : StringUtils::Split(home->GetProperty("hades.osd.insetsteps").asString(), '_'))
      inset += static_cast<float>(std::atoi(step.c_str()));
  const float unit = 1080.0f / std::max(1.0f, static_cast<float>(CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight()));
  const float first = m_video.IsEmpty() ? 0.0f : m_video.y1 * unit, last = m_video.IsEmpty() ? 1080.0f : m_video.y2 * unit;
  return {MakesRoom() ? 1.0f : 0.0f, inset, first, last};
}

CRect CGUIDialogHadesScopes::PlateAt(const std::array<float, 4>& by) const
{
  const float tall = m_size == Size::LARGE || TabOf(m_view) == 4 ? PLATE_LARGE
                     : TabOf(m_view) == 2                         ? PLATE_COLOURS
                                                                  : PLATE_TALL;
  const float top = by[0] > 0.0f ? MARGIN + by[1] : 1080.0f - MARGIN - by[1] - tall;
  return {PLATE_LEFT, top, PLATE_LEFT + PLATE_WIDE, top + tall};
}

//! In a corner: inside the picture, and out of the way of what is at its bottom
CRect CGUIDialogHadesScopes::CornerAt(int corner, const std::array<float, 4>& by)
{
  const bool right = corner == 2 || corner == 4, foot = corner >= 3 && by[0] == 0.0f;
  const float in = std::max(by[1], 0.0f), left = right ? 1920.0f - MARGIN - CORNER_WIDE : MARGIN;
  const float top = foot ? std::min(by[3], 1080.0f - in) - 32.0f - CORNER_TALL : std::max(by[2], in) + 32.0f;
  return {left, top, left + CORNER_WIDE, top + CORNER_TALL};
}

//! What is seen of a window, of those of its controls that are of a part of the screen: a skin may darken all of it behind
//! one, with a button there that closes it
CRect CGUIDialogHadesScopes::SeenOf(const CGUIControlGroup& group, const CRect& screen)
{
  CRect seen;
  for (const CGUIControl* child : group.Children())
  {
    if (!child->IsVisible())
      continue;
    const CRect region =
        child->IsGroup() ? SeenOf(static_cast<const CGUIControlGroup&>(*child), screen) : child->GetRenderRegion();
    if (!region.IsEmpty() && (region.Width() < screen.Width() || region.Height() < screen.Height()))
      seen.Union(region);
  }
  return seen;
}

//! Another window is open over the video: its settings, the picture by hand, a list. The plate gives it its place and goes
//! on in a corner that is free, where what is changed there is seen; where none is, and under the player information, which
//! takes the screen, it is not drawn until that window closes. What the user chose stays as it is
void CGUIDialogHadesScopes::MakeWay()
{
  const auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  const auto& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const CRect screen(0.0f, 0.0f, std::max(1.0f, static_cast<float>(gfx.GetWidth())),
                     std::max(1.0f, static_cast<float>(gfx.GetHeight())));
  const float across = 1920.0f / screen.Width(), down = 1080.0f / screen.Height();
  bool everything = false;
  std::vector<CRect> taken;
  for (const int id : windows.GetActiveDialogs())
  {
    // (the bar of the video has MakesRoom(), and what turns while something is waited for is no window to read)
    if (id == WINDOW_DIALOG_HADES_SCOPES || id == WINDOW_DIALOG_VIDEO_OSD || id == WINDOW_DIALOG_BUSY ||
        id == WINDOW_DIALOG_BUSY_NOCANCEL)
      continue;
    everything |= id == WINDOW_DIALOG_PLAYER_PROCESS_INFO || id == WINDOW_DIALOG_HADES_PLAYER_INFO;
    const auto* other = windows.GetWindow(id);
    if (!other || !other->IsModalDialog())
      continue;
    if (const CRect region = SeenOf(*other, screen); !region.IsEmpty())
      taken.emplace_back(region.x1 * across, region.y1 * down, region.x2 * across, region.y2 * down);
  }
  Aside aside = everything ? Aside::HIDDEN : Aside::NO;
  int corner = m_corner;
  if (!everything && !taken.empty())
  {
    const std::array<float, 4> by = Around();
    const auto free = [&taken](const CRect& place)
    {
      return std::ranges::none_of(taken, [&place](const CRect& other)
                                  { return place.x1 < other.x2 && other.x1 < place.x2 && place.y1 < other.y2 && other.y1 < place.y2; });
    };
    if (!free(m_size == Size::SMALL ? CornerAt(m_corner, by) : PlateAt(by)))
    {
      const std::array<int, 5> corners{m_corner, 1, 3, 2, 4};
      const auto* place = std::ranges::find_if(corners, [&](int at) { return free(CornerAt(at, by)); });
      aside = place == corners.end() ? Aside::HIDDEN : Aside::SMALL;
      if (aside == Aside::SMALL)
        corner = *place;
    }
  }
  if (aside == m_aside && corner == m_asideCorner)
    return;
  m_aside = aside;
  m_asideCorner = corner;
  for (const int control : {PLATE, CORNER, PILL})
    if (CGUIControl* c = GetControl(control))
      c->SetVisible(m_aside != Aside::HIDDEN);
  Changed();
}

void CGUIDialogHadesScopes::Arrange()
{
  const std::array<float, 4> by = Around();
  if (m_arranged && by == m_placed)
    return;
  m_arranged = true;
  m_placed = by;
  m_changed = true;
  const CRect plate = PlateAt(by), small = CornerAt(Corner(), by);
  Move(PLATE, plate.x1, plate.y1);
  if (CGUIControl* back = GetControl(PLATE_BACK))
    back->SetHeight(plate.Height());
  if (TabOf(m_view) == 4)
    Move(NUMBERS, 1384.0f, 88.0f);
  else
    Move(NUMBERS, 36.0f, 154.0f);
  Move(CORNER, small.x1, small.y1);
  ArrangeTabs();
  ArrangeNames();
  ArrangeWords();
  ArrangePill();
}

void CGUIDialogHadesScopes::ArrangeTabs()
{
  auto* back = GetControl(TABS_BACK);
  auto* on = GetControl(TABS_ON);
  if (!back || !on)
    return;
  constexpr float INSIDE = 22.0f, GAP = 6.0f, EDGE = 5.0f;
  std::array<float, 5> wide{};
  float all = 2.0f * EDGE + 4.0f * GAP;
  for (int i = 0; i < 5; ++i)
    if (const auto* tab = dynamic_cast<CGUILabelControl*>(GetControl(TAB_FIRST + i)))
      all += wide[static_cast<size_t>(i)] = 2.0f * INSIDE + WideOf(tab->GetLabelInfo().font, Text(67200 + i));
  float x = PLATE_WIDE - 24.0f - all;
  back->SetPosition(x, back->GetYPosition());
  back->SetWidth(all);
  x += EDGE;
  for (int i = 0; i < 5; ++i)
  {
    auto* tab = dynamic_cast<CGUILabelControl*>(GetControl(TAB_FIRST + i));
    if (!tab)
      continue;
    const float w = wide[static_cast<size_t>(i)];
    const bool here = i == TabOf(m_view);
    tab->SetPosition(x, tab->GetYPosition());
    tab->SetWidth(w);
    tab->SetLabel(StringUtils::Format("[COLOR {}]{}[/COLOR]", here ? "FF0B0B0D" : "FFD9DBE0", Text(67200 + i)));
    if (here)
    {
      on->SetPosition(x, on->GetYPosition());
      on->SetWidth(w);
    }
    x += w + GAP;
  }
  ArrangeLegend(back->GetXPosition() - 24.0f);
}

//! Over the graph that it is of, or after the title where that is longer; the two bars of a pause after the title
void CGUIDialogHadesScopes::ArrangeLegend(float end)
{
  auto* legend = GetControl(LEGEND);
  const auto* title = dynamic_cast<const CGUILabelControl*>(GetControl(TITLE));
  CGUIFont* font = g_fontManager.GetFont("HadesScopeLabel", false);
  if (!legend || !title || !font)
    return;
  // (each with its dot, and room between two of them: as the row in DialogHadesScopes.xml has them)
  constexpr float DOT = 24.0f, APART = 28.0f;
  float wide = 0.0f;
  const auto has = [this](const char* name) { return !GetProperty(name).asString().empty(); };
  for (const auto& [name, there] : {std::pair{"hades.scopes.infilm", has("hades.scopes.peak.film")},
                                    {"hades.scopes.onscreen", has("hades.scopes.peak.screen")},
                                    {"hades.scopes.averages", TabOf(m_view) == 3}})
    if (there)
      wide += (wide > 0.0f ? APART : 0.0f) + DOT + WideOf(font, GetProperty(name).asString());
  float said = 36.0f + WideOf(title->GetLabelInfo().font, GetProperty("hades.scopes.title").asString());
  if (auto* paused = GetControl(PAUSED))
  {
    paused->SetPosition(said + 16.0f, paused->GetYPosition());
    said += 16.0f + paused->GetWidth();
  }
  const float x = std::min(std::max(520.0f, said + 32.0f), std::max(said + 16.0f, end - wide));
  legend->SetPosition(x, legend->GetYPosition());
  legend->SetWidth(std::max(1.0f, end - x));
}

//! Which triangles of this chart have their name beside them, as the window has it
std::array<bool, 3> CGUIDialogHadesScopes::NamedIn(int chart)
{
  return {GetControl(chart + NAMES) != nullptr, GetControl(chart + NAMES + 1) != nullptr, GetControl(chart + NAMES + 2) != nullptr};
}

//! Beside the green corner of its triangle
void CGUIDialogHadesScopes::ArrangeNames()
{
  for (const auto& [graph, charts] : PLACES)
    for (const int control : charts)
    {
      const auto* chart = graph == Graph::COLOURS ? GetControl(control) : nullptr;
      if (!chart)
        continue;
      const ChartPlace at(static_cast<int>(std::lround(chart->GetWidth())), static_cast<int>(std::lround(chart->GetHeight())));
      for (int i = 0; i < 3; ++i)
        if (auto* name = GetControl(control + NAMES + i))
        {
          const NamePlace place = NameOf(at, static_cast<size_t>(i), NamedIn(control), NAMES_TALL);
          name->SetPosition(chart->GetXPosition() + static_cast<float>(place.name),
                            chart->GetYPosition() + static_cast<float>(place.y) - name->GetHeight() / 2.0f);
        }
    }
}

void CGUIDialogHadesScopes::ArrangePill()
{
  const std::string text = GetProperty("hades.scopes.pill").asString();
  auto* back = GetControl(PILL_BACK);
  auto* words = dynamic_cast<CGUILabelControl*>(GetControl(PILL_WORDS));
  if (!back || !words || text.empty())
    return;
  std::string plain = text;
  CGUITextLayout::Filter(plain);
  const bool painted = !GetProperty("hades.scopes.painted").asString().empty();
  const float first = PILL_EDGE + (painted ? PILL_HATCHED : 0.0f);
  const float wide = std::min(first + WideOf(words->GetLabelInfo().font, plain) + PILL_EDGE, PLATE_WIDE);
  words->SetPosition(first, words->GetYPosition());
  back->SetWidth(wide);
  if (Shape() == Size::SMALL)
  {
    const auto* corner = GetControl(CORNER);
    if (!corner)
      return;
    const bool right = Corner() == 2 || Corner() == 4, above = corner->GetYPosition() > 540.0f;
    Move(PILL, right ? 1920.0f - MARGIN - wide : MARGIN,
         above ? corner->GetYPosition() - PILL_GAP - PILL_TALL : corner->GetYPosition() + CORNER_TALL + PILL_GAP);
    return;
  }
  const auto* plate = GetControl(PLATE);
  const auto* plateBack = GetControl(PLATE_BACK);
  if (!plate || !plateBack)
    return;
  const bool above = plate->GetYPosition() + plateBack->GetHeight() / 2.0f > 540.0f;
  // (what is said of the picture is on it; the keys, by the plate that they are of)
  if (const float top = std::max(m_placed[1], m_placed[2]) + 32.0f;
      painted && above && top + PILL_TALL + PILL_GAP < plate->GetYPosition())
    Move(PILL, PLATE_LEFT + PLATE_WIDE - wide, top);
  else
    Move(PILL, PLATE_LEFT + PLATE_WIDE - wide,
       above ? plate->GetYPosition() - PILL_GAP - PILL_TALL : plate->GetYPosition() + plateBack->GetHeight() + PILL_GAP);
}

//! The words along the scale of each graph, where their light is
void CGUIDialogHadesScopes::ArrangeWords()
{
  const Shown& s = m_shown;
  const bool measured = s.state == State::MEASURED && s.outStats.valid;
  const auto player = Player();
  const double length = player ? std::max(static_cast<double>(player->GetTotalTime()) / 1000.0, s.lastSecond + 1.0) : 0.0;
  const double now = player ? static_cast<double>(player->GetTime()) / 1000.0 : 0.0;
  const auto format = length >= 3600.0 ? TIME_FORMAT_HH_MM : TIME_FORMAT_MM_SS;
  // (each unit goes right after its number)
  for (const auto& [control, name] : {std::pair{NUMBER_BIG, "hades.scopes.peak.film"},
                                      std::pair{SCREEN_BIG, "hades.scopes.peak.screen"},
                                      std::pair{NUMBER_MIDDLE, "hades.scopes.average.film"},
                                      std::pair{SCREEN_MIDDLE, "hades.scopes.average.screen"},
                                      std::pair{NUMBER_CORNER, "hades.scopes.peak.film"},
                                      std::pair{SCREEN_CORNER, "hades.scopes.peak.screen"}})
    if (auto* number = dynamic_cast<CGUILabelControl*>(GetControl(control)))
      number->SetWidth(std::max(1.0f, std::ceil(WideOf(number->GetLabelInfo().font, GetProperty(name).asString()))));
  for (Place& place : m_places)
  {
    const CGUIControl* at = GetControl(place.control);
    if (!at)
      continue;
    const float x = at->GetXPosition(), y = at->GetYPosition(), w = at->GetWidth(), h = at->GetHeight();
    size_t used = 0;
    std::vector<std::pair<float, float>> taken;
    //! \return whether there is room for it, from a to b along the graph
    const auto room = [&](float a, float b)
    {
      if (std::ranges::any_of(taken, [&](const auto& t) { return a < t.second && b > t.first; }))
        return false;
      taken.emplace_back(a, b);
      return true;
    };
    const auto put = [&](const std::string& text, float px, float py)
    {
      if (used >= place.ticks.size())
        return;
      CGUILabelControl* label = place.ticks[used++];
      label->SetLabel(text);
      label->SetPosition(px, py);
      label->SetVisible(true, true);
    };
    const auto accent = [&](const std::string& text, float px, float py)
    {
      if (!place.accent)
        return;
      place.accent->SetLabel(text);
      if (!text.empty())
        place.accent->SetPosition(px, py);
    };
    // (in a corner a graph has no words along its scale)
    const CGUILabelControl* tick = place.ticks.empty() ? nullptr : place.ticks.front();
    CGUIFont* font = tick ? tick->GetLabelInfo().font : nullptr;
    const float tickWide = tick ? tick->GetWidth() : 0.0f, tickTall = tick ? tick->GetHeight() : 0.0f;
    const float tickX = tick ? tick->GetXPosition() : 0.0f, tickY = tick ? tick->GetYPosition() : 0.0f;
    const double reaches = measured ? ReachOf(s) : 0.0;
    const bool limit = reaches > 0.0;
    const auto name = [&](double value) { return Number(value) + (s.scale.percent ? " %" : ""); };
    const auto placeOf = [&](double value)
    { return static_cast<float>(s.scale.percent ? value / 100.0 : NitsToPq(value) / NitsToPq(s.scale.topNits)); };
    if (measured && place.graph == Graph::LIGHT)
    {
      // the round ones first: the others where there is room
      auto ticks = TicksOf(s.scale);
      std::ranges::stable_sort(ticks, [](double a, double b)
                               { return (a == 100.0 || a == 1.0 || a == 1000.0) && !(b == 100.0 || b == 1.0 || b == 1000.0); });
      for (const double value : ticks)
      {
        constexpr float BESIDE = 5.0f;
        const float half = WideOf(font, name(value)) / 2.0f + BESIDE;
        const float middle = std::clamp(x + placeOf(value) * w, x + half - BESIDE, x + w - half + BESIDE);
        if (room(middle - half, middle + half))
          put(name(value), middle - tickWide / 2.0f, tickY);
      }
      // (beside its line, on the side that has room)
      const std::string here = limit ? Text(s.output.Hdr() ? 67214 : 67247) : std::string();
      const float reach = x + placeOf(reaches) * w;
      const float words = place.accent ? WideOf(place.accent->GetLabelInfo().font, here) : 0.0f;
      // (nothing else is just after the graph)
      constexpr float SPARE = 32.0f;
      const bool after = reach + 12.0f + words <= x + w + SPARE;
      place.over = limit && (!after || s.verdict.told == Told::BEYOND);
      const float gap = place.over ? 22.0f : 12.0f;
      accent(here, after ? reach + gap : reach - gap - words, place.accent ? place.accent->GetYPosition() : 0.0f);
    }
    else if (measured && place.graph == Graph::WAVE)
    {
      const auto level = [&](double value) { return y + h * (1.0f - placeOf(value)); };
      if (limit && room(level(reaches) - 13.0f, level(reaches) + 13.0f))
        accent(s.output.Hdr() ? name(reaches) : "100 %", place.accent ? place.accent->GetXPosition() : 0.0f,
               level(reaches) - tickTall / 2.0f);
      else
        accent({}, 0.0f, 0.0f);
      for (const double value : TicksOf(s.scale))
        if (room(level(value) - 13.0f, level(value) + 13.0f))
          put(name(value), tickX, level(value) - tickTall / 2.0f);
    }
    else if (measured && place.graph == Graph::FILM && length > 0.0)
    {
      const auto time = [&](double seconds) { return StringUtils::SecondsToTimeString(static_cast<long>(seconds), format); };
      const auto mark = [&](double seconds, const std::string& text, bool warm)
      {
        const float half = WideOf(font, text) / 2.0f + 8.0f;
        const float middle = std::clamp(x + static_cast<float>(seconds / length) * w, x + half - 8.0f, x + w - half + 8.0f);
        if (!room(middle - half, middle + half))
          return;
        if (warm)
          accent(text, middle - (place.accent ? place.accent->GetWidth() : 0.0f) / 2.0f,
                 place.accent ? place.accent->GetYPosition() : 0.0f);
        else
          put(text, middle - tickWide / 2.0f, tickY);
      };
      mark(std::min(now, length), time(now), true);
      mark(0.0, time(0), false);
      mark(length, time(length), false);
      // what nobody has seen: said in the middle of it, where there is room
      if (s.lastSecond >= 0)
        mark((s.lastSecond + length) / 2.0, Text(67228), false);
    }
    else if (place.accent)
      accent({}, 0.0f, 0.0f);
    for (size_t i = used; i < place.ticks.size(); ++i)
      place.ticks[i]->SetVisible(false, true);
  }
}

CRect CGUIDialogHadesScopes::RegionOf(int control)
{
  const CGUIControl* c = GetControl(control);
  if (!c)
    return {};
  for (const CGUIControl* up = c; up; up = up->GetParentControl())
    if (!up->IsVisible())
      return {};
  return c->GetRenderRegion();
}

const CGUIDialogHadesScopes::Place* CGUIDialogHadesScopes::Shows(Graph graph)
{
  for (const Place& place : m_places)
    if (place.graph == graph && !RegionOf(place.control).IsEmpty())
      return &place;
  return nullptr;
}

//! The graphs that are seen, at the size that they have on the screen
void CGUIDialogHadesScopes::AskFor()
{
  Want want;
  const float tall = static_cast<float>(CServiceBroker::GetWinSystem()->GetGfxContext().GetHeight());
  for (const auto& [graph, controls] : PLACES)
    if (const Place* place = Shows(graph))
    {
      const CRect region = RegionOf(place->control);
      want.Of(graph) = {static_cast<int>(std::lround(region.Width())), static_cast<int>(std::lround(region.Height()))};
    }
  if (Paints())
    want.Of(Graph::MARKS) = {std::clamp(static_cast<int>(m_video.Width() / 2.0f), 1, 960),
                             std::clamp(static_cast<int>(m_video.Height() / 2.0f), 1, 540)};
  want.mode = m_view == View::WAVE_LUMA ? WaveMode::LUMA : m_view == View::WAVE_APART ? WaveMode::PARADE : WaveMode::RGB;
  want.wide = 1.7 * static_cast<double>(tall) / 1080.0;
  if (const auto settings = Settings())
    want.fixedScale = settings->GetInt(CSettings::SETTING_VIDEOPLAYER_HADESSCOPESSCALE) == 1;
  if (const auto player = Player())
    want.length = std::floor(static_cast<double>(player->GetTotalTime()) / 1000.0);
  HADES_SCOPES::Show(want);
}

void CGUIDialogHadesScopes::DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  if (!m_closing)
    Arrange();
  CGUIDialog::DoProcess(currentTime, dirtyregions);
  if (!m_closing)
    AskFor();
  // new pictures: their places are drawn again (the interface is otherwise kept as it was)
  if (!m_changed)
    return;
  m_changed = false;
  for (const int control : {PLATE_BACK, CORNER, PILL_BACK})
    if (const CRect region = RegionOf(control); !region.IsEmpty())
      dirtyregions.emplace_back(region);
  if (Shape() == Size::SMALL)
    if (const Place* place = Shows(Graph::LIGHT))
      dirtyregions.emplace_back(RegionOf(place->control));
  // (also as it goes under another window: what it painted goes with it)
  if (m_paint && !m_video.IsEmpty())
    dirtyregions.emplace_back(m_video);
}

// ---- drawn

//! The film above, the screen below, and where each light goes between them; or the only one there is
void CGUIDialogHadesScopes::DrawLight(const CRect& where, uint32_t alpha)
{
  if (!BothLights())
  {
    m_film.Draw(where, Faded(FILM, alpha));
    m_display.Draw(where, Faded(SCREEN, alpha));
    return;
  }
  const float up = where.Height() * static_cast<float>(LIGHT_SIDE), pixel = where.Height() / 200.0f;
  const CRect film(where.x1, where.y1, where.x2, where.y1 + up), screen(where.x1, where.y2 - up, where.x2, where.y2);
  const CRect between(where.x1, film.y2 + pixel, where.x2, screen.y1 - pixel);
  m_stay.Draw(between, Faded(0x2AFFFFFF, alpha));
  m_moved.Draw(between, Faded(0xC0FFDEB3, alpha));
  m_film.Draw(film, Faded(FILM, alpha));
  m_display.Draw(screen, Faded(SCREEN, alpha));
}

//! Where the words of the scale are, and how far the screen reaches
void CGUIDialogHadesScopes::DrawTicks(const CRect& where, bool across, uint32_t alpha)
{
  const Shown& s = m_shown;
  const float line = std::max(1.0f, std::round(where.Height() / 220.0f));
  const auto placeOf = [&](double value)
  { return static_cast<float>(s.scale.percent ? value / 100.0 : NitsToPq(value) / NitsToPq(s.scale.topNits)); };
  for (const double value : TicksOf(s.scale))
    if (across)
    {
      const float x = std::round(where.x1 + placeOf(value) * where.Width());
      CGUITexture::DrawQuad(CRect(x, where.y2, x + line, where.y2 + 6.0f * line), Faded(0x48FFFFFF, alpha));
    }
    else
    {
      const float y = std::round(where.y2 - placeOf(value) * where.Height());
      CGUITexture::DrawQuad(CRect(where.x1, y, where.x2, y + line), Faded(0x18FFFFFF, alpha));
    }
  const double reaches = ReachOf(s);
  if (reaches <= 0.0)
    return;
  if (across)
  {
    const float x = std::round(where.x1 + placeOf(reaches) * where.Width());
    const float dash = 4.0f * line;
    const float tall = where.Height() * (BothLights() ? static_cast<float>(LIGHT_SIDE) : 1.0f);
    for (float y = where.y2 - tall; y < where.y2; y += 2.2f * dash)
      CGUITexture::DrawQuad(CRect(x, y, x + 1.5f * line, std::min(y + dash, where.y2)), Faded(WARM, alpha));
  }
  else
  {
    const float y = std::round(where.y2 - placeOf(reaches) * where.Height());
    CGUITexture::DrawQuad(CRect(where.x1, y, where.x2, y + 1.5f * line), Faded(0x90FFDEB3, alpha));
  }
}

//! A bar with its ends round, or square where another one follows
void CGUIDialogHadesScopes::DrawBar(const CRect& where, uint32_t colour, bool roundFirst, bool roundLast)
{
  const float round = where.Height() / 2.0f;
  if (where.Width() < 2.0f * round)
  {
    if (where.Width() > 0.0f && roundFirst && roundLast)
      m_dot.Draw(CRect(where.x1, where.y1, where.x1 + 2.0f * round, where.y2), colour);
    else
      CGUITexture::DrawQuad(where, colour);
    return;
  }
  const float a = where.x1 + (roundFirst ? round : 0.0f), b = where.x2 - (roundLast ? round : 0.0f);
  if (roundFirst)
    m_dot.DrawHalf(CRect(where.x1, where.y1, a, where.y2), colour, false);
  CGUITexture::DrawQuad(CRect(a, where.y1, b, where.y2), colour);
  if (roundLast)
    m_dot.DrawHalf(CRect(b, where.y1, where.x2, where.y2), colour, true);
}

void CGUIDialogHadesScopes::DrawColours(int control, uint32_t alpha)
{
  const CRect where = RegionOf(control);
  const std::pair size{static_cast<int>(std::lround(where.Width())), static_cast<int>(std::lround(where.Height()))};
  if (size != m_frameSize)
  {
    Mask frame;
    frame.Reset(size.first, size.second);
    const float pixels = where.Height() / std::max(1.0f, GetControl(control)->GetHeight());
    DrawChartFrame(frame, std::max(1.4, size.second / 190.0), NamedIn(control), NAMES_TALL * pixels);
    m_frame.Take(frame);
    m_frameSize = size;
  }
  const ChartPlace at(size.first, size.second);
  m_cells.Draw(CRect(where.x1 + static_cast<float>(at.X(0.0)), where.y1 + static_cast<float>(at.Y(CIE_Y_SPAN)),
                     where.x1 + static_cast<float>(at.X(CIE_X_SPAN)), where.y1 + static_cast<float>(at.Y(0.0))),
               Faded(0xFFFFFFFF, alpha));
  m_frame.Draw(where, Faded(SCREEN, alpha));
  for (int i = 0; i < 3; ++i)
    if (const CRect dot = RegionOf(control + NAMES_DOT + i); !dot.IsEmpty())
    {
      const float middle = (dot.y1 + dot.y2) / 2.0f, half = dot.Width() / 2.0f;
      m_dot.Draw(CRect(dot.x1, middle - half, dot.x2, middle + half), Faded(SCREEN, alpha));
    }
}

void CGUIDialogHadesScopes::DrawFilm(const CRect& where, uint32_t alpha)
{
  const auto player = Player();
  const double total = player ? static_cast<double>(player->GetTotalTime()) / 1000.0 : 0.0;
  const double length = std::max(total, m_shown.lastSecond + 1.0);
  const float line = std::max(1.0f, std::round(where.Height() / 200.0f));
  CGUITexture::DrawQuad(CRect(where.x1, where.y2 - 2.0f * line, where.x2, where.y2), Faded(FAINT, alpha));
  m_filmPeak.Draw(where, Faded(0xFF8E99AD, alpha));
  // (what goes to a display that maps it is the film)
  m_displayPeak.Draw(where, Faded(m_shown.displayMaps && !m_shown.lowLatency ? 0xFF8E99AD : SCREEN, alpha));
  m_average.Draw(where, Faded(WARM, alpha));
  if (length <= 0.0 || !player)
    return;
  const auto across = [&](double seconds)
  { return std::round(where.x1 + static_cast<float>(std::clamp(seconds / length, 0.0, 1.0)) * where.Width()); };
  // the chapters, as notches under the film
  for (int chapter = 2; chapter <= std::min(player->GetChapterCount(), 200); ++chapter)
    if (const int64_t at = player->GetChapterPos(chapter); at > 0)
      CGUITexture::DrawQuad(CRect(across(static_cast<double>(at)), where.y2 + line, across(static_cast<double>(at)) + line,
                                  where.y2 + 6.0f * line),
                            Faded(0x90A9AEB8, alpha));
  const float x = across(static_cast<double>(player->GetTime()) / 1000.0), half = 5.0f * line;
  CGUITexture::DrawQuad(CRect(x - line, where.y1, x + line, where.y2), Faded(WARM, alpha));
  m_dot.Draw(CRect(x - half, where.y1 - half, x + half, where.y1 + half), Faded(WARM, alpha));
}

void CGUIDialogHadesScopes::Render()
{
  CGraphicContext& gfx = CServiceBroker::GetWinSystem()->GetGfxContext();
  const RENDER_ORDER order = gfx.GetRenderOrder();
  // the pictures blend: drawn in the pass from back to front, over the window's own controls (as
  // CGUIWindowScreensaverDim draws its quad)
  const bool blends = order != RENDER_ORDER_FRONT_TO_BACK;
  const auto whole = [&] { gfx.SetRenderOrder(order == RENDER_ORDER_BACK_TO_FRONT ? RENDER_ORDER_ALL_BACK_TO_FRONT : order); };
  // (faded with the window as it opens and closes)
  const uint32_t alpha = gfx.MergeAlpha(0xFFFFFFFF) >> 24;
  // where the picture is at a limit: on it, in the pixels of the output (as the interface's), and under the window
  if (blends && Paints() && m_marks.texture && m_shown.state == State::MEASURED && m_shown.outStats.valid)
  {
    whole();
    // (each stroke with its shade beside it: seen on the brightest of a picture too, which is where most of them are)
    const float beside = std::max(m_video.Width() / 960.0f, 2.0f);
    m_marks.Draw(CRect(m_video.x1 + beside, m_video.y1, m_video.x2 + beside, m_video.y2), Faded(0xC0101014, alpha));
    m_marks.Draw(m_video, Faded(WARM, alpha));
    gfx.SetRenderOrder(order);
  }
  CGUIDialog::Render();
  if (!blends)
    return;
  whole();
  if (!m_dot.texture)
  {
    Mask dot;
    dot.Reset(28, 28);
    // (to its very edges: it is the round end of a bar too)
    DrawStroke(dot, 13.99, 14.0, 14.01, 14.0, 28.0, 1.0);
    m_dot.Take(dot);
  }
  if (!m_arrow.texture)
  {
    Mask arrow;
    arrow.Reset(80, 48);
    DrawStroke(arrow, 6.0, 24.0, 73.0, 24.0, 5.0, 1.0);
    DrawStroke(arrow, 55.0, 7.0, 73.0, 24.0, 5.0, 1.0);
    DrawStroke(arrow, 55.0, 41.0, 73.0, 24.0, 5.0, 1.0);
    m_arrow.Take(arrow);
  }
  // (in the middle of their row, as its words)
  const auto middle = [](const CRect& of, float tall)
  { return CRect(of.x1, (of.y1 + of.y2 - tall) / 2.0f, of.x2, (of.y1 + of.y2 + tall) / 2.0f); };
  for (const int control : {ARROW_BIG, ARROW_MIDDLE, ARROW_CORNER})
    if (const CRect region = RegionOf(control); !region.IsEmpty())
    {
      // (with room at both sides, which its place has)
      const float part = region.Width() / 6.0f;
      m_arrow.Draw(middle(CRect(region.x1 + part, region.y1, region.x2 - part, region.y2), 2.4f * part), Faded(WARM, alpha));
    }
  if (const CRect region = RegionOf(PAUSED); !region.IsEmpty())
    for (const float x : {region.x1, region.x2 - 0.36f * region.Width()})
      CGUITexture::DrawQuad(CRect(x, region.y1, x + 0.36f * region.Width(), region.y2), Faded(0xFFA9AEB8, alpha));
  if (const CRect region = RegionOf(PILL_HATCH); !region.IsEmpty())
  {
    if (!m_hatch.texture)
    {
      Mask hatch;
      hatch.Reset(40, 40);
      DrawHatch(hatch);
      m_hatch.Take(hatch);
    }
    m_hatch.Draw(region, Faded(WARM, alpha));
  }
  for (const auto& [control, colour] : DOTS)
    if (const CRect region = RegionOf(control); !region.IsEmpty())
      m_dot.Draw(middle(region, region.Width()), Faded(colour, alpha));
  if (m_shown.state == State::MEASURED && m_shown.outStats.valid)
  {
    if (const Place* place = Shows(Graph::LIGHT))
    {
      DrawLight(RegionOf(place->control), alpha);
      if (!place->ticks.empty())
        DrawTicks(RegionOf(place->control), true, alpha);
      // (where the words of the reach have light behind them: on a ground of their own, and drawn after it)
      if (place->over && place->accent && place->accent->IsVisible())
      {
        const CRect words = place->accent->GetRenderRegion();
        const float edge = words.Height() / 2.0f, over = edge / 8.0f;
        DrawBar(CRect(std::round(words.x1 - edge), std::round(words.y1 - over), std::round(words.x2 + edge),
                      std::round(words.y2 + over)),
                Faded(0xF2111217, alpha));
        gfx.SetRenderOrder(order);
        place->accent->DoRender();
        whole();
      }
    }
    if (const Place* place = Shows(Graph::WAVE))
    {
      if (!place->ticks.empty())
        DrawTicks(RegionOf(place->control), false, alpha);
      const CRect wave = RegionOf(place->control);
      m_wave.Draw(wave, Faded(0xFFFFFFFF, alpha));
      if (m_view == View::WAVE_APART)
        for (int i = 1; i < 4; ++i)
        {
          const float x = std::round(wave.x1 + wave.Width() * static_cast<float>(i) / 4.0f);
          CGUITexture::DrawQuad(CRect(x - 2.0f, wave.y1, x + 2.0f, wave.y2), Faded(0xFF111217, alpha));
        }
    }
    if (const Place* place = Shows(Graph::COLOURS))
      DrawColours(place->control, alpha);
    if (const Place* place = Shows(Graph::FILM))
      DrawFilm(RegionOf(place->control), alpha);
    // how much of the film's colour, and of what goes out, is inside each kind of screen
    for (const int first : GAMUT_BARS)
      for (int i = 0; i < 3; ++i)
        if (CRect bar = RegionOf(first + i); !bar.IsEmpty())
        {
          // (what goes to a display that maps it is the film)
          const bool own = m_shown.displayMaps && !m_shown.lowLatency;
          const double in = m_shown.inInside[static_cast<size_t>(i)], out = m_shown.outInside[static_cast<size_t>(i)];
          const float thick = bar.Height() * 0.25f;
          const auto draw = [&](float y, double percent, uint32_t colour)
          {
            if (percent < 0.0)
              return;
            DrawBar(CRect(bar.x1, y, bar.x2, y + thick), Faded(FAINT, alpha));
            DrawBar(CRect(bar.x1, y, bar.x1 + bar.Width() * static_cast<float>(std::min(percent, 100.0) / 100.0), y + thick),
                    Faded(colour, alpha));
          };
          draw(bar.y1, own && in < 0.0 ? out : in, FILM);
          draw(bar.y2 - thick, own ? -1.0 : out, SCREEN);
        }
    if (const CRect bar = RegionOf(SHARES); !bar.IsEmpty() && m_shown.shares.valid)
    {
      const float gap = std::max(1.0f, bar.Height() / 5.0f);
      const float a = bar.x1 + bar.Width() * static_cast<float>(m_shown.shares.shadows / 100.0);
      const float b = bar.x2 - bar.Width() * static_cast<float>(m_shown.shares.highlights / 100.0);
      DrawBar(CRect(bar.x1, bar.y1, std::max(bar.x1, a - gap), bar.y2), Faded(0xFF5B6475, alpha), true, false);
      DrawBar(CRect(a, bar.y1, std::max(a, b - gap), bar.y2), Faded(FILM, alpha), false, false);
      DrawBar(CRect(b, bar.y1, bar.x2, bar.y2), Faded(SCREEN, alpha), false, true);
    }
  }
  gfx.SetRenderOrder(order);
}
