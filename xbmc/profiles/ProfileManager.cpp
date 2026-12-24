/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProfileManager.h"

#include "ContextMenuManager.h" //! @todo Remove me
#include "DatabaseManager.h"
#include "FileItem.h"
#include "GUIInfoManager.h"
#include "GUIPassword.h"
#include "PasswordManager.h"
#include "PlayListPlayer.h" //! @todo Remove me
#include "ServiceBroker.h"
#include "TextureCache.h"
#include "Util.h"
#include "addons/AddonManager.h" //! @todo Remove me
#include "addons/Service.h" //! @todo Remove me
#include "addons/Skin.h"
#include "application/Application.h" //! @todo Remove me
#include "application/ApplicationPowerHandling.h"
#include "application/ApplicationSkinHandling.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "events/EventLog.h"
#include "events/EventLogManager.h"
#include "favourites/FavouritesService.h" //! @todo Remove me
#include "filesystem/Directory.h"
#include "filesystem/DirectoryCache.h"
#include "filesystem/File.h"
#include "filesystem/SpecialProtocol.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoscopicsManager.h" //! @todo Remove me
#include "input/InputManager.h"
#include "music/MusicLibraryQueue.h"
#include "network/Network.h" //! @todo Remove me
#include "network/NetworkServices.h" //! @todo Remove me
#include "pvr/PVRManager.h" //! @todo Remove me
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/HadesPcmSound.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/SettingsManager.h"
#if !defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
#include "storage/DetectDVDType.h"
#endif
#include "threads/SingleLock.h"
#include "utils/FileUtils.h"
#include "utils/StringUtils.h"
#include "utils/URIUtils.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"
#include "video/VideoLibraryQueue.h" //! @todo Remove me
#include "weather/WeatherManager.h" //! @todo Remove me

#include <algorithm>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

//! @todo
//! eventually the profile should dictate where special://masterprofile/ is
//! but for now it makes sense to leave all the profile settings in a user
//! writeable location like special://masterprofile/
#define PROFILES_FILE     "special://masterprofile/profiles.xml"

#define XML_PROFILES      "profiles"
#define XML_AUTO_LOGIN    "autologin"
#define XML_LAST_LOADED   "lastloaded"
#define XML_LOGIN_SCREEN  "useloginscreen"
#define XML_NEXTID        "nextIdProfile"
#define XML_PROFILE       "profile"

using namespace KODI;
using namespace XFILE;

static CProfile EmptyProfile;

namespace
{
// Closing a window can pump another profile message on the same thread.
// A nested switch must not wait for its caller or stop the new services.
class ProfileChange
{
public:
  explicit ProfileChange(std::atomic_flag& busy)
    : m_active(busy), m_owner(!m_active.test_and_set())
  {
  }

  ProfileChange(const ProfileChange&) = delete;
  ProfileChange& operator=(const ProfileChange&) = delete;
  ~ProfileChange()
  {
    if (m_owner)
      m_active.clear();
  }

  explicit operator bool() const { return m_owner; }

private:
  std::atomic_flag& m_active;
  const bool m_owner;
};

bool SameAccount(const CProfile* current, const CProfile& expected)
{
  return current && current->getId() == expected.getId() &&
         current->getDirectory() == expected.getDirectory() &&
         current->getLockMode() == expected.getLockMode() &&
         current->getLockCode() == expected.getLockCode();
}
} // namespace

CProfileManager::CProfileManager() : m_eventLogs(new CEventLogManager)
{
}

CProfileManager::~CProfileManager() = default;

void CProfileManager::Initialize(const std::shared_ptr<CSettings>& settings)
{
  m_settings = settings;

  if (m_settings->IsLoaded())
    OnSettingsLoaded();

  m_settings->GetSettingsManager()->RegisterSettingsHandler(this);
  m_settings->GetSettingsManager()->RegisterCallback(this, {CSettings::SETTING_EVENTLOG_SHOW});
}

void CProfileManager::Uninitialize()
{
  m_settings->GetSettingsManager()->UnregisterCallback(this);
  m_settings->GetSettingsManager()->UnregisterSettingsHandler(this);
}

