/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "GUIDialogPlayerProcessInfo.h"

#include "GUIInfoManager.h"
#include "ServiceBroker.h"
#include "addons/Skin.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "filesystem/File.h"
#include "guilib/GUIButtonControl.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIControlGroupList.h"
#include "guilib/GUIImage.h"
#include "guilib/GUILabelControl.h"
#include "guilib/GUIMessage.h"
#include "guilib/GUITextBox.h"
#include "guilib/GUIWindow.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "guilib/guiinfo/GUIInfoLabels.h"
#include "input/actions/Action.h"
#include "input/actions/ActionIDs.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "utils/StringUtils.h"
#include "utils/XBMCTinyXML.h"
#include "utils/log.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "dialogs/HadesPanelActions.h"
#endif

#include <array>
#include <functional>
#include <string_view>

namespace
{
// Hades: the animations that keep the panel processed in every frame while they run: every type of Kodi's
// (VisibleEffect.h) but none, which Kodi runs only in the frames that process their control
constexpr std::array<ANIMATION_TYPE, 7> ANIMATIONS = {ANIM_TYPE_WINDOW_OPEN, ANIM_TYPE_WINDOW_CLOSE,
                                                      ANIM_TYPE_VISIBLE,     ANIM_TYPE_HIDDEN,
                                                      ANIM_TYPE_FOCUS,       ANIM_TYPE_UNFOCUS,
                                                      ANIM_TYPE_CONDITIONAL};
} // namespace

CGUIDialogPlayerProcessInfo::CGUIDialogPlayerProcessInfo(void)
    : CGUIDialog(WINDOW_DIALOG_PLAYER_PROCESS_INFO, "DialogPlayerProcessInfo.xml")
{
  m_loadType = KEEP_IN_MEMORY;
}

CGUIDialogPlayerProcessInfo::~CGUIDialogPlayerProcessInfo(void) = default;

bool CGUIDialogPlayerProcessInfo::OnAction(const CAction &action)
{
  // Hades: answered in the next frame (CPlayerInfoRefresh)
  m_refresh.Now();
  if (action.GetID() == ACTION_PLAYER_PROCESS_INFO)
  {
    Close();
    // Hades: a skin whose player information does not show that of Hades (its overview and Dolby
    // Vision pages, which Estuary has) goes on to Hades' own dialog with the second press, for a video
    const auto& components = CServiceBroker::GetAppComponents();
    const auto player = components.GetComponent<CApplicationPlayer>();
    if (!m_showsHades && !m_afterHades && player && player->IsPlayingVideo())
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_DIALOG_HADES_PLAYER_INFO);
    return true;
  }
  return CGUIDialog::OnAction(action);
}

void CGUIDialogPlayerProcessInfo::Open_Internal(bool bProcessRenderLoop,
                                                const std::string& param,
                                                const std::atomic<bool>* abandoned)
{
  const auto component = CServiceBroker::GetSettingsComponent();
  const auto settings = component ? component->GetSettings() : nullptr;
  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  // (what the skin shows is known once its window is loaded; where the one of Hades cannot be, this
  // one opens as ever)
  if (!m_afterHades && settings &&
      settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPLAYERINFOFIRST) && player &&
      player->IsPlayingVideo() && Initialize() && !m_showsHades)
  {
    auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
    if (auto* hades = windows.GetWindow<CGUIDialog>(WINDOW_DIALOG_HADES_PLAYER_INFO);
        hades && hades->Initialize())
    {
      hades->Open(bProcessRenderLoop, param, abandoned);
      return;
    }
    CLog::Log(LOGWARNING, "Hades: the pages of its player information could not be loaded in this "
                          "skin: the skin's own opens");
  }
  CGUIDialog::Open_Internal(bProcessRenderLoop, param, abandoned);
}

void CGUIDialogPlayerProcessInfo::OpenAfterHades()
{
  if (!Initialize() || m_showsHades)
    return;
  m_afterHades = true;
  Open();
  m_afterHades = false;
}

int CGUIDialogPlayerProcessInfo::WindowOfHades()
{
  auto* own = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogPlayerProcessInfo>(
      WINDOW_DIALOG_PLAYER_PROCESS_INFO);
  return own && own->Initialize() && own->m_showsHades ? WINDOW_DIALOG_PLAYER_PROCESS_INFO
                                                       : WINDOW_DIALOG_HADES_PLAYER_INFO;
}

