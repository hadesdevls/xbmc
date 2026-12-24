/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogHadesProjector.h"

#include "GUIPassword.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/helpers/DialogHelper.h"
#include "network/ProjectorDialog.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/SettingControl.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "settings/windows/GUIControlSettings.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"
#include "view/ViewStateSettings.h"

#include <algorithm>
#include <charconv>
#include <optional>

using namespace std::chrono_literals;
using namespace PROJECTOR;

namespace
{
//! How often it looks at what the projector says
constexpr auto EVERY = 200ms;
//! How long a spinner waits for the next press before its value goes out
constexpr auto DELAY = 400ms;
//! ... and what is typed with a keyboard, as in the settings of Kodi: it is looked at once it is whole
constexpr auto TYPING = 1500ms;
//! With more values than these, a list: a spinner would send all those on its way
constexpr size_t MOST_IN_A_SPINNER = 6;
//! The value of what the projector has not said
constexpr const char* UNKNOWN = "?";

constexpr const char* PLACE = "projector.";
constexpr const char* MEMORIES = "projector.memories";
constexpr const char* HAND = "projector.hand";
constexpr const char* POWER = "projector.power";
constexpr const char* RECEIVES = "projector.receives";
constexpr const char* MORE = "projector.more";
constexpr const char* SET_UP = "projector.setup.";
constexpr const char* KIND = "projector.kind.";
constexpr const char* KIND_MODE = "projector.goes.mode";
constexpr const char* KIND_ITEM = "projector.goes.";

std::string Text(uint32_t id)
{
  return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id);
}

std::shared_ptr<CSettings> Settings()
{
  return CServiceBroker::GetSettingsComponent()->GetSettings();
}

bool Yes(uint32_t heading, uint32_t text)
{
  using namespace KODI::MESSAGING::HELPERS;
  return ShowYesNoDialogText(CVariant{Text(heading)}, CVariant{Text(text)}) == DialogResponse::CHOICE_YES;
}

bool FilmPlays()
{
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  return player && player->IsPlayingVideo();
}

//! The settings of Kodi may be locked with the code of the profile
bool Unlocked()
{
  return g_passwordManager.CheckSettingLevelLock(SettingLevel::Advanced, true);
}

int NumberIn(const std::string& text)
{
  int number = 0;
  std::from_chars(text.data(), text.data() + text.size(), number);
  return number;
}

std::string ModeSetting(Signal kind)
{
  return std::string("videoscreen.hadesprojectormode") + IdOfKind(kind);
}

//! The picture modes that a kind of film can have, and "leave it as it is": those of Settings > System > Projector
IntegerSettingOptions KindModes(Signal kind)
{
  IntegerSettingOptions list;
  int current = -1;
  if (kind == Signal::MENUS || kind == Signal::SDR_BT2020 || kind == Signal::SDR_P3)
    CProjectorControl::ModesOrSdrFiller(nullptr, list, current);
  else
    CProjectorControl::ModesFiller(nullptr, list, current);
  return list;
}

Extras ExtrasOf(Signal kind)
{
  return ReadKinds(Settings()->GetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORKINDS))[static_cast<size_t>(kind)];
}
std::string ExtraOf(Signal kind, Item item)
{
  for (const auto& [which, value] : ExtrasOf(kind))
    if (which == item)
      return value;
  return "";
}

//! In a few words, what goes with a kind of film
std::string KindSummary(Signal kind, const CPanel::Told& told)
{
  std::vector<std::string> parts;
  const Extras extras = ExtrasOf(kind);
  const int mode = Settings()->GetInt(ModeSetting(kind));
  for (const IntegerSettingOption& option : KindModes(kind))
    if (option.value == mode && (mode != -1 || extras.empty()))
      parts.push_back(option.label);
  for (const auto& [item, value] : extras)
    // (one that is off and was never seen on: it is not known what it has)
    if (parts.size() < 3 && RowOf(item, told.is))
      parts.push_back(ValueText(item, told.is, told.brand, value));
  return parts.empty() ? Text(66408) : StringUtils::Join(parts, ", ");
}

//! ... and of the signal that it receives; the whole of it is in the help
std::string ShortOf(const Received& received)
{
  if (!received.why.empty() || !received.width || !received.height)
    return ReceivedText(received);
  const std::string size = StringUtils::Format("{} x {}", received.width, received.height);
  return received.hdr.empty() ? size : size + ", " + received.hdr;
}

//! The lens by hand: a step to one side and to the other
struct Way
{
  const char* id;
  uint32_t label; //!< and the next text, what each side does
  LensMove less;
  LensMove more;
};
constexpr Way WAYS[] = {
    {"projector.lens.focus", 66440, LensMove::FOCUS_NEAR, LensMove::FOCUS_FAR},
    {"projector.lens.size", 66442, LensMove::ZOOM_TELE, LensMove::ZOOM_WIDE},
    {"projector.lens.height", 66444, LensMove::DOWN, LensMove::UP},
    {"projector.lens.side", 66446, LensMove::LEFT, LensMove::RIGHT},
};