void CProfileManager::OnSettingsLoaded()
{
  // check them all
  std::string strDir = m_settings->GetString(CSettings::SETTING_SYSTEM_PLAYLISTSPATH);
  if (strDir == "set default" || strDir.empty())
  {
    strDir = "special://profile/playlists/";
    m_settings->SetString(CSettings::SETTING_SYSTEM_PLAYLISTSPATH, strDir);
  }

  CDirectory::Create(strDir);
  CDirectory::Create(URIUtils::AddFileToFolder(strDir,"music"));
  CDirectory::Create(URIUtils::AddFileToFolder(strDir,"video"));
  CDirectory::Create(URIUtils::AddFileToFolder(strDir,"mixed"));
}

void CProfileManager::OnSettingsSaved() const
{
  // save mastercode
  Save();
}

void CProfileManager::OnSettingsCleared()
{
  Clear();
}

bool CProfileManager::Load()
{
  bool ret = true;
  const std::string file = PROFILES_FILE;

  std::unique_lock lock(m_critical);

  // clear out our profiles
  m_profiles.clear();

  if (CFile::Exists(file))
  {
    CXBMCTinyXML profilesDoc;
    if (profilesDoc.LoadFile(file))
    {
      const TiXmlElement *rootElement = profilesDoc.RootElement();
      if (rootElement && StringUtils::EqualsNoCase(rootElement->Value(), XML_PROFILES))
      {
        XMLUtils::GetUInt(rootElement, XML_LAST_LOADED, m_lastUsedProfile);
        XMLUtils::GetBoolean(rootElement, XML_LOGIN_SCREEN, m_usingLoginScreen);
        XMLUtils::GetInt(rootElement, XML_AUTO_LOGIN, m_autoLoginProfile);
        XMLUtils::GetInt(rootElement, XML_NEXTID, m_nextProfileId);

        std::string defaultDir("special://home/userdata");
        if (!CDirectory::Exists(defaultDir))
          defaultDir = "special://xbmc/userdata";

        const TiXmlElement* pProfile = rootElement->FirstChildElement(XML_PROFILE);
        while (pProfile)
        {
          CProfile profile(defaultDir);
          profile.Load(pProfile, GetNextProfileId());
          AddProfile(profile);

          pProfile = pProfile->NextSiblingElement(XML_PROFILE);
        }
      }
      else
      {
        CLog::Log(LOGERROR, "CProfileManager: error loading {}, no <profiles> node", file);
        ret = false;
      }
    }
    else
    {
      CLog::Log(LOGERROR, "CProfileManager: error loading {}, Line {}\n{}", file,
                profilesDoc.ErrorRow(), profilesDoc.ErrorDesc());
      ret = false;
    }
  }
  if (!ret)
  {
    CLog::Log(LOGERROR,
              "Failed to load profile - might be corrupted - falling back to master profile");
    m_profiles.clear();
    CFile::Delete(file);

    ret = true;
  }

  if (m_profiles.empty())
  { // add the master user
    CProfile profile("special://masterprofile/", "Master user", MASTER_PROFILE_ID);
    AddProfile(profile);
  }

  // check the validity of the previous profile index
  if (m_lastUsedProfile >= m_profiles.size())
    m_lastUsedProfile = MASTER_PROFILE_ID;

  SetCurrentProfileId(m_lastUsedProfile);

  // check the validity of the auto login profile index
  if (m_autoLoginProfile < INVALID_PROFILE_ID ||
      m_autoLoginProfile >= static_cast<int>(m_profiles.size()))
    m_autoLoginProfile = INVALID_PROFILE_ID;
  else if (m_autoLoginProfile > INVALID_PROFILE_ID)
    SetCurrentProfileId(m_autoLoginProfile);

  // the login screen runs as the master profile, so if we're using this, we need to ensure
  // we switch to the master profile
  if (m_usingLoginScreen)
    SetCurrentProfileId(MASTER_PROFILE_ID);

  return ret;
}

bool CProfileManager::Save() const
{
  const std::string file = PROFILES_FILE;

  std::unique_lock lock(m_critical);

  CXBMCTinyXML xmlDoc;
  TiXmlElement xmlRootElement(XML_PROFILES);
  TiXmlNode *pRoot = xmlDoc.InsertEndChild(xmlRootElement);
  if (pRoot == nullptr)
    return false;

  XMLUtils::SetInt(pRoot, XML_LAST_LOADED, m_currentProfile);
  XMLUtils::SetBoolean(pRoot, XML_LOGIN_SCREEN, m_usingLoginScreen);
  XMLUtils::SetInt(pRoot, XML_AUTO_LOGIN, m_autoLoginProfile);
  XMLUtils::SetInt(pRoot, XML_NEXTID, m_nextProfileId);

  for (const auto& profile : m_profiles)
    profile.Save(pRoot);

  // save the file
  return xmlDoc.SaveFile(file);
}