namespace
{
constexpr const char* HADES_FILE = "DialogPlayerProcessInfo.xml";
constexpr const char* KODI_FILE = "DialogPlayerProcessInfoKodi.xml";
} // namespace

void CGUIDialogPlayerProcessInfo::AllocResources(bool forceLoad /* = false */)
{
  // Hades: the file of the skin to show. Kodi's own dialog is a file of its own in Estuary, so that
  // the setting chooses one or the other whole, and each loads as any window does: ahead while the
  // menus are idle (CWindowPreload), or at its first open after the setting changed (once; kodi.log
  // says it, CGUIWindow). A skin without that file keeps its own dialog: the second press of the
  // player information then opens the pages of Hades in their own dialog (OnAction()).
  std::string wanted = HADES_FILE;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (settings && skin && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESKODIPLAYERINFO) &&
      XFILE::CFile::Exists(skin->GetSkinPath(KODI_FILE)))
    wanted = KODI_FILE;
  if (GetProperty("xmlfile").asString() != wanted)
  {
    if (m_windowLoaded)
      CLog::Log(LOGINFO,
                "CGUIDialogPlayerProcessInfo: the player information is {} from now on ({}), "
                "loaded again",
                wanted == KODI_FILE ? "Kodi's own" : "that of LibreELEC Hades", wanted);
    SetProperty("xmlfile", wanted);
    forceLoad = true;
  }
  CGUIDialog::AllocResources(forceLoad);
}

namespace
{
std::string_view ElementText(const TiXmlElement& control, const char* tag)
{
  const auto* element = control.FirstChildElement(tag);
  const char* text = element ? element->GetText() : nullptr;
  return text ? text : "";
}

bool AlwaysOff(const TiXmlElement& control, const char* tag)
{
  for (auto* v = control.FirstChildElement(tag); v; v = v->NextSiblingElement(tag))
  {
    const char* text = v->GetText();
    if (text && (StringUtils::EqualsNoCase(text, "false") || std::string_view{text} == "0"))
      return true;
  }
  return false;
}

// Older copies of Estuary and of the standalone panel use different Home
// properties. Look for both pages and the tabs that select them in one layout.
// An isolated label, a comment or a hidden group cannot provide a page.
struct PlayerInfoPage
{
  std::string_view condition;
  std::string_view focus;
  std::string_view content;
  bool hasTab{false};
  bool hasContent{false};

  bool Available() const { return hasTab && hasContent; }
};

using PlayerInfoPages = std::array<PlayerInfoPage, 4>;

void FindPlayerInfoPages(const TiXmlElement& parent, PlayerInfoPages& pages,
                         PlayerInfoPage* page = nullptr)
{
  for (auto* c = parent.FirstChildElement("control"); c; c = c->NextSiblingElement("control"))
  {
    const char* type = c->Attribute("type");
    if (!type)
      continue;
    const std::string_view kind{type};
    if (kind == "group" || kind == "grouplist")
    {
      if (AlwaysOff(*c, "visible"))
        continue;
      const auto condition = ElementText(*c, "visible");
      auto* childPage = page;
      for (auto& p : pages)
      {
        if (condition == p.condition)
          childPage = &p;
      }
      // (a card or a table that is there only with its value)
      if (childPage && condition.find(childPage->content) != std::string_view::npos)
        childPage->hasContent = true;
      FindPlayerInfoPages(*c, pages, childPage);
    }
    else if (kind == "togglebutton" && !AlwaysOff(*c, "visible") && !AlwaysOff(*c, "enable"))
    {
      const auto focus = ElementText(*c, "onfocus");
      for (auto& p : pages)
        p.hasTab |= focus == p.focus;
    }
    else if (page && !page->hasContent && kind == "label" && !AlwaysOff(*c, "visible"))
    {
      if (ElementText(*c, "label").find(page->content) != std::string_view::npos ||
          ElementText(*c, "visible").find(page->content) != std::string_view::npos)
        page->hasContent = true;
    }
  }
}

bool ShowsHadesPlayerInfo(const TiXmlElement& window)
{
  if (const char* mode = window.Attribute("hadesplayerinfo"))
    return StringUtils::EqualsNoCase(mode, "full");

  const auto* controls = window.FirstChildElement("controls");
  if (!controls)
    return false;

  PlayerInfoPages pages{{
      {"String.IsEqual(Window(Home).Property(PlayerInfoDialogFocus),5556)",
       "SetProperty(PlayerInfoDialogFocus,5556,Home)", "Window(Home).Property(hades.video.size)"},
      {"String.IsEqual(Window(Home).Property(PlayerInfoDialogFocus),5555)",
       "SetProperty(PlayerInfoDialogFocus,5555,Home)", "Window(Home).Property(hades.dv.lvhead)"},
      {"String.IsEqual(Window(Home).Property(HadesPlayerInfoPage),5556)",
       "SetProperty(HadesPlayerInfoPage,5556,Home)", "Window(Home).Property(hades.video.size)"},
      {"String.IsEqual(Window(Home).Property(HadesPlayerInfoPage),5555)",
       "SetProperty(HadesPlayerInfoPage,5555,Home)", "Window(Home).Property(hades.dv.lvhead)"},
  }};
  FindPlayerInfoPages(*controls, pages);
  return (pages[0].Available() && pages[1].Available()) ||
         (pages[2].Available() && pages[3].Available());
}

// Read the labels directly. Serializing and lowercasing a whole window used
// several copies of its XML and missed labels supplied by includes.
class TemperatureLabels final : public TiXmlVisitor
{
public:
  bool VisitEnter(const TiXmlElement&, const TiXmlAttribute* attribute) override
  {
    for (; attribute && !(cpu && gpu); attribute = attribute->Next())
      Check(attribute->ValueStr());
    return !(cpu && gpu);
  }