//! The row of something asked
std::string RowOfAsk(const Ask& ask)
{
  switch (ask.what)
  {
    case Ask::What::SET:
      return std::string(PLACE) + IdOf(ask.item);
    case Ask::What::MEMORY:
      return MEMORIES;
    case Ask::What::LENS:
      return HAND;
    case Ask::What::POWER:
      return POWER;
  }
  return "";
}
std::string NameOfAsk(const Ask& ask)
{
  switch (ask.what)
  {
    case Ask::What::SET:
      return ItemText(ask.item);
    case Ask::What::MEMORY:
      return Text(66409);
    case Ask::What::LENS:
      return Text(66433);
    case Ask::What::POWER:
      break;
  }
  return Text(66405);
}
} // namespace

CGUIDialogHadesProjector::CGUIDialogHadesProjector()
  : CGUIDialogSettingsManualBase(WINDOW_DIALOG_HADES_PROJECTOR, "DialogSettings.xml")
{
}

CGUIDialogHadesProjector::~CGUIDialogHadesProjector() = default;

std::chrono::milliseconds CGUIDialogHadesProjector::GetDelayMs() const
{
  const auto typed = [this](const BaseSettingControlPtr& control)
  {
    return control->GetID() == m_iSetting && control->GetSetting() &&
           control->GetSetting()->GetControl()->GetType() == "edit";
  };
  return std::ranges::any_of(m_settingControls, typed) ? TYPING : DELAY;
}

// ---- the window

void CGUIDialogHadesProjector::OnInitWindow()
{
  m_kind = Signal::NONE;
  m_more = CViewStateSettings::GetInstance().GetSettingLevel() >= SettingLevel::Advanced;
  m_whole = false;
  m_touched = false;
  m_iSetting = 0;
  m_focusNext.clear();
  m_wanted.clear();
  m_notes.clear();
  m_look = LookAtIt();
  m_said = m_look.told.number;
  m_shape = Shape();
  m_next.Set(EVERY);
  CGUIDialogSettingsManualBase::OnInitWindow();
  FocusOn("");
}

bool CGUIDialogHadesProjector::OnMessage(CGUIMessage& message)
{
  // (a row runs in here, and the lists and the questions that it opens: Refresh() leaves the rows alone meanwhile.
  // The window opens in here too, so it is counted here alone)
  ++m_inside;
  const bool done = CGUIDialogSettingsManualBase::OnMessage(message);
  --m_inside;
  return done;
}

bool CGUIDialogHadesProjector::OnAction(const CAction& action)
{
  m_touched = true;
  m_wanted.clear();
  return CGUIDialogSettingsManualBase::OnAction(action);
}

bool CGUIDialogHadesProjector::OnBack(int actionID)
{
  if (m_kind == Signal::NONE)
    return CGUIDialogSettingsManualBase::OnBack(actionID);
  m_focusNext = std::string(KIND) + IdOfKind(m_kind);
  m_kind = Signal::NONE;
  m_next.SetExpired();
  return true;
}

void CGUIDialogHadesProjector::FrameMove()
{
  if (m_next.IsTimePast())
  {
    m_next.Set(EVERY);
    Refresh();
  }
  CGUIDialogSettingsManualBase::FrameMove();
}

void CGUIDialogHadesProjector::Refresh()
{
  // (looked at all the time that it is open, also under a list of its own)
  const PROJECTOR::Look look = LookAtIt();
  if (m_inside > 0)
    return;
  m_look = look;
  const CPanel::Told& told = m_look.told;
  if (told.power != Power::ON)
    m_whole = false;
  else if (!told.reading)
    m_whole = true;
  // (a value that waits for its delay goes out first: its row has to be there)
  if (const std::string shape = Shape(); shape != m_shape && !m_delayedSetting)
  {
    m_shape = shape;
    Build();
  }
  for (const CPanel::Done& done : told.lately)
    if (done.number > m_said)
    {
      m_said = done.number;
      const std::string id = RowOfAsk(done.ask);
      if (done.outcome == Outcome::DONE)
        m_notes.erase(id);
      else
        NotTaken(id, done.ask, done.outcome);
    }
  Follow();
  // (nobody moved yet: to the first, once it is there)
  if (!m_touched)
    m_wanted = First();
  FocusWanted();
  if (const std::string heading = Heading(); heading != m_heading)
  {
    m_heading = heading;
    SetHeading(CVariant{heading});
  }
}

void CGUIDialogHadesProjector::Follow()
{
  m_following = true;
  for (const auto& [id, line] : m_lines)
    if (line.follow)
      line.follow();
  m_following = false;
}

