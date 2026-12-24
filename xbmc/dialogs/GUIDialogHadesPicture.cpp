/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesPicture.h"

#include "GUIDialogKaiToast.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "cores/VideoPlayer/VideoRenderers/ActiveAreaZoom.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/HadesProfiles.h"
#include "settings/HadesProfilesKodi.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/lib/SettingsManager.h"
#include "settings/windows/GUIControlSettings.h"
#include "utils/StringUtils.h"
#include "windowing/ScreenShape.h"
#include "windowing/gbm/WinSystemGbmGLESContext.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <utility>

namespace BY_HAND = KODI::WINDOWING::GBM::BY_HAND;
namespace SHAPE = KODI::WINDOWING::SCREEN_SHAPE;
using KODI::WINDOWING::GBM::CWinSystemGbmGLESContext;
using namespace std::chrono_literals;

namespace
{
constexpr const char* RESET = "hades.back";
constexpr const char* HALF = "hades.half";
//! The shape of the screen, typed
constexpr const char* TYPED = "hades.shape";
//! The numbers of the display's colours, one by one: "hades.colour0" to 7
constexpr const char* COLOUR = "hades.colour";
//! White of the films, where nothing was typed yet
constexpr std::array<float, 8> PRIMARIES_709{0.64f, 0.33f, 0.30f, 0.60f, 0.15f, 0.06f, 0.3127f, 0.3290f};

const CLocalizeStrings& Strings()
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings();
}

std::shared_ptr<CSettings> Settings()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

CWinSystemGbmGLESContext* Window()
{
  return dynamic_cast<CWinSystemGbmGLESContext*>(CServiceBroker::GetWinSystem());
}

bool Playing()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlayingVideo();
}

//! The labels and the helps of the fine adjustment, in the order of BY_HAND::FineValues(), and how a value is written
struct FineWords
{
  int label;
  int help;
  const char* format;
};
constexpr std::array<FineWords, 11> FINE_WORDS{{{66785, 66796, "{:+.1f} %"},
                                                {66786, 66797, "{:+.1f} %"},
                                                {66787, 66798, "{:+.2f}"},
                                                {66788, 66799, "{:+.1f} %"},
                                                {66789, 66799, "{:+.1f} %"},
                                                {66790, 66799, "{:+.1f} %"},
                                                {66791, 66800, "{:+.1f} %"},
                                                {66792, 66800, "{:+.1f} %"},
                                                {66793, 66800, "{:+.1f} %"},
                                                {66794, 66801, "{:.0f} K"},
                                                {66795, 66802, "{:+.1f}"}}};

//! The settings of the film, in the order of the window
constexpr std::array<const char*, 24> FILM{
    CSettings::SETTING_VIDEOSCREEN_HADESMAPMIDTONES, CSettings::SETTING_VIDEOSCREEN_HADESMAPSHADOWS,
    CSettings::SETTING_VIDEOSCREEN_HADESMAPSHOULDER, CSettings::SETTING_VIDEOSCREEN_HADESMAPSTART,
    CSettings::SETTING_VIDEOSCREEN_HADESMAPCOLOUR,   CSettings::SETTING_VIDEOSCREEN_HADESCURVE,
    CSettings::SETTING_VIDEOSCREEN_HADESSCENERISE,   CSettings::SETTING_VIDEOSCREEN_HADESSCENEFALL,
    CSettings::SETTING_VIDEOSCREEN_HADESFILMPEAK,    CSettings::SETTING_VIDEOSCREEN_HADESSATURATION,
    CSettings::SETTING_VIDEOSCREEN_HADESHUE,         CSettings::SETTING_VIDEOSCREEN_HADESSATRED,
    CSettings::SETTING_VIDEOSCREEN_HADESSATYELLOW,   CSettings::SETTING_VIDEOSCREEN_HADESSATGREEN,
    CSettings::SETTING_VIDEOSCREEN_HADESSATCYAN,     CSettings::SETTING_VIDEOSCREEN_HADESSATBLUE,
    CSettings::SETTING_VIDEOSCREEN_HADESSATMAGENTA,  CSettings::SETTING_VIDEOSCREEN_HADESHUERED,
    CSettings::SETTING_VIDEOSCREEN_HADESHUEYELLOW,   CSettings::SETTING_VIDEOSCREEN_HADESHUEGREEN,
    CSettings::SETTING_VIDEOSCREEN_HADESHUECYAN,     CSettings::SETTING_VIDEOSCREEN_HADESHUEBLUE,
    CSettings::SETTING_VIDEOSCREEN_HADESHUEMAGENTA,  CSettings::SETTING_VIDEOSCREEN_HADESRAISEDBLACK};

