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

#include <array>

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
    if (!m_showsHades && player && player->IsPlayingVideo())
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_DIALOG_HADES_PLAYER_INFO);
    return true;
  }
  return CGUIDialog::OnAction(action);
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

void CGUIDialogPlayerProcessInfo::OnWindowLoaded()
{
  CGUIDialog::OnWindowLoaded();
  // Hades: whether the skin's dialog shows the player information of Hades, which is read from the
  // properties hades.* of the Home window (Estuary's, through Window(Home).Property(hades.…))
  m_showsHades = false;
  if (m_windowXMLRootElement)
  {
    TiXmlPrinter printer;
    m_windowXMLRootElement->Accept(&printer);
    m_showsHades = std::string_view(printer.CStr()).find("Property(hades.") != std::string_view::npos;
    ReadTemperaturesAhead(printer.CStr());
  }
}

void CGUIDialogPlayerProcessInfo::ReadTemperaturesAhead(std::string_view xml)
{
  auto* gui = CServiceBroker::GetGUI();
  if (!gui)
    return;
  // (info labels are written in any case)
  const std::string lower = StringUtils::ToLower(std::string(xml));
  auto& infoManager = gui->GetInfoManager();
  if (lower.find("system.cputemperature") != std::string::npos)
    infoManager.GetLabel(SYSTEM_CPU_TEMPERATURE, INFO::DEFAULT_CONTEXT);
  if (lower.find("system.gputemperature") != std::string::npos)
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
          StringUtils::EqualsNoCase(message.GetStringParam(0), "dolbyvision") ? "dolbyvision" : "");
  }
  else if (message.GetMessage() == GUI_MSG_WINDOW_DEINIT && m_refresh.Frames() > 0)
    CLog::Log(LOGDEBUG, "Hades: the player information was processed in {} of the {} frames it was "
                        "shown in (at most four times a second while nothing moved)",
              m_refresh.Processed(), m_refresh.Frames());
  return CGUIDialog::OnMessage(message);
}

bool CGUIDialogPlayerProcessInfo::Moves(const CGUIControlGroup& group)
{
  for (const CGUIControl* control : group.Children())
  {
    if (!control || !control->IsVisible())
      continue;
    if (control->IsGroup())
    {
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
        if (static_cast<const CGUIButtonControl*>(control)->Scrolls())
          return true;
        break;
      case CGUIControl::GUICONTROL_TEXTBOX:
        if (static_cast<const CGUITextBox*>(control)->AutoScrolls())
          return true;
        break;
      case CGUIControl::GUICONTROL_FADELABEL:
      case CGUIControl::GUICONTROL_MULTI_IMAGE:
      case CGUIControl::GUICONTROL_RSS:
        return true;
      default:
        break;
    }
  }
  return false;
}