std::string CGUIDialogHadesProjector::Shape() const
{
  const CPanel::Told& told = m_look.told;
  // (told.is: which of the models, which is what decides what there is)
  return StringUtils::Format("{} {} {} {} {} {} {} {} {}", static_cast<int>(told.brand), told.is,
                             static_cast<int>(told.power), told.lensSeconds > 0.0, m_more,
                             static_cast<int>(m_kind), static_cast<int>(m_look.brand), IsSetUp(),
                             IsLost());
}

bool CGUIDialogHadesProjector::IsSetUp() const
{
  return m_look.brand != Brand::NONE && m_look.allowed;
}

bool CGUIDialogHadesProjector::IsLost() const
{
  return IsSetUp() && m_look.told.power == Power::UNKNOWN && m_look.told.problem != Failure::NONE;
}

std::string CGUIDialogHadesProjector::Heading() const
{
  const CPanel::Told& told = m_look.told;
  if (m_kind != Signal::NONE)
    return Text(66407) + ": " + KindText(m_kind);
  if (!IsSetUp())
    return Text(66405);
  if (told.power == Power::UNKNOWN && told.problem == Failure::NONE)
    return Text(66413);
  return StringUtils::Format(Text(66428), BrandName(m_look.brand), StateText(told));
}

void CGUIDialogHadesProjector::Build()
{
  const bool moved = !m_focusNext.empty();
  const std::string focus = moved ? m_focusNext : !m_wanted.empty() ? m_wanted : m_touched ? Focused() : "";
  // (one of the buttons of the window has it: it stays there)
  const bool elsewhere = !moved && m_touched && focus.empty() && GetFocusedControlID() > 0;
  m_focusNext.clear();
  m_iSetting = 0;
  FreeControls();
  SetupView();
  if (!elsewhere)
    FocusOn(focus);
}

void CGUIDialogHadesProjector::SetupView()
{
  CGUIDialogSettingsManualBase::SetupView();
  m_heading = Heading();
  SetHeading(CVariant{m_heading});
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_OKAY_BUTTON);
  SET_CONTROL_HIDDEN(CONTROL_SETTINGS_CUSTOM_BUTTON);
  SET_CONTROL_LABEL(CONTROL_SETTINGS_CANCEL_BUTTON, 15067);
}

std::string CGUIDialogHadesProjector::Focused()
{
  const BaseSettingControlPtr control = GetSettingControl(GetFocusedControlID());
  return control && control->GetSetting() ? control->GetSetting()->GetId() : "";
}

void CGUIDialogHadesProjector::FocusOn(const std::string& id)
{
  // (the lens was locked again: to what unlocks it)
  m_wanted = GetSettingControl(id) ? id : StringUtils::StartsWith(id, "projector.lens.") ? std::string(HAND) : First();
  if (!FocusWanted())
    SET_CONTROL_FOCUS(m_wanted.empty() ? CONTROL_SETTINGS_CANCEL_BUTTON : m_defaultControl, 0);
}

bool CGUIDialogHadesProjector::FocusWanted()
{
  const BaseSettingControlPtr control = m_wanted.empty() ? nullptr : GetSettingControl(m_wanted);
  if (!control || !control->GetControl() || !control->GetControl()->CanFocus())
    return false;
  // (asked of the row: the window may still have the number of one that was there before)
  if (!control->GetControl()->HasFocus())
    SET_CONTROL_FOCUS(control->GetID(), 0);
  m_wanted.clear();
  return true;
}

std::string CGUIDialogHadesProjector::First() const
{
  for (const BaseSettingControlPtr& control : m_settingControls)
    if (control->GetSetting() && control->GetSetting()->IsVisible())
      return control->GetSetting()->GetId();
  return "";
}

void CGUIDialogHadesProjector::Show(const std::shared_ptr<CSetting>& setting, bool shown) const
{
  if (setting->IsVisible() == shown)
    return;
  setting->SetVisible(shown);
  UpdateSettingControl(setting->GetId());
}

std::string CGUIDialogHadesProjector::GetSettingsLabel(const std::shared_ptr<ISetting>& setting)
{
  const auto named = m_labels.find(setting->GetId());
  return named != m_labels.end() ? named->second : CGUIDialogSettingsManualBase::GetSettingsLabel(setting);
}

