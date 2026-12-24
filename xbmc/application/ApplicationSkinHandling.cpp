/*
 *  Copyright (C) 2005-2026 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ApplicationSkinHandling.h"

#include "FileItem.h"
#include "FileItemList.h"
#include "GUIInfoManager.h"
#include "GUILargeTextureManager.h"
#include "GUIUserMessages.h"
#include "PlayListPlayer.h"
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "URL.h"
#include "addons/AddonManager.h"
#include "addons/AddonVersion.h"
#include "addons/Skin.h"
#include "addons/addoninfo/AddonType.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "application/ApplicationPowerHandling.h"
#include "dialogs/GUIDialogButtonMenu.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSubMenu.h"
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "guilib/GUIAudioManager.h"
#include "guilib/GUIColorManager.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIFontManager.h"
#include "guilib/GUITextureCallbackManager.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoscopicsManager.h"
#include "interfaces/AnnouncementManager.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "profiles/ProfileManager.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/SkinSettings.h"
#include "settings/lib/Setting.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XBMCTinyXML.h"
#include "utils/log.h"
#include "video/dialogs/GUIDialogFullScreenInfo.h"
#include "windowing/WinSystem.h"

#include <set>

using namespace KODI::MESSAGING;

CApplicationSkinHandling::CApplicationSkinHandling(IMsgTargetCallback* msgCb,
                                                   IWindowManagerCallback* wCb,
                                                   bool& bInitializing)
  : m_msgCb(msgCb), m_wCb(wCb), m_bInitializing(bInitializing)
{
}

bool CApplicationSkinHandling::LoadSkin(const std::string& skinID)
{
  return TryLoadSkin(skinID, false);
}

bool CApplicationSkinHandling::TryLoadSkin(const std::string& skinID, bool recoveringProfile)
{
  std::shared_ptr<ADDON::CSkinInfo> skin;
  {
    ADDON::AddonPtr addon;
    if (!CServiceBroker::GetAddonMgr().GetAddon(skinID, addon, ADDON::AddonType::SKIN,
                                                ADDON::OnlyEnabled::CHOICE_YES))
      return false;
    skin = std::static_pointer_cast<ADDON::CSkinInfo>(addon);
  }

  // Check before pausing the player or releasing the only usable interface.
  // A legacy skin may supply its resolutions as directories. Read user settings
  // later, after UnloadSkin has saved them, even on a same-skin reload.
  skin->LoadResolutions();
  if (!skin->PrepareHome())
  {
    CLog::Log(LOGERROR, "failed to load requested skin '{}'", skin->ID());
    return false;
  }

  if (recoveringProfile)
  {
    // Do not select an unavailable add-on or carry across the other profile's
    // style. Apply defaults only after checking the replacement in this account.
    const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    m_ignoreSkinSettingChanges = true;
    const bool selected = settings->SetString(CSettings::SETTING_LOOKANDFEEL_SKIN, skinID);
    if (selected)
    {
      for (const auto id : {CSettings::SETTING_LOOKANDFEEL_SKINCOLORS,
                            CSettings::SETTING_LOOKANDFEEL_SKINTHEME,
                            CSettings::SETTING_LOOKANDFEEL_FONT})
      {
        auto item = settings->GetSetting(id);
        if (item && !item->IsDefault())
          item->Reset();
      }
    }
    m_ignoreSkinSettingChanges = false;
    if (!selected)
      return false;
  }

  const bool profileChange = !m_saveSkinOnUnloading;
  // store player and rendering state
  bool bPreviousPlayingState = false;

  enum class RENDERING_STATE
  {
    NONE,
    VIDEO,
    GAME,
  } previousRenderingState = RENDERING_STATE::NONE;

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPlayer = components.GetComponent<CApplicationPlayer>();
  if (appPlayer && appPlayer->IsPlayingVideo())
  {
    bPreviousPlayingState = !appPlayer->IsPausedPlayback();
    if (bPreviousPlayingState)
      appPlayer->Pause();
    appPlayer->FlushRenderer();
    if (!profileChange &&
        CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_VIDEO)
    {
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_HOME);
      previousRenderingState = RENDERING_STATE::VIDEO;
    }
    else if (!profileChange &&
             CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow() == WINDOW_FULLSCREEN_GAME)
    {
      CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_HOME);
      previousRenderingState = RENDERING_STATE::GAME;
    }
  }

  std::unique_lock lock(CServiceBroker::GetWinSystem()->GetGfxContext());

  // store current active window with its focused control
  int currentWindowID = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
  int currentFocusedControlID = -1;
  if (currentWindowID != WINDOW_INVALID)
  {
    CGUIWindow* pWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(currentWindowID);
    if (pWindow)
      currentFocusedControlID = pWindow->GetFocusedControlID();
  }

  UnloadSkin();

  if (currentWindowID == WINDOW_SCREENSAVER)
  {
    // the screensaver may have just been woken up as part of UnloadSkin(), which navigates back
    // to whatever window was active before the screensaver kicked in; restore that window
    // instead of blindly reactivating the (now defunct) screensaver window
    currentWindowID = CServiceBroker::GetGUI()->GetWindowManager().GetActiveWindow();
    currentFocusedControlID = -1;
  }

  skin->Start();

  // migrate any skin-specific settings that are still stored in guisettings.xml
  CSkinSettings::GetInstance().MigrateSettings(skin);

  CLog::Log(LOGINFO, "  load skin from: {} (version: {})", skin->Path(),
            skin->Version().asString());
  CServiceBroker::GetGUI()->SetSkinInfo(skin);

  CLog::Log(LOGINFO, "  load fonts for skin...");
  CServiceBroker::GetWinSystem()->GetGfxContext().SetMediaDir(skin->Path());
  g_directoryCache.ClearSubPaths(CURL(skin->Path()));

  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  CServiceBroker::GetGUI()->GetColorManager().Load(
      settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKINCOLORS));

  skin->LoadIncludes();

  g_fontManager.LoadFonts(settings->GetString(CSettings::SETTING_LOOKANDFEEL_FONT));

  // load the skin strings in
  //! @todo Move skin language files to resources/language/ to match other addon structure
  const std::string langPath = URIUtils::AddFileToFolder(skin->Path(), "language/");
  CServiceBroker::GetResourcesComponent().GetLocalizeStrings().LoadAddonStrings(
      langPath, settings->GetString(CSettings::SETTING_LOCALE_LANGUAGE), skin->ID());
  // Hades: the player information of Hades says its words with Estuary's strings in every skin
  // ($ADDON[skin.estuary n] in system/hades, for a skin without its pages). The strings of an
  // add-on are loaded from its resources/language/ (CLangInfo::SetLanguage()), and those of a skin
  // from its language/ only while it is the skin: with another skin, Estuary's are loaded here too
  // (again with each language, which reloads the skin).
  if (skin->ID() != "skin.estuary")
  {
    ADDON::AddonPtr estuary;
    if (CServiceBroker::GetAddonMgr().GetAddon("skin.estuary", estuary, ADDON::AddonType::SKIN,
                                               ADDON::OnlyEnabled::CHOICE_NO))
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().LoadAddonStrings(
          URIUtils::AddFileToFolder(estuary->Path(), "language/"),
          settings->GetString(CSettings::SETTING_LOCALE_LANGUAGE), "skin.estuary");
  }
  skin->LoadTimers();

  const auto start = std::chrono::steady_clock::now();

  CLog::Log(LOGINFO, "  load new skin...");

  // Load custom windows
  LoadCustomWindows();

  const auto end = std::chrono::steady_clock::now();
  std::chrono::duration<double, std::milli> duration = end - start;

  CLog::Log(LOGDEBUG, "Load Skin XML: {:.2f} ms", duration.count());

  CLog::Log(LOGINFO, "  initialize new skin...");
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(m_msgCb);
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(&CServiceBroker::GetPlaylistPlayer());
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(&g_fontManager);
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(
      &CServiceBroker::GetGUI()->GetTextureCallbackManager());
  CServiceBroker::GetGUI()->GetWindowManager().AddMsgTarget(
      &CServiceBroker::GetGUI()->GetStereoscopicsManager());
  CServiceBroker::GetGUI()->GetWindowManager().SetCallback(*m_wCb);

  //@todo should be done by GUIComponents
  CServiceBroker::GetGUI()->GetWindowManager().Initialize();
  CServiceBroker::GetGUI()->GetAudioManager().Enable(true);
  CServiceBroker::GetGUI()->GetAudioManager().Load();
  CServiceBroker::GetTextureCache()->Initialize();

  if (skin->HasSkinFile("DialogFullScreenInfo.xml"))
    CServiceBroker::GetGUI()->GetWindowManager().Add(new CGUIDialogFullScreenInfo);

  CLog::Log(LOGINFO, "  skin loaded...");

  // leave the graphics lock
  lock.unlock();

  // The profile manager owns the next window after a login. In particular,
  // the neutral splash does not set the usual active bit for a skin window.
  if (!profileChange && currentWindowID != WINDOW_INVALID)
  {
    auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
    windows.ActivateWindow(currentWindowID);
    const int activeWindowID = windows.GetActiveWindow();
    CGUIWindow* window = windows.GetWindow(activeWindowID);
    // A custom window can disappear or a window can refuse activation.
    // The history may still name the deactivated window underneath.
    if ((!window || !window->IsWindowOpen()) && currentWindowID != WINDOW_HOME)
      windows.ActivateWindow(WINDOW_HOME);
    else if (window && activeWindowID == currentWindowID && currentFocusedControlID > 0 &&
             window->HasSaveLastControl() && window->GetFirstFocusableControl(currentFocusedControlID))
    {
      // GUI_MSG_SETFOCUS unfocuses the default before looking up the new
      // control. Never send it a stale id from the previous appearance.
      CGUIMessage msg(GUI_MSG_SETFOCUS, currentWindowID, currentFocusedControlID, 0);
      window->OnMessage(msg);
    }
  }

  // restore player and rendering state
  if (appPlayer && appPlayer->IsPlayingVideo())
  {
    if (bPreviousPlayingState)
      appPlayer->Pause();

    switch (previousRenderingState)
    {
      case RENDERING_STATE::VIDEO:
        CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_FULLSCREEN_VIDEO);
        break;
      case RENDERING_STATE::GAME:
        CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_FULLSCREEN_GAME);
        break;
      default:
        break;
    }
  }

  return true;
}

void CApplicationSkinHandling::UnloadSkin()
{
  CGUIComponent* gui = CServiceBroker::GetGUI();
  if (gui == nullptr)
    return;

  std::shared_ptr<ADDON::CSkinInfo> skin = gui->GetSkinInfo();
  if (skin && m_saveSkinOnUnloading)
    skin->SaveSettings();
  else if (!m_saveSkinOnUnloading)
    m_saveSkinOnUnloading = true;

  if (skin)
  {
    skin->Unload();
    CServiceBroker::GetResourcesComponent().GetLocalizeStrings().ClearAddonStrings(skin->ID());
  }

  gui->GetAudioManager().Enable(false);

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  if (appPower && appPower->IsInScreenSaver())
    appPower->WakeUpScreenSaverAndDPMS();

  gui->GetWindowManager().DeInitialize();

  const std::shared_ptr<CTextureCache> textureCache{CServiceBroker::GetTextureCache()};
  if (textureCache)
    textureCache->Deinitialize();

  // remove the skin-dependent window
  gui->GetWindowManager().Delete(WINDOW_DIALOG_FULLSCREEN_INFO);

  gui->GetTextureManager().Cleanup();
  gui->GetLargeTextureManager().CleanupUnusedImages(true);

  g_fontManager.Clear();

  gui->GetColorManager().Clear();

  gui->GetInfoManager().Clear();

  m_previewOrigin.reset();
  gui->UnloadSkin();
  CLog::Log(LOGINFO, "Unloaded skin");
}

bool CApplicationSkinHandling::LoadCustomWindows()
{
  // Start from wherever home.xml is
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (!skin)
    return false;

  std::vector<std::string> vecSkinPath;
  skin->GetSkinPaths(vecSkinPath);

  // A skin can have more than one <res> folder (e.g. a resolution/aspect-matched folder
  // plus a default fallback folder). The same custom*.xml is commonly present, unchanged,
  // in more than one of these folders, so track which files have already been processed
  // to tell an expected duplicate from a genuine window id collision.
  std::set<std::string> processedSkinFiles;

  for (const auto& skinPath : vecSkinPath)
  {
    CLog::Log(LOGINFO, "Loading custom window XMLs from skin path {}", skinPath);

    CFileItemList items;
    if (XFILE::CDirectory::GetDirectory(skinPath, items, ".xml", XFILE::DIR_FLAG_NO_FILE_DIRS))
    {
      for (const auto& item : items)
      {
        if (item->IsFolder())
          continue;

        std::string skinFile = URIUtils::GetFileName(item->GetPath());
        if (StringUtils::StartsWithNoCase(skinFile, "custom"))
        {
          std::string skinFileLower = skinFile;
          StringUtils::ToLower(skinFileLower);

          CXBMCTinyXML xmlDoc;
          if (!xmlDoc.LoadFile(item->GetPath()))
          {
            CLog::Log(LOGERROR, "Unable to load custom window XML {}. Line {}\n{}", item->GetPath(),
                      xmlDoc.ErrorRow(), xmlDoc.ErrorDesc());
            continue;
          }

          // Root element should be <window>
          TiXmlElement* pRootElement = xmlDoc.RootElement();
          std::string strValue = pRootElement->Value();
          if (!StringUtils::EqualsNoCase(strValue, "window"))
          {
            CLog::Log(LOGERROR, "No <window> root element found for custom window in {}", skinFile);
            continue;
          }

          int id = WINDOW_INVALID;

          // Read the type attribute or element to get the window type to create
          // If no type is specified, create a CGUIWindow as default
          std::string strType;
          if (pRootElement->Attribute("type"))
            strType = pRootElement->Attribute("type");
          else
          {
            const TiXmlNode* pType = pRootElement->FirstChild("type");
            if (pType && pType->FirstChild())
              strType = pType->FirstChild()->Value();
          }

          // Read the id attribute or element to get the window id
          if (!pRootElement->Attribute("id", &id))
          {
            const TiXmlNode* pType = pRootElement->FirstChild("id");
            if (pType && pType->FirstChild())
              id = atol(pType->FirstChild()->Value());
          }

          int windowId = id + WINDOW_HOME;
          if (id == WINDOW_INVALID ||
              CServiceBroker::GetGUI()->GetWindowManager().GetWindow(windowId))
          {
            // A skin file of the same name was already successfully loaded from a
            // higher-priority skin path (e.g. the resolution-matched <res> folder). This is
            // the expected fallback duplicate from a lower-priority <res> folder, not a
            // genuine id collision, so skip it quietly.
            if (id != WINDOW_INVALID &&
                processedSkinFiles.find(skinFileLower) != processedSkinFiles.end())
            {
              CLog::Log(LOGDEBUG,
                        "Skipping duplicate custom window {} already loaded from a "
                        "higher-priority skin path",
                        skinFile);
              continue;
            }

            // No id specified or id already in use
            CLog::Log(LOGERROR, "No id specified or id already in use for custom window in {}",
                      skinFile);
            continue;
          }

          CGUIWindow* pWindow = nullptr;
          bool hasVisibleCondition = false;

          if (StringUtils::EqualsNoCase(strType, "dialog"))
          {
            DialogModalityType modality = DialogModalityType::MODAL;
            hasVisibleCondition = pRootElement->FirstChildElement("visible") != nullptr;
            // By default dialogs that have visible conditions are considered modeless unless explicitly
            // set to "modal" by the skinner using the "modality" attribute in the root XML element of the window
            if (hasVisibleCondition &&
                (!pRootElement->Attribute("modality") ||
                 !StringUtils::EqualsNoCase(pRootElement->Attribute("modality"), "modal")))
              modality = DialogModalityType::MODELESS;

            pWindow = new CGUIDialog(windowId, skinFile, modality);
          }
          else if (StringUtils::EqualsNoCase(strType, "submenu"))
          {
            pWindow = new CGUIDialogSubMenu(windowId, skinFile);
          }
          else if (StringUtils::EqualsNoCase(strType, "buttonmenu"))
          {
            pWindow = new CGUIDialogButtonMenu(windowId, skinFile);
          }
          else
          {
            pWindow = new CGUIWindow(windowId, skinFile);
          }

          if (!pWindow)
          {
            CLog::Log(LOGERROR, "Failed to create custom window from {}", skinFile);
            continue;
          }

          pWindow->SetCustom(true);

          // Determining whether our custom dialog is modeless (visible condition is present)
          // will be done on load. Therefore we need to initialize the custom dialog on gui init.
          pWindow->SetLoadType(hasVisibleCondition ? CGUIWindow::LOAD_ON_GUI_INIT
                                                   : CGUIWindow::KEEP_IN_MEMORY);

          CServiceBroker::GetGUI()->GetWindowManager().AddCustomWindow(pWindow);
          processedSkinFiles.insert(skinFileLower);
        }
      }
    }
  }
  return true;
}

void CApplicationSkinHandling::AbortProfileLoad()
{
  // The settings path may have changed without a usable profile. Drop
  // queued choices, prepared documents and writes belonging to its predecessor.
  m_profileLoadFailed = true;
  m_pendingSkinReload = false;
  m_pendingSkinReloadConfirm = false;
  m_skinChoice = nullptr;
  m_previewOrigin.reset();
  m_returnQueued = false;
  m_confirmSkinChange = true;
  m_saveSkinOnUnloading = true;
  if (const auto skin = CServiceBroker::GetGUI()->GetSkinInfo())
  {
    skin->DiscardPreparedHome();
    skin->DetachProfile();
  }
}

void CApplicationSkinHandling::ReloadSkin(bool confirm)
{
  // A message posted before a failed switch must not dismiss the login screen.
  if (m_profileLoadFailed)
    return;

  auto gui = CServiceBroker::GetGUI();
  if (gui == nullptr)
    return;

  // Closing a view can process the previous account's queued reload
  // before the destination has even installed its settings.
  if (gui->GetWindowManager().IsSwitchingProfile() &&
      !CServiceBroker::GetSettingsComponent()->GetProfileManager()->IsProfileWindowPending())
    return;

  auto skin = gui->GetSkinInfo();
  if (!skin || m_bInitializing)
  {
    // Startup posts UI_READY separately. A login's only reload can
    // reach us first. Keep it until startup and nested rendering end.
    if (skin && gui->GetWindowManager().IsSwitchingProfile())
      m_pendingSkinReload = true;
    return;
  }

  // Reloading destroys every control in every window, and the GUI message handlers
  // suspended below a nested render loop still hold pointers into that tree. Wait for
  // the stack to unwind.
  if (gui->GetWindowManager().IsNested())
  {
    m_pendingSkinReload = true;
    m_pendingSkinReloadConfirm = m_pendingSkinReloadConfirm || confirm;
    return;
  }

  // Messages can drain before ProcessPendingSkinReload. Merge the pending
  // request here as well, and expire any confirmation when logging in.
  const bool loadingProfile = !m_saveSkinOnUnloading;
  bool usableSkin = true;
  confirm = m_saveSkinOnUnloading && (confirm || m_pendingSkinReloadConfirm);
  m_pendingSkinReload = false;
  m_pendingSkinReloadConfirm = false;
  m_returnQueued = false;

  CGUIMessage msg(GUI_MSG_LOAD_SKIN, -1, gui->GetWindowManager().GetActiveWindow());
  gui->GetWindowManager().SendMessage(msg);

  // Let listeners (e.g. addons with their own custom windows) know the skin is about
  // to be unloaded before the window manager tears their windows down, since the C++
  // OnDeinitWindow path gives the script engine no way to react in time.
  CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::GUI, "OnSkinUnloading");

  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  // A resize or language reload can reach the queue before the choice. Consume
  // it once on the GUI thread, after any nested render loop has unwound.
  auto previous = m_skinChoice.exchange(nullptr);
  if (previous && (!m_saveSkinOnUnloading || previous->from.lock() != skin))
    previous.reset();
  // The visible preview is not a baseline until the user has accepted it.
  if (previous && m_previewOrigin)
    previous = m_previewOrigin;
  const std::string oldSkin = previous ? previous->id : skin->ID();
  const std::string newSkin = settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN);
  const auto profileId = []
  {
    return CServiceBroker::GetSettingsComponent()->GetProfileManager()->GetCurrentProfileId();
  };
  const int owner = (previous || confirm) ? profileId() : -1;
  const auto stillCurrent = [&]
  {
    return !m_profileLoadFailed && m_saveSkinOnUnloading && owner == profileId() &&
           !m_skinChoice.load() &&
           settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKIN) == newSkin;
  };
  const auto undo = [&]
  {
    if (!previous || !stillCurrent())
      return;

    // Set the id first. Changing it rebuilds the lists against the skin still
    // on screen, which may not have the previous theme, color scheme or font.
    m_ignoreSkinSettingChanges = true;
    const bool restored = settings->SetString(CSettings::SETTING_LOOKANDFEEL_SKIN, oldSkin);
    if (restored)
    {
      settings->SetString(CSettings::SETTING_LOOKANDFEEL_SKINTHEME, previous->theme);
      settings->SetString(CSettings::SETTING_LOOKANDFEEL_SKINCOLORS, previous->colors);
      settings->SetString(CSettings::SETTING_LOOKANDFEEL_FONT, previous->font);
    }
    m_ignoreSkinSettingChanges = false;
    // A rejected file leaves the old instance on screen. Reloading it
    // would pause and flush a playing video even though nothing changed.
    if (restored && oldSkin != newSkin && gui->GetSkinInfo() != previous->from.lock())
    {
      m_returnQueued = true;
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                                 "ReloadSkin");
    }
  };

  if (previous && newSkin == oldSkin)
  {
    // The user chose the original skin again before the message was delivered.
    undo();
    previous.reset();
  }

  if (LoadSkin(newSkin))
  {
    // The new skin is up and the previous active window has been restored, so listeners
    // can safely rebuild any windows they had open.
    CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::GUI, "OnSkinLoaded");

    if ((previous || confirm) && m_confirmSkinChange)
    {
      const auto candidate = gui->GetSkinInfo();
      m_previewOrigin = previous;
      const auto choice = HELPERS::ShowYesNoDialogText(CVariant{13123}, CVariant{13111},
                                                       CVariant{""}, CVariant{""}, 30000);
      // Returning to the previous skin is queued. Do not keep its rejected
      // replacement's document alive until that message is delivered.
      if (candidate && (choice != HELPERS::DialogResponse::CHOICE_YES || !m_saveSkinOnUnloading))
        candidate->DiscardPreparedHome();

      // The dialog can process messages, including a login or another selection.
      if (gui->GetSkinInfo() == candidate && stillCurrent())
      {
        if (choice == HELPERS::DialogResponse::CHOICE_YES)
        {
          m_previewOrigin.reset();
          // Only the settings window writes what it leaves. A skin that was kept
          // after an add-on or JSON-RPC set it must outlive a power cut as well.
          settings->Save();
          gui->GetWindowManager().ActivateWindow(WINDOW_STARTUP_ANIM);
        }
        else if (previous)
          undo();
        else if (newSkin != oldSkin)
        {
          // An explicit ReloadSkin(confirm) need not have a setting callback.
          // In that case only the original id is available for recovery.
          m_confirmSkinChange = false;
          settings->SetString(CSettings::SETTING_LOOKANDFEEL_SKIN, oldSkin);
        }
      }
    }
  }
  else
  {
    // Tell listeners the reload has failed so anyone that reacted to OnSkinUnloading
    // doesn't wait forever. The fallback to the default skin below reloads again and
    // announces its own events.
    CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::GUI, "OnSkinLoadFailed");

    // Prefer the working skin on a failed preview. If it too is now
    // unavailable, the following plain reload can still use the default.
    auto setting = settings->GetSetting(CSettings::SETTING_LOOKANDFEEL_SKIN);
    if (!setting)
    {
      CLog::Log(LOGFATAL, "Failed to load setting for: {}", CSettings::SETTING_LOOKANDFEEL_SKIN);
      return;
    }

    std::string defaultSkin = std::static_pointer_cast<CSettingString>(setting)->GetDefault();
    if (previous)
      undo();
    else if (newSkin != defaultSkin)
    {
      m_confirmSkinChange = false;
      setting->Reset();
    }
    else if (!m_saveSkinOnUnloading)
    {
      // Login failed even with the default. Reopen the last accepted skin
      // from this profile's own settings, never an unconfirmed preview.
      const std::string fallback = m_previewOrigin ? m_previewOrigin->id : skin->ID();
      m_previewOrigin.reset();
      if (fallback != newSkin && TryLoadSkin(fallback, true))
        CServiceBroker::GetAnnouncementManager()->Announce(ANNOUNCEMENT::GUI, "OnSkinLoaded");
      else
      {
        // No usable replacement. Keep the visible controls and do not
        // suppress confirmation for the next manual choice.
        skin->DiscardPreparedHome();
        skin->DetachProfile();
        usableSkin = false;
        m_saveSkinOnUnloading = true;
      }
    }
    // Report the failure even if recovery succeeded. Never loop on a missing default.
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Error,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24102),
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(24103));
  }
  m_confirmSkinChange = true;
  if (loadingProfile && m_saveSkinOnUnloading)
    CServiceBroker::GetSettingsComponent()->GetProfileManager()->FinishProfileWindow(usableSkin);
}

void CApplicationSkinHandling::ProcessPendingSkinReload()
{
  if (!m_pendingSkinReload)
    return;

  const auto gui = CServiceBroker::GetGUI();
  if (gui == nullptr || gui->GetWindowManager().IsNested())
    return;

  ReloadSkin(false);
}

bool CApplicationSkinHandling::OnSettingChanged(const CSetting& setting)
{
  const std::string& settingId = setting.GetId();

  if (settingId == CSettings::SETTING_LOOKANDFEEL_SKIN ||
      settingId == CSettings::SETTING_LOOKANDFEEL_FONT ||
      settingId == CSettings::SETTING_LOOKANDFEEL_SKINTHEME ||
      settingId == CSettings::SETTING_LOOKANDFEEL_SKINCOLORS)
  {
    // check if we should ignore this change event due to changing skins in which case we have to
    // change several settings and each one of them could lead to a complete skin reload which would
    // result in multiple skin reloads. Therefore we manually specify to ignore specific settings
    // which are going to be changed.
    if (m_ignoreSkinSettingChanges)
      return true;

    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    if (settingId == CSettings::SETTING_LOOKANDFEEL_SKIN)
    {
      const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
      if (skin && m_confirmSkinChange)
      {
        // The dependent option lists run after this callback. Capture the
        // original values before those lists or the defaults can change them.
        // Further choices before dispatch share this snapshot and message.
        const auto pending = m_skinChoice.load();
        if (pending && pending->from.lock() == skin)
          return true;
        m_skinChoice = std::make_shared<SkinChoice>(
            skin, skin->ID(), settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKINTHEME),
            settings->GetString(CSettings::SETTING_LOOKANDFEEL_SKINCOLORS),
            settings->GetString(CSettings::SETTING_LOOKANDFEEL_FONT));
      }

      m_ignoreSkinSettingChanges = true;
      for (const auto id : {CSettings::SETTING_LOOKANDFEEL_SKINCOLORS,
                            CSettings::SETTING_LOOKANDFEEL_SKINTHEME,
                            CSettings::SETTING_LOOKANDFEEL_FONT})
      {
        auto item = settings->GetSetting(id);
        if (item && !item->IsDefault())
          item->Reset();
      }
    }
    else if (settingId == CSettings::SETTING_LOOKANDFEEL_SKINTHEME)
    {
      std::shared_ptr<CSettingString> skinColorsSetting = std::static_pointer_cast<CSettingString>(
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
              CSettings::SETTING_LOOKANDFEEL_SKINCOLORS));
      std::shared_ptr<CSettingString> skinFontSetting = std::static_pointer_cast<CSettingString>(
          CServiceBroker::GetSettingsComponent()->GetSettings()->GetSetting(
              CSettings::SETTING_LOOKANDFEEL_FONT));
      m_ignoreSkinSettingChanges = true;

      // we also need to adjust the skin color theme and fontset
      std::string theme = static_cast<const CSettingString&>(setting).GetValue();
      if (setting.IsDefault() || StringUtils::EqualsNoCase(theme, "Textures.xbt"))
      {
        skinColorsSetting->Reset();
        skinFontSetting->Reset();
      }
      else
      {
        URIUtils::RemoveExtension(theme);
        skinColorsSetting->SetValue(theme);
        skinFontSetting->SetValue(theme);
      }
    }

    m_ignoreSkinSettingChanges = false;

    // Reuse the queued return for a new choice made before it is delivered.
    if (skin && !m_returnQueued)
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                                                 "ReloadSkin");
  }
  else if (settingId == CSettings::SETTING_LOOKANDFEEL_SKINZOOM)
  {
    CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_WINDOW_RESIZE);
    CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
  }
  else
    return false;

  return true;
}

void CApplicationSkinHandling::ProcessSkin() const
{
  auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
  if (skin)
    skin->ProcessTimers();
}