using Filler = void (*)(const std::shared_ptr<const CSetting>&, std::vector<IntegerSettingOption>&, int&);
Filler FillerOf(const std::string& id)
{
  return id == CSettings::SETTING_VIDEOSCREEN_HADESCURVE       ? &CGUIDialogHadesPicture::CurvesFiller
         : id == CSettings::SETTING_VIDEOSCREEN_HADESSCENERISE ? &CGUIDialogHadesPicture::RisesFiller
         : id == CSettings::SETTING_VIDEOSCREEN_HADESSCENEFALL ? &CGUIDialogHadesPicture::FallsFiller
         : id == CSettings::SETTING_VIDEOSCREEN_HADESFILMPEAK  ? &CGUIDialogHadesPicture::PeaksFiller
         : id == CSettings::SETTING_VIDEOSCREEN_HADESRAISEDBLACK ? &CGUIDialogHadesPicture::BlacksFiller
                                                               : nullptr;
}

//! What the edges of the screen hide, in the order of the window, and their labels
constexpr std::array<std::pair<const char*, int>, 4> EDGES{{{CSettings::SETTING_VIDEOSCREEN_HADESEDGETOP, 66852},
                                                            {CSettings::SETTING_VIDEOSCREEN_HADESEDGEBOTTOM, 66853},
                                                            {CSettings::SETTING_VIDEOSCREEN_HADESEDGELEFT, 66854},
                                                            {CSettings::SETTING_VIDEOSCREEN_HADESEDGERIGHT, 66855}}};

//! A shape as it is typed: "2.37"; empty: none
std::string ShapeTyped(int hundredths)
{
  return hundredths ? StringUtils::Format("{:.2f}", hundredths / 100.0) : "";
}

const char* FineSetting(bool sdr)
{
  return sdr ? CSettings::SETTING_VIDEOSCREEN_HADESFINESDR : CSettings::SETTING_VIDEOSCREEN_HADESFINEHDR;
}

void Times(std::vector<IntegerSettingOption>& list, int first)
{
  list.emplace_back(Strings().Get(first), 0);
  // (finer where it is short)
  for (int tenths = 1; tenths <= 100; tenths += tenths < 20 ? 1 : tenths < 50 ? 5 : 10)
    list.emplace_back(StringUtils::Format(Strings().Get(66764), static_cast<float>(tenths) / 10.0f), tenths);
}
} // namespace

CGUIDialogHadesPicture::CGUIDialogHadesPicture()
  : CGUIDialogSettingsManualBase(WINDOW_DIALOG_HADES_PICTURE, "DialogSettings.xml")
{
}

void CGUIDialogHadesPicture::Show(What what)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogHadesPicture>(WINDOW_DIALOG_HADES_PICTURE) : nullptr;
  if (!dialog || dialog->IsDialogRunning())
    return;
  dialog->m_what = what;
  dialog->Open();
}

void CGUIDialogHadesPicture::ShowNext(What what)
{
  auto* gui = CServiceBroker::GetGUI();
  auto* dialog = gui ? gui->GetWindowManager().GetWindow<CGUIDialogHadesPicture>(WINDOW_DIALOG_HADES_PICTURE) : nullptr;
  if (!dialog || dialog->IsDialogRunning())
    return;
  dialog->m_what = what;
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_GUI_ACTIVATE_WINDOW, WINDOW_DIALOG_HADES_PICTURE, 0);
}

CGUIDialogHadesPicture::What CGUIDialogHadesPicture::Display()
{
  const auto* window = Window();
  return window && window->OutputTakesSdrAdjustment() ? What::DISPLAY_SDR : What::DISPLAY_HDR;
}