void CGUIDialogHadesProjector::SetDescription(const CVariant& label)
{
  std::string help = label.isString()                              ? label.asString()
                     : label.isInteger() && label.asInteger() >= 0 ? GetLocalizedString(static_cast<uint32_t>(label.asInteger()))
                                                                   : "";
  if (!IsSetUp())
    help = "[B]" + CGUIUtils::GetHadesString(62761, 54761) + "[/B]" +
           (help.empty() ? "" : "[CR]" + help);
  else if (const BaseSettingControlPtr control = GetSettingControl(m_iSetting); control && control->GetSetting())
    // (first, and in bold: the box of the help is small, as HadesHelp() has it)
    if (const auto note = m_notes.find(control->GetSetting()->GetId()); note != m_notes.end())
      help = "[B]" + note->second + "[/B]" + (help.empty() ? "" : "[CR]" + help);
  CGUIDialogSettingsManualBase::SetDescription(CVariant{help});
}

void CGUIDialogHadesProjector::Describe()
{
  if (const BaseSettingControlPtr control = GetSettingControl(m_iSetting); control && control->GetSetting())
    SetDescription(CVariant{control->GetSetting()->GetHelp()});
}

// ---- what is done in it

bool CGUIDialogHadesProjector::OnSettingChanging(const std::shared_ptr<const CSetting>& setting)
{
  if (m_following || !setting)
    return true;
  const auto line = m_lines.find(setting->GetId());
  return line == m_lines.end() || !line->second.may || line->second.may();
}

void CGUIDialogHadesProjector::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  CGUIDialogSettingsManualBase::OnSettingChanged(setting);
  if (m_following || !setting)
    return;
  if (const auto line = m_lines.find(setting->GetId()); line != m_lines.end() && line->second.act)
    line->second.act();
  m_next.SetExpired();
}

void CGUIDialogHadesProjector::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  CGUIDialogSettingsManualBase::OnSettingAction(setting);
  if (!setting)
    return;
  if (const auto line = m_lines.find(setting->GetId()); line != m_lines.end() && line->second.act)
    line->second.act();
  m_next.SetExpired();
}

void CGUIDialogHadesProjector::OnClick(const BaseSettingControlPtr& control)
{
  CGUIDialogSettingsManualBase::OnClick(control);
  const std::shared_ptr<CSetting> setting = control->GetSetting();
  const auto line = setting ? m_lines.find(setting->GetId()) : m_lines.end();
  if (line == m_lines.end())
    return;
  if (line->second.returns)
  {
    // (now, not in the next frame: a key that is held is faster, and would go round to the other side)
    m_following = true;
    std::static_pointer_cast<CSettingInt>(setting)->SetValue(0);
    m_following = false;
    control->UpdateFromSetting();
  }
  else if (setting->GetControl()->GetFormat() == "infolabel" && line->second.act)
  {
    line->second.act();
    m_next.SetExpired();
  }
}

void CGUIDialogHadesProjector::Ask(const std::string& id, const PROJECTOR::Ask& ask)
{
  m_notes.erase(id);
  if (const Outcome outcome = Request(ask); outcome != Outcome::WAITS && outcome != Outcome::DONE)
    NotTaken(id, ask, outcome);
}

void CGUIDialogHadesProjector::NotTaken(const std::string& id, const PROJECTOR::Ask& ask, Outcome outcome)
{
  const std::string why = OutcomeText(outcome);
  m_notes[id] = why;
  Describe();
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, NameOfAsk(ask), why);
}

// ---- its rows

CGUIDialogHadesProjector::Group CGUIDialogHadesProjector::Part(const std::shared_ptr<CSettingCategory>& category,
                                                               uint32_t label)
{
  return AddGroup(category, static_cast<int>(label));
}

CGUIDialogHadesProjector::Line& CGUIDialogHadesProjector::Add(const std::shared_ptr<CSetting>& setting)
{
  Line& line = m_lines[setting->GetId()];
  line.setting = setting;
  return line;
}

void CGUIDialogHadesProjector::InitializeSettings()
{
  CGUIDialogSettingsManualBase::InitializeSettings();
  m_lines.clear();
  m_labels.clear();
  const auto category = AddCategory("projector", -1);
  if (!category)
  {
    CLog::LogF(LOGERROR, "unable to set up the controls of the projector");
    return;
  }
  if (!IsSetUp())
    AddSetUp(Part(category, 62700));
  else if (m_kind == Signal::NONE)
  {
    AddAll(category);
    // (it may be another address, or another password)
    if (IsLost())
      AddSetUp(Part(category, 62700));
  }
  else if (const Group group = AddGroup(category))
    AddKind(group);
  Follow();
}