void CProfileManager::Clear()
{
  AE::SOUND::LeaveProfile();
  std::unique_lock lock(m_critical);
  m_usingLoginScreen = false;
  m_profileLoadedForLogin = false;
  m_previousProfileLoadedForLogin = false;
  m_lastUsedProfile = MASTER_PROFILE_ID;
  m_nextProfileId = MASTER_PROFILE_ID;
  SetCurrentProfileId(MASTER_PROFILE_ID);
  m_profiles.clear();
}

void CProfileManager::PrepareLoadProfile(unsigned int profileIndex)
{
  CContextMenuManager &contextMenuManager = CServiceBroker::GetContextMenuManager();
  PVR::CPVRManager &pvrManager = CServiceBroker::GetPVRManager();
  CNetworkBase &networkManager = CServiceBroker::GetNetwork();

  contextMenuManager.Deinit();

  // Service workers may be waiting for the GUI as well as a profile read.
  g_application.StopServiceAddons();

  // stop PVR related services
  pvrManager.Stop();

  if (profileIndex != MASTER_PROFILE_ID || !IsMasterProfile())
    networkManager.NetworkMessage(CNetworkBase::SERVICES_DOWN, 1);
}

bool CProfileManager::IsProfileWindowPending() const
{
  std::unique_lock lock(m_critical);
  return m_pendingWindow != nullptr;
}

bool CProfileManager::LoadProfile(unsigned int index)
{
  const ProfileChange change(m_profileChange);
  return change && LoadProfileInternal(index);
}

bool CProfileManager::LoadProfileInternal(unsigned int index)
{
  std::unique_lock lock(m_critical);

  if (index >= m_profiles.size() || m_currentProfile >= m_profiles.size())
  {
    CLog::LogF(LOGERROR, "Profile not loaded. Invalid profile id {}", index);
    return false;
  }

  const auto source = m_currentProfile;
  const auto previous = m_profiles[source];
  const auto requested = m_profiles[index];
  const auto stillSelected = [&]
  {
    return source == m_currentProfile && SameAccount(GetProfile(source), previous) &&
           SameAccount(GetProfile(index), requested);
  };
  m_pendingWindow.reset();

  // Close waits for the thumbnail loader. Opening its video database
  // needs this same lock, including any levels held by the caller.
  {
    CSingleExit release(m_critical);
    auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
    AE::SOUND::LeaveProfile();
    windows.BeginProfileSwitch();
    windows.ResetProfileHistory();
    PrepareLoadProfile(index);
  }
  if (!stillSelected())
  {
    // The selected master may no longer own the open databases.
    m_profileDataReady = false;
    CSingleExit release(m_critical);
    AbortProfileLoad();
    return false;
  }

  // The path is selected before loading settings and opening databases.
  // A failed attempt may already have set the index to the master.
  if (index == MASTER_PROFILE_ID && IsMasterProfile() && m_profileDataReady)
  {
    CSingleExit release(m_critical);
    CGUIWindow* pWindow = CServiceBroker::GetGUI()->GetWindowManager().GetWindow(WINDOW_HOME);
    if (pWindow)
      pWindow->ResetControlStates();

    UpdateCurrentProfileDate();
    return FinalizeLoadProfile(requested);
  }

  m_profileDataReady = false;
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  {
    // Texture cleanup also waits for a timer. Finish the outgoing
    // account's saves and workers before redirecting its settings path.
    CSingleExit release(m_critical);
    auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    if (skin && !m_previousProfileLoadedForLogin)
      skin->SaveSettings();

    settings->Unload();
    CServiceBroker::GetTextureCache()->Deinitialize();
    CServiceBroker::GetDatabaseManager().Deinitialize();
  }
  if (!stillSelected())
  {
    CSingleExit release(m_critical);
    AbortProfileLoad();
    return false;
  }

  // UpdateCurrentProfileDate saves the index after database setup.
  SetCurrentProfileId(index, false);
  m_previousProfileLoadedForLogin = false;

  // load the new settings
  if (!settings->Load())
  {
    CLog::Log(LOGFATAL, "CProfileManager: unable to load settings for profile \"{}\"",
              m_profiles.at(index).getName());
    CSingleExit release(m_critical);
    AbortProfileLoad();
    return false;
  }
  settings->SetLoaded();

  CreateProfileFolders();

  // Prepare the new profile's databases for use, including schema checks and migrations
  if (!CServiceBroker::GetDatabaseManager().Initialize())
  {
    CLog::Log(LOGFATAL, "CProfileManager: unable to initialize databases for profile \"{}\"",
              m_profiles.at(index).getName());
    CSingleExit release(m_critical);
    AbortProfileLoad();
    return false;
  }
  m_profileDataReady = true;
  // Depends on database initialization, order matters.
  CServiceBroker::GetTextureCache()->Initialize();
  CServiceBroker::GetInputManager().LoadKeymaps();

  CServiceBroker::GetInputManager().SetMouseEnabled(settings->GetBool(CSettings::SETTING_INPUT_ENABLEMOUSE));

  CGUIComponent* gui = CServiceBroker::GetGUI();
  if (gui)
  {
    CGUIInfoManager& infoMgr = gui->GetInfoManager();
    infoMgr.ResetCache();
    infoMgr.GetInfoProviders().GetGUIControlsInfoProvider().ResetContainerMovingCache();
    infoMgr.GetInfoProviders().GetLibraryInfoProvider().ResetLibraryBools();
  }

  if (m_currentProfile != MASTER_PROFILE_ID)
  {
    CXBMCTinyXML doc;
    if (doc.LoadFile(URIUtils::AddFileToFolder(GetUserDataFolder(), "guisettings.xml")))
    {
      settings->LoadSetting(doc.RootElement(), CSettings::SETTING_MASTERLOCK_MAXRETRIES);
      settings->LoadSetting(doc.RootElement(), CSettings::SETTING_MASTERLOCK_STARTUPLOCK);
    }
  }

  CPasswordManager::GetInstance().Clear();

  // to set labels - shares are reloaded
#if !defined(TARGET_WINDOWS) && defined(HAS_OPTICAL_DRIVE)
  MEDIA_DETECT::CDetectDVDMedia::UpdateState();
#endif

  // init windows
  CGUIMessage msg(GUI_MSG_NOTIFY_ALL, 0, 0, GUI_MSG_WINDOW_RESET);
  CServiceBroker::GetGUI()->GetWindowManager().SendMessage(msg);

  CUtil::DeleteDirectoryCache();
  g_directoryCache.Clear();

  CSingleExit release(m_critical);

  UpdateCurrentProfileDate();
  const bool loadedProfile = FinalizeLoadProfile(requested);
  m_profileLoadedForLogin = false;
  return loadedProfile;
}