bool CGUIDialogHadesPicture::ShowOf(const std::string& setting)
{
  if (setting == CSettings::SETTING_VIDEOSCREEN_HADESFINESDR)
    Show(What::DISPLAY_SDR);
  else if (setting == CSettings::SETTING_VIDEOSCREEN_HADESFINEHDR)
    Show(What::DISPLAY_HDR);
  else if (setting == CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS)
    Show(What::COLOURS);
  else if (setting == CSettings::SETTING_VIDEOSCREEN_HADESSCREENADJUST)
    Show(What::SCREEN);
  else
    return false;
  return true;
}

void CGUIDialogHadesPicture::SetupView()
{
  CGUIDialogSettingsManualBase::SetupView();
  SetHeading(m_what == What::DISPLAY_SDR   ? 66732
             : m_what == What::DISPLAY_HDR ? 66734
             : m_what == What::COLOURS     ? 66739
             : m_what == What::SCREEN      ? 66831
                                           : 66817);
  // (every change acts at once: there is nothing to accept nor to take back, but the button that puts all of it back)
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_OKAY_BUTTON);
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_CUSTOM_BUTTON);
  SET_CONTROL_LABEL(CONTROL_SETTINGS_CANCEL_BUTTON, 15067);
}

void CGUIDialogHadesPicture::InitializeSettings()
{
  CGUIDialogSettingsManualBase::InitializeSettings();
  const std::shared_ptr<CSettingCategory> category = AddCategory("hadespicture", -1);
  const std::shared_ptr<CSettingGroup> values = category ? AddGroup(category) : nullptr;
  const std::shared_ptr<CSettingGroup> actions = category ? AddGroup(category) : nullptr;
  if (!values || !actions)
    return;
  const auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  const bool popup = skin && skin->HasSkinFile("DialogSlider.xml");
  switch (m_what)
  {
    case What::DISPLAY_SDR:
    case What::DISPLAY_HDR:
      InitializeDisplay(values, popup);
      // (with a film to compare)
      if (Playing())
        AddButton(actions, HALF, 66805, SettingLevel::Basic, "", false, true, 66806);
      break;
    case What::COLOURS:
      InitializeColours(values);
      break;
    case What::FILM:
      InitializeFilm(values, popup);
      break;
    case What::SCREEN:
      InitializeScreen(values, popup);
      break;
  }
  AddButton(actions, RESET, 66803, SettingLevel::Basic, "", false, true, 66804);
}

void CGUIDialogHadesPicture::InitializeDisplay(const std::shared_ptr<CSettingGroup>& group, bool popup)
{
  using KODI::WINDOWING::GBM::DISPLAY_LUT::Kind;
  dvbridge_fine fine = BY_HAND::Fine(m_what == What::DISPLAY_SDR ? Kind::SDR : Kind::HDR);
  for (size_t i = 0; i < FINE_WORDS.size(); ++i)
  {
    const BY_HAND::FineValue& value = BY_HAND::FineValues()[i];
    AddSlider(group, value.name, FINE_WORDS[i].label, SettingLevel::Basic, value.of(fine), FINE_WORDS[i].format,
              value.low, value.step, value.high, FINE_WORDS[i].label, popup, false, true, FINE_WORDS[i].help);
  }
}

void CGUIDialogHadesPicture::InitializeColours(const std::shared_ptr<CSettingGroup>& group)
{
  // (typed, one by one: a meter gives them with four decimals)
  const BY_HAND::Colours colours = BY_HAND::DisplayColours().value_or(PRIMARIES_709);
  for (int i = 0; i < static_cast<int>(colours.size()); ++i)
    AddEdit(group, COLOUR + std::to_string(i), 66807 + i, SettingLevel::Basic, BY_HAND::Number(colours[i], 4), false,
            false, 66807 + i, false, true, 66815);
}