void CGUIDialogHadesProjector::AddAll(const std::shared_ptr<CSettingCategory>& category)
{
  const CPanel::Told& told = m_look.told;
  const auto items = [this, &told](const Group& group, PROJECTOR::Part part)
  {
    for (size_t i = 0; i < SETTABLE; ++i)
    {
      const auto item = static_cast<Item>(i);
      const bool has = item == Item::MODE ? !CPanel::Modes(told.brand, told.is).empty() : RowOf(item, told.is) != nullptr;
      if (has && PartOf(item) == part)
        AddItem(group, item);
    }
  };
  // (a Sony does not say which one it is)
  if (told.power == Power::ON && (told.is || told.brand != Brand::JVC))
  {
    const Group light = Part(category, 66431);
    items(light, PROJECTOR::Part::LIGHT);
    if (RowOf(Item::HOURS, told.is))
    {
      const auto setting = AddInfoLabelButton(light, std::string(PLACE) + IdOf(Item::HOURS), 66384, SettingLevel::Basic,
                                              "...", true, 66928);
      Add(setting).follow = [this, setting]
      {
        const CPanel::Told& now = m_look.told;
        const std::string value = now.ValueOf(Item::HOURS);
        Show(setting, !value.empty() || !m_whole);
        if (!value.empty())
          setting->SetValue(ValueText(Item::HOURS, now.is, now.brand, value));
      };
    }

    const Group picture = Part(category, 66432);
    items(picture, PROJECTOR::Part::PICTURE);
    AddMore(picture);
    if (m_more)
      items(picture, PROJECTOR::Part::MORE);
    const auto receives =
        AddInfoLabelButton(picture, RECEIVES, 66414, SettingLevel::Basic, "...", false, 66927);
    Add(receives).follow = [this, receives]
    {
      const Received received = ReceivedOf(m_look.told);
      const std::string whole = ReceivedText(received);
      Show(receives, !whole.empty());
      if (whole.empty())
        return;
      receives->SetValue(ShortOf(received));
      if (std::string& note = m_notes[RECEIVES]; note != whole)
      {
        note = whole;
        Describe();
      }
    };

    if (MemoriesOf(told.brand, told.is) > 0)
    {
      const Group lens = Part(category, 66433);
      AddLens(lens);
      items(lens, PROJECTOR::Part::LENS);
      // (the document of JVC has the lens by hand; the others have none here)
      if (told.brand == Brand::JVC)
      {
        const auto hand = AddToggle(lens, HAND, 66437, SettingLevel::Basic, false, false, true, 66438);
        Line& line = Add(hand);
        line.may = [hand] { return !hand->GetValue() || !FilmPlays() || Yes(66437, 66439); };
        line.act = [hand] { UnlockLens(hand->GetValue()); };
        line.follow = [this, hand] { hand->SetValue(m_look.told.lensSeconds > 0.0); };
        if (told.lensSeconds > 0.0)
        {
          for (const Way& way : WAYS)
          {
            const std::string sides = Text(way.label + 1);
            const IntegerSettingOptions steps{{sides, -1}, {sides, 0}, {sides, 1}};
            const auto step = AddSpinner(lens, way.id, static_cast<int>(way.label), SettingLevel::Basic, 0, steps, false,
                                         true, 66448);
            Line& one = Add(step);
            one.returns = true;
            one.act = [this, step, &way]
            {
              if (step->GetValue())
                Ask(HAND, {PROJECTOR::Ask::What::LENS, Item::MODE, "",
                           static_cast<int>(step->GetValue() < 0 ? way.less : way.more)});
            };
          }
          items(lens, PROJECTOR::Part::AID);
        }
      }
    }
  }
  // (off: turning it on is what there is to do, and goes first)
  const bool power = CanSwitch(told.brand), off = told.power == Power::STANDBY || told.power == Power::COOLING;
  if (power && off)
    AddPower(Part(category, 66434));
  AddKinds(Part(category, 66407));
  if (power && !off)
    AddPower(Part(category, 66434));
}

CGUIDialogHadesProjector::Choices CGUIDialogHadesProjector::ChoicesOf(Item item) const
{
  const CPanel::Told& told = m_look.told;
  Choices choices;
  const auto add = [&choices, &told, item](const std::string& code, const std::string& name)
  {
    // (that it was not taken is of the picture mode that it has: another may take it)
    choices.emplace_back(code, told.refused.contains({item, code}) ? StringUtils::Format(Text(66430), name) : name);
  };
  if (item == Item::MODE)
    for (const ModeName& mode : CPanel::Modes(told.brand, told.is))
      add(CPanel::ModeText(told.brand, mode.code), mode.name);
  else if (const Row* row = RowOf(item, told.is))
    for (const Value* value : ValuesOf(*row, told.is))
      if (!value->said)
        add(value->code, ValueText(*value));
  return choices;
}