void CProfileManager::AbortProfileLoad()
{
  m_profileLoadedForLogin = false;
  g_passwordManager.bMasterUser = false;
  g_application.GetComponent<CApplicationSkinHandling>()->AbortProfileLoad();
  auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  windows.EndProfileSwitch();
  windows.ActivateWindow(WINDOW_LOGIN_SCREEN, {}, true, true);
  windows.Delete(WINDOW_SPLASH);
}

bool CProfileManager::FinalizeLoadProfile(const CProfile& requested)
{
  CContextMenuManager &contextMenuManager = CServiceBroker::GetContextMenuManager();
  ADDON::CServiceAddonManager &serviceAddons = CServiceBroker::GetServiceAddons();
  const PVR::CPVRManager& pvrManager = CServiceBroker::GetPVRManager();
  CNetworkBase &networkManager = CServiceBroker::GetNetwork();
  ADDON::CAddonMgr &addonManager = CServiceBroker::GetAddonMgr();
  CWeatherManager &weatherManager = CServiceBroker::GetWeatherManager();
  CFavouritesService &favouritesManager = CServiceBroker::GetFavouritesService();
  PLAYLIST::CPlayListPlayer &playlistManager = CServiceBroker::GetPlaylistPlayer();
  CStereoscopicsManager &stereoscopicsManager = CServiceBroker::GetGUI()->GetStereoscopicsManager();

  if (m_lastUsedProfile != m_currentProfile)
  {
    playlistManager.ClearPlaylist(PLAYLIST::Id::TYPE_VIDEO);
    playlistManager.ClearPlaylist(PLAYLIST::Id::TYPE_MUSIC);
    playlistManager.SetCurrentPlaylist(PLAYLIST::Id::TYPE_NONE);
  }

  networkManager.NetworkMessage(CNetworkBase::SERVICES_UP, 1);

  // reload the add-ons, or we will first load all add-ons from the master account without checking disabled status
  addonManager.ReInit();

  // Keep the identity that was authorized before closing the old view.
  // Add-on discovery can process a dialog before the language is loaded.
  const auto pending = std::make_shared<ProfileWindow>();
  pending->account = requested;
  {
    std::unique_lock lock(m_critical);
    if (!SameAccount(GetProfile(m_currentProfile), requested))
    {
      m_profileDataReady = false;
      CSingleExit release(m_critical);
      AbortProfileLoad();
      return false;
    }
    pending->loginOnly = m_profileLoadedForLogin;
    m_pendingWindow = pending;
  }
  g_application.SetLoggingIn(true);

  if (!g_application.LoadLanguage(true))
  {
    std::unique_lock lock(m_critical);
    if (m_pendingWindow != pending)
      return false;
    m_pendingWindow.reset();
    CLog::Log(LOGFATAL, "Unable to load language for profile \"{}\"",
              GetCurrentProfile().getName());
    CSingleExit release(m_critical);
    AbortProfileLoad();
    return false;
  }

  weatherManager.Refresh();

  // Restart context menu manager
  contextMenuManager.Init();

  favouritesManager.ReInit(GetProfileUserDataFolder());

  // Start these operations only when a profile is loaded, not on the login screen
  if (!m_profileLoadedForLogin ||
      (m_profileLoadedForLogin && m_lastUsedProfile == MASTER_PROFILE_ID))
  {
    pvrManager.Init();
    serviceAddons.Start();
    g_application.UpdateLibraries();
  }

  stereoscopicsManager.Initialize();

  // LoadLanguage queues ReloadSkin. Services may have processed that
  // message already, while the neutral window was still active.
  std::optional<bool> result;
  {
    std::unique_lock lock(m_critical);
    if (m_pendingWindow != pending)
      return false;
    if (!SameAccount(GetProfile(m_currentProfile), requested))
    {
      m_pendingWindow.reset();
      m_profileDataReady = false;
      CSingleExit release(m_critical);
      AbortProfileLoad();
      return false;
    }
    pending->servicesReady = true;
    result = pending->skinAvailable;
  }
  if (result)
    FinishProfileWindow(*result);
  return true;
}