void CGUIDialogHadesPicture::InitializeScreen(const std::shared_ptr<CSettingGroup>& group, bool popup)
{
  const auto settings = Settings();
  if (!settings || !settings->GetSetting(CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE))
    return;
  const int shape = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE);
  AddList(group, CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE, 66832, SettingLevel::Basic, shape, ShapesFiller, 66832,
          true, 66833);
  AddEdit(group, TYPED, 66858, SettingLevel::Basic, ShapeTyped(shape), true, false, 66858, false, true, 66859);
  const std::vector<TranslatableIntegerSettingOption> places{{66837, static_cast<int>(SHAPE::At::CENTRE)},
                                                             {66838, static_cast<int>(SHAPE::At::TOP)},
                                                             {66850, static_cast<int>(SHAPE::At::BOTTOM)}};
  AddSpinner(group, CSettings::SETTING_VIDEOSCREEN_HADESSCREENAT, 66836, SettingLevel::Basic,
             settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESSCREENAT), places, false, true, 66851);
  for (const auto& [id, label] : EDGES)
    AddSlider(group, id, label, SettingLevel::Basic, static_cast<float>(settings->GetNumber(id)), "{:.1f} %", 0.0f, 0.1f,
              SHAPE::MAX_EDGE / 10.0f, label, popup, false, true, 66856);
}

void CGUIDialogHadesPicture::ScreenChanged(const std::shared_ptr<const CSetting>& setting)
{
  const auto settings = Settings();
  const std::string& id = setting->GetId();
  // (the shape that is chosen and the one that is typed are the same: each shows what the other became)
  const auto put = [&](const std::string& other, auto set)
  {
    const bool was = std::exchange(m_putting, true);
    set(other);
    m_putting = was;
  };
  if (id == TYPED)
  {
    const auto text = std::dynamic_pointer_cast<const CSettingString>(setting);
    std::string typed = text ? text->GetValue() : "";
    StringUtils::Replace(typed, ',', '.');
    const auto value = BY_HAND::NumberOf(typed);
    const int shape = value ? static_cast<int>(std::lround(std::clamp(*value, 0.0, 100.0) * 100.0)) : 0;
    if (!typed.empty() && (!value || shape == 0 || !SHAPE::RatioValid(shape)))
    {
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, Strings().Get(66831), Strings().Get(66860));
      return;
    }
    settings->SetInt(CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE, shape);
    put(CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE,
        [&](const std::string& other) { GetSettingsManager()->SetInt(other, shape); });
  }
  else if (const auto whole = std::dynamic_pointer_cast<const CSettingInt>(setting))
  {
    settings->SetInt(id, whole->GetValue());
    if (id == CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE)
      put(TYPED, [&](const std::string& other) { GetSettingsManager()->SetString(other, ShapeTyped(whole->GetValue())); });
  }
  else if (const auto part = std::dynamic_pointer_cast<const CSettingNumber>(setting))
    settings->SetNumber(id, part->GetValue());
}

void CGUIDialogHadesPicture::InitializeFilm(const std::shared_ptr<CSettingGroup>& group, bool popup)
{
  const auto settings = Settings();
  if (!settings)
    return;
  for (const char* id : FILM)
  {
    const auto now = std::dynamic_pointer_cast<CSettingInt>(settings->GetSetting(id));
    if (!now)
      continue;
    // (what a profile gives the film that plays is changed in the profile: moved here, it would do nothing)
    const std::optional<int> given =
        Playing() ? KODI::SETTINGS::PROFILES::Override(id, DVBRIDGE::VideoNumber()) : std::nullopt;
    const int value = given.value_or(now->GetValue());
    const int help = given ? 66819 : now->GetHelp();
    std::shared_ptr<CSetting> made;
    if (const Filler filler = FillerOf(id))
      made = AddList(group, id, now->GetLabel(), SettingLevel::Basic, value, filler, now->GetLabel(), true, help);
    else
      made = AddSlider(group, id, now->GetLabel(), SettingLevel::Basic, value,
                       std::string_view(id).find("hue") == std::string_view::npos ? 66765 : 66766, now->GetMinimum(),
                       now->GetStep(), now->GetMaximum(), now->GetLabel(), popup, false, true, help);
    if (made && given)
      made->SetEnabled(false);
  }
}