std::shared_ptr<CSetting> CGUIDialogHadesProjector::AddChoice(const Group& group,
                                                              const std::string& id,
                                                              uint32_t label,
                                                              uint32_t help,
                                                              const std::string& value,
                                                              const std::function<Choices()>& choices)
{
  const auto filler = [choices](const std::shared_ptr<const CSetting>&, StringSettingOptions& list, std::string& current)
  {
    for (const auto& [code, name] : choices())
      list.emplace_back(name, code);
    if (std::ranges::none_of(list, [&current](const StringSettingOption& one) { return one.value == current; }))
      list.emplace_back(current, current);
  };
  std::shared_ptr<CSettingString> setting;
  if (choices().size() > MOST_IN_A_SPINNER)
    setting = AddList(group, id, static_cast<int>(label), SettingLevel::Basic, value, filler, static_cast<int>(label),
                      true, static_cast<int>(help));
  else
    setting = AddSpinner(group, id, static_cast<int>(label), SettingLevel::Basic, value, filler, true, true,
                         static_cast<int>(help));
  setting->SetAllowEmpty(true);
  return setting;
}

void CGUIDialogHadesProjector::AddItem(const Group& group, Item item)
{
  const CPanel::Told& told = m_look.told;
  const std::string id = std::string(PLACE) + IdOf(item);
  const auto label = 66358 + static_cast<uint32_t>(item), help = 66900 + static_cast<uint32_t>(item);
  const Row* row = item == Item::MODE ? nullptr : RowOf(item, told.is);
  // (what cannot be read back is there without a value, until it is set)
  const bool blind = item == Item::MODE && !CPanel::CanRead(told.brand, told.is, item);
  const auto put = [this, id, item](const std::string& value)
  { Ask(id, {PROJECTOR::Ask::What::SET, item, value, 0}); };
  const auto known = [this, item, blind](const std::shared_ptr<CSetting>& setting) -> std::string
  {
    std::string value = m_look.told.ValueOf(item);
    const bool is = blind || !value.empty();
    Show(setting, is || !m_whole);
    setting->SetEnabled(is);
    return value;
  };

  if (row && row->form == Form::NUMBER)
  {
    const auto setting = AddSlider(group, id, static_cast<int>(label), SettingLevel::Basic, row->least, "{0:d}", row->least,
                                   1, row->most, -1, false, false, true, static_cast<int>(help));
    Line& line = Add(setting);
    line.act = [this, setting, put] { put(NumberText(m_look.told.brand, setting->GetValue())); };
    line.follow = [this, setting, known]
    {
      if (const auto number = NumberOf(m_look.told.brand, known(setting)))
        setting->SetValue(std::clamp(*number, setting->GetMinimum(), setting->GetMaximum()));
    };
    return;
  }
  if (row && IsSwitch(*row))
  {
    const std::string off = row->values[0].code, on = row->values[1].code;
    const auto setting = AddToggle(group, id, static_cast<int>(label), SettingLevel::Basic, false, false, true,
                                   static_cast<int>(help));
    Line& line = Add(setting);
    line.act = [setting, put, off, on] { put(setting->GetValue() ? on : off); };
    line.follow = [setting, known, on]
    {
      if (const std::string value = known(setting); !value.empty())
        setting->SetValue(value == on);
    };
    return;
  }
  const auto setting = std::static_pointer_cast<CSettingString>(
      AddChoice(group, id, label, help, UNKNOWN,
                [this, item]
                {
                  Choices choices = ChoicesOf(item);
                  const CPanel::Told& now = m_look.told;
                  // (a value that it says and cannot be set to: "HDR10+"; and none yet)
                  if (const std::string value = now.ValueOf(item); value.empty())
                    choices.emplace_back(UNKNOWN, m_whole ? Text(66429) : "...");
                  else if (std::ranges::none_of(choices, [&value](const auto& one) { return one.first == value; }))
                    choices.emplace_back(value, ValueText(item, now.is, now.brand, value));
                  return choices;
                }));
  Line& line = Add(setting);
  line.act = [setting, put]
  {
    if (setting->GetValue() != UNKNOWN)
      put(setting->GetValue());
  };
  line.follow = [setting, known]
  {
    if (const std::string value = known(setting); !value.empty())
      setting->SetValue(value);
  };
}

void CGUIDialogHadesProjector::AddLens(const Group& group)
{
  const auto memories = AddButton(group, MEMORIES, 66409, SettingLevel::Basic, "", false, true, 66926);
  Add(memories).act = [this]
  {
    auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(WINDOW_DIALOG_SELECT);
    if (!dialog)
      return;
    const CPanel::Told& told = m_look.told;
    dialog->Reset();
    dialog->SetHeading(CVariant{Text(66409)});
    for (int memory = 1; memory <= MemoriesOf(told.brand, told.is); ++memory)
      dialog->Add(MemoryText(told, memory));
    dialog->Open();
    // (none is marked: the projector does not say which one it has)
    if (dialog->IsConfirmed() && dialog->GetSelectedItem() >= 0)
      Ask(MEMORIES, {PROJECTOR::Ask::What::MEMORY, Item::MODE, "", dialog->GetSelectedItem() + 1});
  };
  AddKept(group, CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENS, 66435, 66436);
}