void CProfileManager::FinishProfileWindow(bool skinAvailable)
{
  // Synchronous completion already belongs to LoadProfileInternal.
  // For deferred completion protect the start window and its PIN dialog.
  const ProfileChange change(m_profileChange);
  bool loginOnly;
  {
    std::unique_lock lock(m_critical);
    if (!m_pendingWindow)
      return;
    // Some services can process messages while starting. Wait for both
    // the active account and its appearance before publishing UI readiness.
    if (!m_pendingWindow->servicesReady)
    {
      m_pendingWindow->skinAvailable = skinAvailable;
      return;
    }
    if (!SameAccount(GetProfile(m_currentProfile), m_pendingWindow->account))
    {
      m_profileDataReady = false;
      m_pendingWindow.reset();
      CSingleExit release(m_critical);
      AbortProfileLoad();
      return;
    }
    loginOnly = m_pendingWindow->loginOnly;
    m_pendingWindow.reset();
  }

  auto& windows = CServiceBroker::GetGUI()->GetWindowManager();
  windows.EndProfileSwitch();
  if (!loginOnly)
    AE::SOUND::EnterProfile();
  if (loginOnly || !skinAvailable)
  {
    // Leave a way back to the profile picker if settings are locked or
    // their window cannot open. Never unlock a temporary login profile.
    windows.ChangeActiveWindow(WINDOW_LOGIN_SCREEN);
    if (!loginOnly)
    {
      windows.ActivateWindow(WINDOW_SETTINGS_INTERFACE);
      const auto* settings = windows.GetWindow(WINDOW_SETTINGS_INTERFACE);
      if (windows.GetActiveWindow() != WINDOW_SETTINGS_INTERFACE ||
          !settings || !settings->IsWindowOpen() || !settings->GetFocusedControl())
        windows.ChangeActiveWindow(WINDOW_LOGIN_SCREEN);
    }
  }
  else
  {
    const auto skin = CServiceBroker::GetGUI()->GetSkinInfo();
    windows.ChangeActiveWindow(skin ? skin->GetFirstWindow() : WINDOW_HOME);
  }

  // A non-default start window can refuse activation, for example if
  // the user cancels its PIN prompt. Keep a usable background when
  // UI_READY removes the splash. Never open Home for temporary login.
  if (windows.GetActiveWindow() == WINDOW_SPLASH || windows.GetActiveWindow() == WINDOW_INVALID)
    windows.ActivateWindow(!loginOnly && skinAvailable ? WINDOW_HOME : WINDOW_LOGIN_SCREEN, {},
                           true, true);

  // The appearance has been resolved. UI_READY must not load it again.
  CGUIMessage msg(GUI_MSG_NOTIFY_ALL, WINDOW_SETTINGS_PROFILES, 0, GUI_MSG_UI_READY);
  CServiceBroker::GetGUI()->GetWindowManager().SendThreadMessage(msg);
}