void CGUIDialogHadesPicture::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;
  // (its control shows the new value, also one that the window sets itself)
  CGUIDialogSettingsManualBase::OnSettingChanged(setting);
  if (m_putting)
    return;
  const auto settings = Settings();
  if (!settings)
    return;
  const std::string& id = setting->GetId();
  if (m_what == What::SCREEN)
  {
    ScreenChanged(setting);
    return;
  }
  if (m_what == What::FILM)
  {
    if (const auto value = std::dynamic_pointer_cast<const CSettingInt>(setting))
      settings->SetInt(id, value->GetValue());
    return;
  }
  if (m_what == What::COLOURS)
  {
    BY_HAND::Colours colours = BY_HAND::DisplayColours().value_or(PRIMARIES_709);
    const auto text = std::dynamic_pointer_cast<const CSettingString>(setting);
    if (!text || !id.starts_with(COLOUR))
      return;
    const size_t at = static_cast<size_t>(id.back() - '0');
    std::string typed = text->GetValue();
    // (a comma where the language writes one)
    StringUtils::Replace(typed, ',', '.');
    const auto value = BY_HAND::NumberOf(typed);
    if (at >= colours.size() || !value || !(*value > 0.0) || !(*value < 1.0))
    {
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, Strings().Get(66739), Strings().Get(66816));
      return;
    }
    colours[at] = static_cast<float>(*value);
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS, BY_HAND::ColoursText(colours));
    return;
  }
  const auto value = std::dynamic_pointer_cast<const CSettingNumber>(setting);
  if (!value)
    return;
  const bool sdr = m_what == What::DISPLAY_SDR;
  using KODI::WINDOWING::GBM::DISPLAY_LUT::Kind;
  dvbridge_fine fine = BY_HAND::Fine(sdr ? Kind::SDR : Kind::HDR);
  for (const BY_HAND::FineValue& v : BY_HAND::FineValues())
    if (id == v.name)
      v.of(fine) = static_cast<float>(value->GetValue());
  settings->SetString(FineSetting(sdr), BY_HAND::FineText(fine));
}

void CGUIDialogHadesPicture::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;
  CGUIDialogSettingsManualBase::OnSettingAction(setting);
  if (setting->GetId() == RESET)
    BackToNormal();
  else if (setting->GetId() == HALF)
  {
    if (auto* window = Window(); window && Playing())
    {
      window->ShowLutHalf(15s);
      Aside(true);
    }
  }
}

std::string CGUIDialogHadesPicture::StateText(const CSetting& setting) const
{
  using BY_HAND::Part;
  using BY_HAND::State;
  const auto* window = Window();
  if (!window)
    return {};
  const std::string& id = setting.GetId();
  if (m_what == What::SCREEN)
  {
    // (what does not move is the film of native Dolby Vision: the rest of what is drawn goes into the shape)
    const auto shown = ACTIVEAREA::GetShown();
    return Playing() && shown.asked && !shown.on && ACTIVEAREA::WhyOf(shown.off, nullptr) == ACTIVEAREA::Why::AS_IT_IS
               ? Strings().Get(66863)
               : "";
  }
  Part part = Part::COLOURS;
  if (m_what == What::FILM)
  {
    const auto* value = dynamic_cast<const CSettingInt*>(&setting);
    if (!value || value->GetValue() == 0)
      return {};
    part = id == CSettings::SETTING_VIDEOSCREEN_HADESSCENERISE || id == CSettings::SETTING_VIDEOSCREEN_HADESSCENEFALL
               ? Part::SPEED
           : id == CSettings::SETTING_VIDEOSCREEN_HADESFILMPEAK    ? Part::PEAK
           : id == CSettings::SETTING_VIDEOSCREEN_HADESRAISEDBLACK ? Part::BLACK
           : id == CSettings::SETTING_VIDEOSCREEN_HADESCURVE || id.starts_with("videoscreen.hadesmap") ? Part::CURVE
                                                                                                        : Part::COLOUR;
  }
  else if (m_what != What::COLOURS)
  {
    // (the other adjustment, for the kind of picture that does not go out now: nothing to say of it)
    if (window->OutputTakesSdrAdjustment() != (m_what == What::DISPLAY_SDR))
      return {};
    const auto* value = dynamic_cast<const CSettingNumber*>(&setting);
    const auto known = std::ranges::find_if(BY_HAND::FineValues(), [&id](const auto& v) { return id == v.name; });
    if (!value || known == BY_HAND::FineValues().end() ||
        std::abs(value->GetValue() - static_cast<double>(known->centre)) < 0.5 * static_cast<double>(known->step))
      return {};
    part = Part::FINE;
  }
  else if (!id.starts_with(COLOUR))
    return {};
  const State state = window->HandNow()[static_cast<size_t>(part)].state;
  return state == State::CENTRE || state == State::NO_VIDEO ? "" : Strings().Get(BY_HAND::StateWord(state));
}