void CGUIDialogHadesProjector::AddKept(const Group& group, const std::string& kept, uint32_t label, uint32_t help)
{
  const auto setting = AddToggle(group, PLACE + kept.substr(kept.rfind('.') + 1), static_cast<int>(label),
                                 SettingLevel::Basic, Settings()->GetBool(kept), false, true, static_cast<int>(help));
  Line& line = Add(setting);
  line.may = [] { return Unlocked(); };
  line.act = [setting, kept]
  {
    Settings()->SetBool(kept, setting->GetValue());
    Settings()->Save();
  };
  line.follow = [setting, kept] { setting->SetValue(Settings()->GetBool(kept)); };
}

void CGUIDialogHadesProjector::AddPower(const Group& group)
{
  const Power power = m_look.told.power;
  const bool on = power == Power::ON || power == Power::WARMING;
  const auto turn = AddButton(group, POWER, on ? 66411 : 66410, SettingLevel::Basic, "", false, true, 66929);
  Line& line = Add(turn);
  turn->SetEnabled(power == Power::ON || power == Power::STANDBY);
  line.act = [this, on]
  {
    if (!on || Yes(66411, 66412))
      Ask(POWER, {PROJECTOR::Ask::What::POWER, Item::MODE, "", on ? 0 : 1});
  };
  AddKept(group, CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORPOWERON, 66420, 66421);
  AddKept(group, CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORPOWEROFF, 66422, 66423);
  AddKept(group, CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORHOURS, 66424, 66425);
  constexpr auto LIMIT = CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORHOURSLIMIT;
  const auto kept = std::static_pointer_cast<CSettingInt>(Settings()->GetSetting(LIMIT));
  if (!kept)
    return;
  const auto limit = AddSpinner(group, "projector.hourslimit", 66426, SettingLevel::Basic, kept->GetValue(),
                                kept->GetMinimum(), kept->GetStep(), kept->GetMaximum(), 66416, 231, true, true, 66427);
  Line& hours = Add(limit);
  hours.may = [] { return Unlocked(); };
  hours.act = [limit]
  {
    Settings()->SetInt(LIMIT, limit->GetValue());
    Settings()->Save();
  };
  hours.follow = [this, limit]
  {
    Show(limit, Settings()->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORHOURS));
    limit->SetValue(Settings()->GetInt(LIMIT));
  };
}

void CGUIDialogHadesProjector::AddSetUp(const Group& group)
{
  constexpr auto BRAND = CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOR;
  const TranslatableIntegerSettingOptions brands{{62703, static_cast<int>(Brand::NONE)},
                                                 {62704, static_cast<int>(Brand::JVC)},
                                                 {62705, static_cast<int>(Brand::SONY_ADCP)},
                                                 {62706, static_cast<int>(Brand::SONY_SDCP)},
                                                 {62707, static_cast<int>(Brand::EPSON)}};
  const auto brand = AddList(group, std::string(SET_UP) + "brand", 62701, SettingLevel::Basic,
                             Settings()->GetInt(BRAND), brands, 62701, true, 62702);
  Line& chosen = Add(brand);
  chosen.may = [] { return Unlocked(); };
  chosen.act = [brand]
  {
    Settings()->SetInt(BRAND, brand->GetValue());
    Settings()->Save();
  };
  chosen.follow = [brand] { brand->SetValue(Settings()->GetInt(BRAND)); };
  if (m_look.brand == Brand::NONE)
    return;
  const auto text = [this, &group](const char* id, const char* kept, int label, bool hidden)
  {
    const auto setting =
        AddEdit(group, std::string(SET_UP) + id, label, SettingLevel::Basic,
                Settings()->GetString(kept), true, hidden, label, true, true, label + 1);
    Line& line = Add(setting);
    line.may = [] { return Unlocked(); };
    // (the control of the projector looks at an address before it is kept, and says why it is not)
    line.act = [setting, kept]
    {
      if (Settings()->SetString(kept, setting->GetValue()))
        Settings()->Save();
    };
    line.follow = [setting, kept] { setting->SetValue(Settings()->GetString(kept)); };
  };
  text("address", CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS, 62708, false);
  text("password", CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORPASSWORD, 62710, true);
}

// ---- what goes with each kind of film

void CGUIDialogHadesProjector::AddKinds(const Group& group)
{
  for (const auto& entry : KIND_IDS)
  {
    const Signal kind = entry.first;
    const std::string id = std::string(KIND) + entry.second;
    m_labels[id] = KindText(kind);
    const auto setting = AddInfoLabelButton(group, id, 66407, SettingLevel::Basic, KindSummary(kind, m_look.told), true, 66449);
    Line& line = Add(setting);
    line.act = [this, kind]
    {
      m_kind = kind;
      m_focusNext = KIND_MODE;
    };
    line.follow = [this, setting, kind] { setting->SetValue(KindSummary(kind, m_look.told)); };
  }
}