void CProfileManager::LogOff()
{
  const ProfileChange change(m_profileChange);
  if (!change)
    return;

  CNetworkBase &networkManager = CServiceBroker::GetNetwork();

  // Without its preamp the sound could be much louder until it stops.
  g_application.StopPlaying();
  AE::SOUND::LeaveProfile();

  if (CMusicLibraryQueue::GetInstance().IsScanningLibrary())
    CMusicLibraryQueue::GetInstance().StopLibraryScanning();

  CVideoLibraryQueue::GetInstance().CancelAllJobs();

  // Stop PVR services
  CServiceBroker::GetPVRManager().Stop();

  // Only stop the services when the profile switch that follows will start them again.
  if (m_currentProfile != MASTER_PROFILE_ID)
    networkManager.NetworkMessage(CNetworkBase::SERVICES_DOWN, 1);

  LoadLoginProfile();

  g_passwordManager.bMasterUser = false;

  auto& components = CServiceBroker::GetAppComponents();
  const auto appPower = components.GetComponent<CApplicationPowerHandling>();
  appPower->WakeUpScreenSaverAndDPMS();
  CServiceBroker::GetGUI()->GetWindowManager().ActivateWindow(WINDOW_LOGIN_SCREEN, {}, false);

  if (!CServiceBroker::GetNetwork().GetServices().StartEventServer()) // event server could be needed in some situations
    CGUIDialogKaiToast::QueueNotification(
        CGUIDialogKaiToast::Warning,
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(33102),
        CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(33100));
}

bool CProfileManager::DeleteProfile(unsigned int index)
{
  const ProfileChange change(m_profileChange);
  if (!change)
    return false;

  std::unique_lock lock(m_critical);
  const CProfile* profile = GetProfile(index);
  if (m_pendingWindow)
    return false;
  if (!profile || index == MASTER_PROFILE_ID || m_currentProfile >= m_profiles.size())
  {
    CLog::LogF(LOGERROR, "Profile not deleted. Invalid profile id {}", index);
    return false;
  }

  // Grab the directory before we erase the profile from the vector.
  const auto original = m_currentProfile;
  const auto source = m_profiles[original];
  const auto target = *profile;
  const auto& strDirectory = target.getDirectory();

  CFileItemPtr item =
      std::make_shared<CFileItem>(URIUtils::AddFileToFolder(GetUserDataFolder(), strDirectory));
  item->SetPath(URIUtils::AddFileToFolder(GetUserDataFolder(), strDirectory + "/"));
  item->SetFolder(true);
  item->Select(true);

  // Ask whether to delete the profile's files before changing any profile state.
  // Doing it after a profile switch can prevent the confirmation dialog
  // from ever being shown (the old profile's windows are already gone).
  CGUIComponent* gui = CServiceBroker::GetGUI();
  bool deleteFiles;
  {
    CSingleExit release(m_critical);
    deleteFiles = gui && gui->ConfirmDelete(item->GetPath());
  }
  if (original != m_currentProfile || !SameAccount(GetProfile(original), source) ||
      !SameAccount(GetProfile(index), target))
    return false;

  // The closing window and its workers still belong to the old account.
  // Keep that account and its folder intact until the master is usable.
  const auto retiringSkin =
      index == m_currentProfile && deleteFiles && gui ? gui->GetSkinInfo() : nullptr;
  if (index == m_currentProfile)
  {
    const bool loginOnly = m_profiles[MASTER_PROFILE_ID].getLockMode() != LockMode::EVERYONE;
    const bool loaded = loginOnly ? LoadLoginProfile() : LoadProfileInternal(MASTER_PROFILE_ID);
    if (!loaded || !IsMasterProfile() || !SameAccount(GetProfile(index), target))
      return false;
    if (loginOnly)
      g_passwordManager.bMasterUser = false;
    if (!loginOnly && !m_settings->Save())
      return false;
  }

  const auto automatic = m_autoLoginProfile;
  const auto last = m_lastUsedProfile;
  const auto current = m_currentProfile;

  // Keep auto-login and last-used indices consistent with the vector after
  // the erase, regardless of which profile is being removed.
  if (static_cast<int>(index) == m_autoLoginProfile)
    m_autoLoginProfile = MASTER_PROFILE_ID;
  else if (static_cast<int>(index) < m_autoLoginProfile)
    --m_autoLoginProfile;

  if (index == m_lastUsedProfile)
    m_lastUsedProfile = MASTER_PROFILE_ID;
  else if (index < m_lastUsedProfile)
    --m_lastUsedProfile;

  m_profiles.erase(m_profiles.begin() + index);
  if (index < m_currentProfile)
  {
    // A profile before the current one was removed; the current index
    // shifted down, so keep it pointing at the same profile.
    SetCurrentProfileId(m_currentProfile - 1, false);
  }

  // A failed list write must not remove the user's directory.
  if (!Save())
  {
    m_profiles.insert(m_profiles.begin() + index, target);
    m_autoLoginProfile = automatic;
    m_lastUsedProfile = last;
    if (current != m_currentProfile)
      SetCurrentProfileId(current, false);
    return false;
  }
  if (deleteFiles)
  {
    CSingleExit release(m_critical);
    if (retiringSkin)
      retiringSkin->DetachProfile();
    CFileUtils::DeleteItem(item);
  }
  return true;
}