CVariant CGUIDialogHadesPicture::HadesHelp(const std::shared_ptr<CSetting>& setting) const
{
  m_stateTold = StateText(*setting);
  const std::string help = setting->GetHelp() >= 0 ? GetLocalizedString(setting->GetHelp()) : "";
  return CVariant{m_stateTold.empty() ? help : "[B]" + m_stateTold + "[/B][CR]" + help};
}

void CGUIDialogHadesPicture::Aside(bool aside)
{
  if (m_aside == aside)
    return;
  m_aside = aside;
  CServiceBroker::GetGUI()->GetWindowManager().MarkDirty();
}

void CGUIDialogHadesPicture::Render()
{
  // (beside the film it covers the half that has the adjustments)
  if (!m_aside)
    CGUIDialogSettingsManualBase::Render();
}

bool CGUIDialogHadesPicture::OnAction(const CAction& action)
{
  if (m_aside)
    switch (action.GetID())
    {
      // (the key that brings the window back does nothing else: what has the focus was not seen)
      case ACTION_MOVE_LEFT:
      case ACTION_MOVE_RIGHT:
      case ACTION_MOVE_UP:
      case ACTION_MOVE_DOWN:
      case ACTION_PAGE_UP:
      case ACTION_PAGE_DOWN:
      case ACTION_SELECT_ITEM:
      case ACTION_PREVIOUS_MENU:
      case ACTION_NAV_BACK:
      case ACTION_MOUSE_LEFT_CLICK:
      case ACTION_MOUSE_RIGHT_CLICK:
        if (auto* window = Window())
          window->ShowLutHalf(0s);
        Aside(false);
        return true;
      default:
        break;
    }
  return CGUIDialogSettingsManualBase::OnAction(action);
}

void CGUIDialogHadesPicture::OnDeinitWindow(int nextWindowID)
{
  Aside(false);
  CGUIDialogSettingsManualBase::OnDeinitWindow(nextWindowID);
}

void CGUIDialogHadesPicture::FrameMove()
{
  if (m_aside)
    if (const auto* window = Window(); !window || !window->LutHalf() || !Playing())
      Aside(false);
  // (a change is in the picture a frame or two after it is made, and a video can begin or end behind the window)
  if (const auto now = std::chrono::steady_clock::now(); now - m_stateWhen >= 250ms)
  {
    m_stateWhen = now;
    const auto control = GetSettingControl(GetFocusedControlID());
    if (const auto setting = control ? control->GetSetting() : nullptr; setting && StateText(*setting) != m_stateTold)
      SetDescription(HadesHelp(setting));
  }
  CGUIDialogSettingsManualBase::FrameMove();
}