void CGUIDialogHadesProjector::AddKind(const Group& group)
{
  const std::string kept = ModeSetting(m_kind);
  const auto setting = std::static_pointer_cast<CSettingString>(
      AddChoice(group, KIND_MODE, 66358, 66449, std::to_string(Settings()->GetInt(kept)),
                [kind = m_kind]
                {
                  Choices choices;
                  for (const IntegerSettingOption& mode : KindModes(kind))
                    choices.emplace_back(std::to_string(mode.value), mode.label);
                  return choices;
                }));
  Line& line = Add(setting);
  line.may = [] { return Unlocked(); };
  line.act = [setting, kept]
  {
    Settings()->SetInt(kept, NumberIn(setting->GetValue()));
    Settings()->Save();
  };
  line.follow = [setting, kept] { setting->SetValue(std::to_string(Settings()->GetInt(kept))); };

  // (the light, which is what one wants of each kind; of the rest, what has something already or who looks for it)
  const auto items = [this, &group](bool more)
  {
    for (size_t i = 0; i < SETTABLE; ++i)
    {
      const auto item = static_cast<Item>(i);
      if (!OfAFilm(item) || !RowOf(item, m_look.told.is))
        continue;
      const bool first = PartOf(item) == PROJECTOR::Part::LIGHT || (!m_more && !ExtraOf(m_kind, item).empty());
      if (first ? !more : more && m_more)
        AddKindItem(group, item);
    }
  };
  items(false);
  AddMore(group);
  items(true);
}

void CGUIDialogHadesProjector::KeepKind(Item item, const std::string& value) const
{
  constexpr auto KINDS = CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORKINDS;
  Settings()->SetString(KINDS, KindsWith(Settings()->GetString(KINDS), m_kind, item, value));
  Settings()->Save();
}

void CGUIDialogHadesProjector::AddKindItem(const Group& group, Item item)
{
  const CPanel::Told& told = m_look.told;
  const Signal kind = m_kind;
  const std::string id = std::string(KIND_ITEM) + IdOf(item);
  const auto label = 66358 + static_cast<uint32_t>(item), help = 66900 + static_cast<uint32_t>(item);
  const Row* row = RowOf(item, told.is);
  if (row->form == Form::NUMBER)
  {
    // (one step before the least: Hades leaves it alone)
    const int none = row->least - 1;
    const auto setting = AddSlider(group, id, static_cast<int>(label), SettingLevel::Basic, none, "{0:d}", none, 1, row->most,
                                   -1, false, false, true, static_cast<int>(help));
    std::static_pointer_cast<CSettingControlSlider>(setting->GetControl())
        ->SetFormatter([none](const std::shared_ptr<const CSettingControlSlider>&, const CVariant& value, const CVariant&,
                              const CVariant&, const CVariant&)
                       { return value.asInteger() == none ? Text(66408) : std::to_string(value.asInteger()); });
    Line& line = Add(setting);
    line.may = [] { return Unlocked(); };
    line.act = [this, setting, item, none]
    { KeepKind(item, setting->GetValue() == none ? "" : NumberText(m_look.told.brand, setting->GetValue())); };
    line.follow = [this, setting, item, kind, none]
    { setting->SetValue(NumberOf(m_look.told.brand, ExtraOf(kind, item)).value_or(none)); };
    return;
  }
  const auto setting = std::static_pointer_cast<CSettingString>(
      AddChoice(group, id, label, help, ExtraOf(kind, item),
                [this, item]
                {
                  Choices choices{{"", Text(66408)}};
                  if (const Row* row = RowOf(item, m_look.told.is))
                    for (const Value* value : ValuesOf(*row, m_look.told.is))
                      if (!value->said)
                        choices.emplace_back(value->code, ValueText(*value));
                  return choices;
                }));
  Line& line = Add(setting);
  line.may = [] { return Unlocked(); };
  line.act = [this, setting, item] { KeepKind(item, setting->GetValue()); };
  line.follow = [setting, item, kind] { setting->SetValue(ExtraOf(kind, item)); };
}

void CGUIDialogHadesProjector::AddMore(const Group& group)
{
  bool any = false;
  for (size_t i = 0; i < SETTABLE; ++i)
  {
    const auto item = static_cast<Item>(i);
    any = any || (RowOf(item, m_look.told.is) && item != Item::MODE &&
                  (m_kind == Signal::NONE ? PartOf(item) == PROJECTOR::Part::MORE
                                          : OfAFilm(item) && PartOf(item) != PROJECTOR::Part::LIGHT));
  }
  if (!any)
    return;
  const auto more = AddToggle(group, MORE, 10038, SettingLevel::Basic, m_more, false, true, 66930);
  Add(more).act = [this, more] { m_more = more->GetValue(); };
}