void CProfileManager::CreateProfileFolders()
{
  CDirectory::Create(GetDatabaseFolder());
  CDirectory::Create(GetCDDBFolder());
  CDirectory::Create(GetLibraryFolder());

  // create Thumbnails/*
  CDirectory::Create(GetThumbnailsFolder());
  CDirectory::Create(GetVideoThumbFolder());
  CDirectory::Create(GetBookmarksThumbFolder());
  for (size_t hex = 0; hex < 16; hex++)
    CDirectory::Create(
        URIUtils::AddFileToFolder(GetThumbnailsFolder(), StringUtils::Format("{:x}", hex)));

  CDirectory::Create("special://profile/addon_data");
  CDirectory::Create("special://profile/keymaps");
}

const CProfile& CProfileManager::GetMasterProfile() const
{
  std::unique_lock lock(m_critical);
  if (!m_profiles.empty())
    return m_profiles[MASTER_PROFILE_ID];

  CLog::Log(LOGERROR, "{}: master profile doesn't exist", __FUNCTION__);
  return EmptyProfile;
}

int CProfileManager::GetReadyProfileId() const
{
  std::unique_lock lock(m_critical);
  if (m_profileChange.test(std::memory_order_acquire) || m_pendingWindow || !m_profileDataReady ||
      m_profileLoadedForLogin || m_currentProfile >= m_profiles.size())
    return -1;
  return m_profiles[m_currentProfile].getId();
}

const CProfile& CProfileManager::GetCurrentProfile() const
{
  std::unique_lock lock(m_critical);
  if (m_currentProfile < m_profiles.size())
    return m_profiles[m_currentProfile];

  CLog::Log(LOGERROR, "CProfileManager: current profile index ({0}) is outside of the valid range ({1})", m_currentProfile, m_profiles.size());
  return EmptyProfile;
}

const CProfile* CProfileManager::GetProfile(unsigned int index) const
{
  std::unique_lock lock(m_critical);
  if (index < m_profiles.size())
    return &m_profiles[index];

  return NULL;
}

CProfile* CProfileManager::GetProfile(unsigned int index)
{
  std::unique_lock lock(m_critical);
  if (index < m_profiles.size())
    return &m_profiles[index];

  return NULL;
}

int CProfileManager::GetProfileIndex(const std::string &name) const
{
  std::unique_lock lock(m_critical);
  for (int i = 0; i < static_cast<int>(m_profiles.size()); i++)
  {
    if (StringUtils::EqualsNoCase(m_profiles[i].getName(), name))
      return i;
  }

  return INVALID_PROFILE_ID;
}

void CProfileManager::AddProfile(const CProfile &profile)
{
  {
    std::unique_lock lock(m_critical);
    // data integrity check - covers off migration from old profiles.xml,
    // incrementing of the m_nextIdProfile,and bad data coming in
    m_nextProfileId = std::max(m_nextProfileId, profile.getId() + 1);

    m_profiles.push_back(profile);
  }
  Save();
}

void CProfileManager::UpdateCurrentProfileDate()
{
  std::unique_lock lock(m_critical);
  if (m_currentProfile < m_profiles.size())
  {
    m_profiles[m_currentProfile].setDate();
    CSingleExit exit(m_critical);
    Save();
  }
}