void CGUIDialogHadesPicture::BackToNormal()
{
  const auto settings = Settings();
  if (!settings)
    return;
  m_putting = true;
  if (m_what == What::FILM)
    for (const char* id : FILM)
    {
      if (const auto shown = GetSettingsManager()->GetSetting(id); shown && shown->IsEnabled())
      {
        settings->SetInt(id, 0);
        GetSettingsManager()->SetInt(id, 0);
      }
    }
  else if (m_what == What::SCREEN)
  {
    for (const char* id : {CSettings::SETTING_VIDEOSCREEN_HADESSCREENSHAPE, CSettings::SETTING_VIDEOSCREEN_HADESSCREENAT})
    {
      settings->SetInt(id, 0);
      GetSettingsManager()->SetInt(id, 0);
    }
    GetSettingsManager()->SetString(TYPED, "");
    for (const auto& [id, label] : EDGES)
    {
      settings->SetNumber(id, 0.0);
      GetSettingsManager()->SetNumber(id, 0.0);
    }
  }
  else if (m_what == What::COLOURS)
  {
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESDISPLAYCOLOURS, "");
    for (int i = 0; i < static_cast<int>(PRIMARIES_709.size()); ++i)
      GetSettingsManager()->SetString(COLOUR + std::to_string(i), BY_HAND::Number(PRIMARIES_709[i], 4));
  }
  else
  {
    settings->SetString(FineSetting(m_what == What::DISPLAY_SDR), "");
    for (const BY_HAND::FineValue& value : BY_HAND::FineValues())
      GetSettingsManager()->SetNumber(value.name, value.centre);
  }
  m_putting = false;
}

bool CGUIDialogHadesPicture::OnBack(int actionID)
{
  Save();
  return CGUIDialogSettingsBase::OnBack(actionID);
}

bool CGUIDialogHadesPicture::Save()
{
  const auto settings = Settings();
  if (!settings)
    return true;
  // (the colours are looked at all together: one by one, they pass through what no display has)
  if (m_what == What::COLOURS)
    if (!BY_HAND::ColoursWhy().empty())
      CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, Strings().Get(66739), Strings().Get(66816));
  settings->Save();
  return true;
}

void CGUIDialogHadesPicture::BlacksFiller(const std::shared_ptr<const CSetting>& /*setting*/,
                                          std::vector<IntegerSettingOption>& list,
                                          int& /*current*/)
{
  list.emplace_back(Strings().Get(66868), 0);
  list.emplace_back(Strings().Get(66869), 1);
}

void CGUIDialogHadesPicture::ShapesFiller(const std::shared_ptr<const CSetting>& /*setting*/,
                                          std::vector<IntegerSettingOption>& list,
                                          int& current)
{
  // (those of the screens that are sold, and the one that was typed)
  std::vector<int> shapes{185, 200, 220, 235, 237, 239, 240, 255, 276};
  if (current > 0 && SHAPE::RatioValid(current) && std::ranges::find(shapes, current) == shapes.end())
    shapes.insert(std::ranges::upper_bound(shapes, current), current);
  list.emplace_back(Strings().Get(66834), 0);
  for (const int shape : shapes)
    list.emplace_back(StringUtils::Format("{:.2f}:1", shape / 100.0), shape);
}

void CGUIDialogHadesPicture::CurvesFiller(const std::shared_ptr<const CSetting>& /*setting*/,
                                          std::vector<IntegerSettingOption>& list,
                                          int& current)
{
  list.emplace_back(Strings().Get(66760), 0);
  bool found = current == 0;
  for (const BY_HAND::Curve& curve : BY_HAND::Curves())
  {
    list.emplace_back(curve.name, curve.id);
    found = found || curve.id == current;
  }
  // (one that was deleted: the automatic one is what is used)
  if (!found)
    current = 0;
}

void CGUIDialogHadesPicture::RisesFiller(const std::shared_ptr<const CSetting>& /*setting*/,
                                         std::vector<IntegerSettingOption>& list,
                                         int& /*current*/)
{
  Times(list, 66762);
}

void CGUIDialogHadesPicture::FallsFiller(const std::shared_ptr<const CSetting>& /*setting*/,
                                         std::vector<IntegerSettingOption>& list,
                                         int& /*current*/)
{
  Times(list, 66763);
}

void CGUIDialogHadesPicture::PeaksFiller(const std::shared_ptr<const CSetting>& /*setting*/,
                                         std::vector<IntegerSettingOption>& list,
                                         int& /*current*/)
{
  list.emplace_back(Strings().Get(66761), 0);
  // (finer where it is low: what a display of a cinema or of a studio has)
  for (int peak = 100; peak <= 10000; peak += peak < 1000 ? 50 : peak < 2000 ? 100 : peak < 4000 ? 250 : 500)
    list.emplace_back(StringUtils::Format("{} cd/m²", peak), peak);
}