  bool Visit(const TiXmlText& text) override
  {
    Check(text.ValueStr());
    return !(cpu && gpu);
  }

  bool cpu{false};
  bool gpu{false};

private:
  void Check(std::string_view value)
  {
    constexpr std::string_view CPU = "System.CPUTemperature";
    constexpr std::string_view GPU = "System.GPUTemperature";
    static_assert(CPU.size() == GPU.size());
    while (value.size() >= CPU.size() && !(cpu && gpu))
    {
      const auto pos = value.find_first_of("Ss");
      if (pos == std::string_view::npos)
        break;
      const auto label = value.substr(pos, CPU.size());
      cpu |= StringUtils::EqualsNoCase(label, CPU);
      gpu |= StringUtils::EqualsNoCase(label, GPU);
      value.remove_prefix(pos + 1);
    }
  }
};
} // namespace

bool CGUIDialogPlayerProcessInfo::Load(TiXmlElement* root)
{
  // Prepare() has resolved the skin's includes on this copy. The cached XML
  // still has their names. Re-evaluate when an include condition changes.
  m_showsHades = false;
  if (!CGUIDialog::Load(root))
    return false;
  m_showsHades = ShowsHadesPlayerInfo(*root);
  ReadTemperaturesAhead(*root);
  return true;
}

void CGUIDialogPlayerProcessInfo::ReadTemperaturesAhead(const TiXmlElement& root)
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui)
    return;
  TemperatureLabels labels;
  root.Accept(&labels);
  auto& infoManager = gui->GetInfoManager();
  if (labels.cpu)
    infoManager.GetLabel(SYSTEM_CPU_TEMPERATURE, INFO::DEFAULT_CONTEXT);
  if (labels.gpu)
    infoManager.GetLabel(SYSTEM_GPU_TEMPERATURE, INFO::DEFAULT_CONTEXT);
}

bool CGUIDialogPlayerProcessInfo::ProcessDue(unsigned int currentTime)
{
  return m_refresh.Due(currentTime, m_moves || m_closing || IsAnimating(ANIM_TYPE_WINDOW_OPEN) ||
                                        IsAnimating(ANIM_TYPE_WINDOW_CLOSE) || Animates(*this));
}

bool CGUIDialogPlayerProcessInfo::Animates(const CGUIControlGroup& group)
{
  return CPlayerInfoRefresh::Animates<CGUIControlGroup, CGUIControl>(group, ANIMATIONS);
}

void CGUIDialogPlayerProcessInfo::DoProcess(unsigned int currentTime, CDirtyRegionList& dirtyregions)
{
  const unsigned int processed = m_refresh.Processed();
  CGUIDialog::DoProcess(currentTime, dirtyregions);
  // (what moves by itself is known once its controls were processed: their texts are those shown)
  if (m_refresh.Processed() != processed)
    m_moves = CGUIDialogPlayerProcessInfo::Moves(*this);
}