void CProfileManager::LoadMasterProfileForLogin()
{
  const ProfileChange change(m_profileChange);
  if (change)
    LoadLoginProfile();
}

bool CProfileManager::LoadLoginProfile()
{
  std::unique_lock lock(m_critical);
  if (!IsMasterProfile())
    m_lastUsedProfile = m_currentProfile;
  else if (m_profileDataReady &&
           !g_application.GetComponent<CApplicationSkinHandling>()->ProfileLoadFailed())
  {
    AE::SOUND::LeaveProfile();
    if (m_pendingWindow)
      m_pendingWindow->loginOnly = true;
    else
      m_lastUsedProfile = MASTER_PROFILE_ID;
    return true;
  }

  m_profileLoadedForLogin = true;
  const bool loaded = LoadProfileInternal(MASTER_PROFILE_ID);
  m_profileLoadedForLogin = false;
  m_previousProfileLoadedForLogin = loaded;
  return loaded;
}

bool CProfileManager::GetProfileName(const unsigned int profileId, std::string& name) const
{
  std::unique_lock lock(m_critical);
  const CProfile *profile = GetProfile(profileId);
  if (!profile)
    return false;

  name = profile->getName();
  return true;
}

std::string CProfileManager::GetUserDataFolder() const
{
  return GetMasterProfile().getDirectory();
}

std::string CProfileManager::GetProfileUserDataFolder() const
{
  if (m_currentProfile == MASTER_PROFILE_ID)
    return GetUserDataFolder();

  return URIUtils::AddFileToFolder(GetUserDataFolder(), GetCurrentProfile().getDirectory());
}

std::string CProfileManager::GetDatabaseFolder() const
{
  if (GetCurrentProfile().hasDatabases())
    return URIUtils::AddFileToFolder(GetProfileUserDataFolder(), "Database");

  return URIUtils::AddFileToFolder(GetUserDataFolder(), "Database");
}

std::string CProfileManager::GetCDDBFolder() const
{
  return URIUtils::AddFileToFolder(GetDatabaseFolder(), "CDDB");
}

std::string CProfileManager::GetThumbnailsFolder() const
{
  if (GetCurrentProfile().hasDatabases())
    return URIUtils::AddFileToFolder(GetProfileUserDataFolder(), "Thumbnails");

  return URIUtils::AddFileToFolder(GetUserDataFolder(), "Thumbnails");
}

std::string CProfileManager::GetVideoThumbFolder() const
{
  return URIUtils::AddFileToFolder(GetThumbnailsFolder(), "Video");
}

std::string CProfileManager::GetBookmarksThumbFolder() const
{
  return URIUtils::AddFileToFolder(GetVideoThumbFolder(), "Bookmarks");
}

std::string CProfileManager::GetLibraryFolder() const
{
  if (GetCurrentProfile().hasDatabases())
    return URIUtils::AddFileToFolder(GetProfileUserDataFolder(), "library");

  return URIUtils::AddFileToFolder(GetUserDataFolder(), "library");
}

std::string CProfileManager::GetSettingsFile() const
{
  if (m_currentProfile == MASTER_PROFILE_ID)
    return "special://masterprofile/guisettings.xml";

  return "special://profile/guisettings.xml";
}

std::string CProfileManager::GetUserDataItem(const std::string& strFile) const
{
  std::string path;
  path = "special://profile/" + strFile;

  // check if item exists in the profile (either for folder or
  // for a file (depending on slashAtEnd of strFile) otherwise
  // return path to masterprofile
  if ((URIUtils::HasSlashAtEnd(path) && !CDirectory::Exists(path)) || !CFile::Exists(path))
    path = "special://masterprofile/" + strFile;

  return path;
}

CEventLog& CProfileManager::GetEventLog()
{
  return m_eventLogs->GetEventLog(GetCurrentProfileId());
}

void CProfileManager::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (setting == nullptr)
    return;

  const std::string& settingId = setting->GetId();
  if (settingId == CSettings::SETTING_EVENTLOG_SHOW)
    GetEventLog().ShowFullEventLog();
}

void CProfileManager::SetCurrentProfileId(unsigned int profileId, bool save)
{
  {
    std::unique_lock lock(m_critical);
    m_pendingWindow.reset();
    m_currentProfile = profileId;
    CSpecialProtocol::SetProfilePath(GetProfileUserDataFolder());
  }
  if (save)
    Save();
}