bool CGUIDialogPlayerProcessInfo::OnMessage(CGUIMessage& message)
{
  // (a key, the focus, the window opening: the panel answers in the next frame)
  m_refresh.Now();
  if (message.GetMessage() == GUI_MSG_WINDOW_INIT)
  {
    m_refresh.Reset();
    m_moves = false;
    // Hades: the page it opens on, for the skin's onload (before the base class runs it): the Dolby
    // Vision page where it was opened as ActivateWindow(playerprocessinfo,dolbyvision), which the
    // keymaps give a key of their own (holding Y on a game controller, Shift+O on a keyboard); the
    // overview page otherwise, as always
    if (CGUIWindow* home = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_HOME))
      home->SetProperty(
          "hades.info.open",
          StringUtils::EqualsNoCase(message.GetStringParam(0), "dolbyvision") ? "dolbyvision"
          : StringUtils::EqualsNoCase(message.GetStringParam(0), "playback")  ? "playback"
                                                                              : "");
    return OpenWithValues([this, &message] { return CGUIDialog::OnMessage(message); });
  }
  else if (message.GetMessage() == GUI_MSG_WINDOW_DEINIT)
  {
#ifdef HAVE_DVBRIDGE
    CHadesPanelActions::Closed();
#endif
    if (m_refresh.Frames() > 0)
      CLog::Log(LOGDEBUG,
                "Hades: the player information was processed in {} of the {} frames it was "
                "shown in (at most four times a second while nothing moved)",
                m_refresh.Processed(), m_refresh.Frames());
  }
  return CGUIDialog::OnMessage(message);
}

bool CGUIDialogPlayerProcessInfo::OpenWithValues(const std::function<bool()>& open)
{
  if (CWinSystemBase* window = CServiceBroker::GetWinSystem())
    window->PlayerInfoOpens();
  const bool opened = open();
  // Hades: the skin's onload has just chosen the page, after the conditions of the controls were asked for
  // their first state (CGUIWindow::OnInitWindow()), and Kodi keeps the answers until the end of the frame:
  // the first image had the panel without its page
  CServiceBroker::GetGUI()->GetInfoManager().ResetCache();
#ifdef HAVE_DVBRIDGE
  CHadesPanelActions::Published();
#endif
  return opened;
}

bool CGUIDialogPlayerProcessInfo::Moves(const CGUIControlGroup& group)
{
  for (const CGUIControl* control : group.Children())
  {
    if (!control || !control->IsVisible())
      continue;
    if (control->IsGroup())
    {
      if (control->GetControlType() == CGUIControl::GUICONTROL_GROUPLIST &&
          static_cast<const CGUIControlGroupList*>(control)->Scrolls())
        return true;
      if (Moves(*static_cast<const CGUIControlGroup*>(control)))
        return true;
      continue;
    }
    switch (control->GetControlType())
    {
      case CGUIControl::GUICONTROL_LABEL:
        if (static_cast<const CGUILabelControl*>(control)->Scrolls())
          return true;
        break;
      case CGUIControl::GUICONTROL_BUTTON:
      case CGUIControl::GUICONTROL_TOGGLEBUTTON:
      case CGUIControl::GUICONTROL_RADIO:
      case CGUIControl::GUICONTROL_COLORBUTTON:
      {
        const auto* button = static_cast<const CGUIButtonControl*>(control);
        if (button->Scrolls() || button->Pulses())
          return true;
        break;
      }
      case CGUIControl::GUICONTROL_IMAGE:
        if (static_cast<const CGUIImage*>(control)->Moves())
          return true;
        break;
      case CGUIControl::GUICONTROL_TEXTBOX:
      {
        const auto* text = static_cast<const CGUITextBox*>(control);
        if (text->AutoScrolls() || text->Scrolls())
          return true;
        break;
      }
      case CGUIControl::GUICONTROL_FADELABEL:
      case CGUIControl::GUICONTROL_MULTI_IMAGE:
      case CGUIControl::GUICONTROL_RSS:
      // (lists of items, whose layouts have texts and images of their own, and what draws by itself: a skin
      // that has one in its panel has it as in Kodi, in every frame)
      case CGUIControl::GUICONTAINER_EPGGRID:
      case CGUIControl::GUICONTAINER_FIXEDLIST:
      case CGUIControl::GUICONTAINER_LIST:
      case CGUIControl::GUICONTAINER_PANEL:
      case CGUIControl::GUICONTAINER_WRAPLIST:
      case CGUIControl::GUICONTROL_VIDEO:
      case CGUIControl::GUICONTROL_VISUALISATION:
      case CGUIControl::GUICONTROL_RENDERADDON:
      case CGUIControl::GUICONTROL_GAME:
        return true;
      default:
        break;
    }
  }
  return false;
}
