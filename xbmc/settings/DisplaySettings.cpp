/*
 *  Copyright (C) 2013-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DisplaySettings.h"

#include "FileItem.h"
#include "ResolutionListReplace.h"
#include "ServiceBroker.h"
#include "cores/VideoPlayer/VideoRenderers/ColorManager.h"
#include "dialogs/GUIDialogFileBrowser.h"
#include "dialogs/GUIDialogHadesPicture.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogSelect.h"
#include "filesystem/File.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIUtils.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/StereoscopicsManager.h"
#include "guilib/WindowIDs.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "rendering/RenderSystem.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/AdvancedSettings.h"
#include "settings/HadesPatterns3D.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingDefinitions.h"
#include "storage/MediaManager.h"
#include "utils/RetiredKept.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/XMLUtils.h"
#include "utils/log.h"
#include "windowing/GraphicContext.h"
#include "windowing/Mode48Trial.h"
#include "windowing/WinSystem.h"
#ifdef HAVE_DVBRIDGE
#include "windowing/gbm/measure/Session.h"
#endif

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <float.h>
#include <iterator>
#include <mutex>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef TARGET_WINDOWS
#include "rendering/dx/DeviceResources.h"
#endif

using namespace KODI::MESSAGING;

using KODI::MESSAGING::HELPERS::DialogResponse;

namespace
{
// 0.1 second increments
constexpr int MAX_REFRESH_CHANGE_DELAY = 200;

const RESOLUTION_INFO EmptyResolution;
RESOLUTION_INFO EmptyModifiableResolution;

float square_error(float x, float y)
{
  float yonx = (x > 0) ? y / x : 0;
  float xony = (y > 0) ? x / y : 0;
  return std::max(yonx, xony);
}

std::string ModeFlagsToString(unsigned int flags, bool identifier)
{
  std::string res;
  if(flags & D3DPRESENTFLAG_INTERLACED)
    res += "i";
  else
    res += "p";

  if(!identifier)
    res += " ";

  if(flags & D3DPRESENTFLAG_MODE3DSBS)
    res += "sbs";
  else if(flags & D3DPRESENTFLAG_MODE3DTB)
    res += "tab";
  else if(identifier)
    res += "std";
  return res;
}

// True when this mode is uncalibrated. Only works for live modes; dead or stale modes are
// considered non-default always.
bool IsDefaultCalibration(const RESOLUTION_INFO& info)
{
  return info.Overscan.left == 0 && info.Overscan.top == 0 && info.Overscan.right == info.iWidth &&
         info.Overscan.bottom == info.iHeight && info.iSubtitles == info.iHeight &&
         info.fPixelRatio == 1.0f;
}
} // unnamed namespace

CDisplaySettings::CDisplaySettings()
{
  m_resolutions.resize(RES_CUSTOM);
}

CDisplaySettings::~CDisplaySettings() = default;

CDisplaySettings& CDisplaySettings::GetInstance()
{
  static CDisplaySettings sDisplaySettings;
  return sDisplaySettings;
}

bool CDisplaySettings::Load(const TiXmlNode *settings)
{
  std::unique_lock lock(m_critical);
  m_calibrations.clear();

  if (!settings)
    return false;

  const TiXmlElement *pElement = settings->FirstChildElement("resolutions");
  if (!pElement)
  {
    CLog::Log(LOGERROR, "CDisplaySettings: settings file doesn't contain <resolutions>");
    return false;
  }

  const TiXmlElement *pResolution = pElement->FirstChildElement("resolution");
  while (pResolution)
  {
    // get the data for this calibration
    RESOLUTION_INFO cal;

    XMLUtils::GetString(pResolution, "description", cal.strMode);
    XMLUtils::GetInt(pResolution, "subtitles", cal.iSubtitles);
    XMLUtils::GetFloat(pResolution, "pixelratio", cal.fPixelRatio);
#ifdef HAVE_X11
    XMLUtils::GetFloat(pResolution, "refreshrate", cal.fRefreshRate);
    XMLUtils::GetString(pResolution, "output", cal.strOutput);
    XMLUtils::GetString(pResolution, "xrandrid", cal.strId);
#endif

    const TiXmlElement *pOverscan = pResolution->FirstChildElement("overscan");
    if (pOverscan)
    {
      XMLUtils::GetInt(pOverscan, "left", cal.Overscan.left);
      XMLUtils::GetInt(pOverscan, "top", cal.Overscan.top);
      XMLUtils::GetInt(pOverscan, "right", cal.Overscan.right);
      XMLUtils::GetInt(pOverscan, "bottom", cal.Overscan.bottom);
    }

    // the GUI size the calibration was made at, 0 if it was saved before that was recorded
    cal.iWidth = cal.iHeight = 0;
    XMLUtils::GetInt(pResolution, "guiwidth", cal.iWidth);
    XMLUtils::GetInt(pResolution, "guiheight", cal.iHeight);

    // store calibration, avoid adding duplicates
    bool found = false;
    for (ResolutionInfos::const_iterator  it = m_calibrations.begin(); it != m_calibrations.end(); ++it)
    {
      if (StringUtils::EqualsNoCase(it->strMode, cal.strMode))
      {
        found = true;
        break;
      }
    }
    if (!found)
      m_calibrations.push_back(cal);

    // iterate around
    pResolution = pResolution->NextSiblingElement("resolution");
  }

  ApplyCalibrations();
  return true;
}

bool CDisplaySettings::Save(TiXmlNode *settings) const
{
  if (!settings)
    return false;

  std::unique_lock lock(m_critical);
  TiXmlElement xmlRootElement("resolutions");
  TiXmlNode *pRoot = settings->InsertEndChild(xmlRootElement);
  if (!pRoot)
    return false;

  // save calibrations
  for (const auto& resInfo : m_calibrations)
  {
    // Write the resolution tag
    TiXmlElement resElement("resolution");
    TiXmlNode *pNode = pRoot->InsertEndChild(resElement);
    if (!pNode)
      return false;

    // Now write each of the pieces of information we need...
    XMLUtils::SetString(pNode, "description", resInfo.strMode);
    XMLUtils::SetInt(pNode, "subtitles", resInfo.iSubtitles);
    XMLUtils::SetFloat(pNode, "pixelratio", resInfo.fPixelRatio);
    if (resInfo.iWidth > 0 && resInfo.iHeight > 0)
    {
      XMLUtils::SetInt(pNode, "guiwidth", resInfo.iWidth);
      XMLUtils::SetInt(pNode, "guiheight", resInfo.iHeight);
    }
#ifdef HAVE_X11
    XMLUtils::SetFloat(pNode, "refreshrate", resInfo.fRefreshRate);
    XMLUtils::SetString(pNode, "output", resInfo.strOutput);
    XMLUtils::SetString(pNode, "xrandrid", resInfo.strId);
#endif

    // create the overscan child
    TiXmlElement overscanElement("overscan");
    TiXmlNode *pOverscanNode = pNode->InsertEndChild(overscanElement);
    if (!pOverscanNode)
      return false;

    XMLUtils::SetInt(pOverscanNode, "left", resInfo.Overscan.left);
    XMLUtils::SetInt(pOverscanNode, "top", resInfo.Overscan.top);
    XMLUtils::SetInt(pOverscanNode, "right", resInfo.Overscan.right);
    XMLUtils::SetInt(pOverscanNode, "bottom", resInfo.Overscan.bottom);
  }

  return true;
}

void CDisplaySettings::Clear()
{
  std::unique_lock lock(m_critical);
  m_calibrations.clear();
  m_resolutions.clear();
  m_resolutions.resize(RES_CUSTOM);

  m_zoomAmount = 1.0f;
  m_pixelRatio = 1.0f;
  m_verticalShift = 0.0f;
  m_nonLinearStretched = false;
}

namespace
{
// Hades: the test patterns of the package hades-patterns (System > Display, or Picture calibration): one
// file for each signal, every pattern a chapter that stays until the next (gen_patterns.py). The chosen
// file plays as any video, full screen: the player's next and previous chapter (Up and Down, the skip
// buttons) and its chapter list move between patterns, Stop leaves.
void ShowHadesPatterns()
{
  struct PatternFile
  {
    const char* file;
    uint32_t label;
    uint32_t description;
  };
  static constexpr PatternFile FILES[] = {
      {"hades-patterns-sdr.mkv", 63803, 63804},
      {"hades-patterns-hdr10.mkv", 63805, 63806},
      {"hades-patterns-dv81.mkv", 63807, 63808},
      // (the black of Dolby Vision, mastered for 4000 cd/m2 so that a TV maps it and the black
      // adjustment acts: videoscreen.hadesdvblackstep, issue #37)
      {"hades-patterns-dv81-black.mkv", 63844, 63845},
  };
  static constexpr const char* FOLDER = "/usr/share/hades/patterns/";
  const auto str = [](uint32_t id) { return CGUIUtils::GetHadesString(id, 55800 + (id - 63800)); };
  const auto text = [](uint32_t id)
  { return CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(id); };

  auto* dialog = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogSelect>(
      WINDOW_DIALOG_SELECT);
  if (!dialog)
    return;
  dialog->Reset();
  dialog->SetHeading(CVariant{str(63800)});
  dialog->SetUseDetails(true);
  for (const PatternFile& f : FILES)
  {
    CFileItem item(str(f.label));
    item.SetLabel2(str(f.description));
    dialog->Add(item);
  }
  for (const KODI::PATTERNS3D::File& f : KODI::PATTERNS3D::FILES)
  {
    CFileItem item(text(f.label));
    item.SetLabel2(text(f.description));
    dialog->Add(item);
  }
  dialog->Open();
  int chosen = dialog->GetSelectedItem();
  if (!dialog->IsConfirmed() || chosen < 0)
    return;
  const char* file;
  std::string label;
  int64_t start = 0;
  if (chosen < static_cast<int>(std::size(FILES)))
  {
    file = FILES[chosen].file;
    label = str(FILES[chosen].label);
  }
  else
  {
    // 3D: which card, and what must be seen in it
    chosen -= static_cast<int>(std::size(FILES));
    if (chosen >= static_cast<int>(KODI::PATTERNS3D::FILES.size()))
      return;
    file = KODI::PATTERNS3D::FILES[chosen].file;
    label = text(KODI::PATTERNS3D::FILES[chosen].label);
    dialog->Reset();
    dialog->SetHeading(CVariant{label});
    dialog->SetUseDetails(true);
    for (const KODI::PATTERNS3D::Card& card : KODI::PATTERNS3D::CARDS)
    {
      CFileItem item(text(card.name));
      item.SetLabel2(text(card.what));
      dialog->Add(item);
    }
    dialog->Open();
    const int card = dialog->GetSelectedItem();
    if (!dialog->IsConfirmed() || card < 0)
      return;
    start = card * KODI::PATTERNS3D::HOLD_MS;
  }

  const std::string path = std::string(FOLDER) + file;
  if (!XFILE::CFile::Exists(path))
  {
    CLog::Log(LOGERROR, "Hades: test patterns: {} is not there", path);
    CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Error, str(63800), str(63809));
    return;
  }
  CLog::Log(LOGINFO, "Hades: test patterns: {}", path);
  CFileItem item(path, false);
  item.SetLabel(label);
  if (start > 0)
    item.SetStartOffset(start);
  CServiceBroker::GetAppMessenger()->PostMsg(TMSG_MEDIA_PLAY, 0, 0,
                                             static_cast<void*>(new CFileItem(item)));
}

/* Hades: "Reset the settings of LibreELEC Hades" (System > Display). An explicit list, never a prefix:
   these options of Hades go back to their defaults. Every setting of Hades in settings.xml is in it or
   in HADES_RESET_KEPT, with the reason; the tests of the build check that against settings.xml. */
constexpr std::string_view HADES_RESET[] = {
    // Player > Videos
    "videoplayer.hadesmkveditions",
    "videoplayer.hadesfilmmemory",
    "videoplayer.hadesadjustresolution",
    "videoplayer.hadesmeasuredlatency",
    "videoplayer.hadesactiveareazoom",
    "videoscreen.hadesplaybackmode",
    "videoscreen.hadesstartbadges",
    "videoscreen.hadeskodiplayerinfo",
    "videoscreen.hadesplayerinfofirst",
    "videoscreen.hadesminiline",
    "videoplayer.hadesscopes",
    "videoplayer.hadesscopescorner",
    "videoplayer.hadesscopesscale",
    "videoplayer.hadesscopeslast",
    "videoplayer.hadesupscalerhd",
    "videoplayer.hadesupscalersd",
    "videoplayer.hadesupscaleranime",
    "videoplayer.hadesupscalerfast",
    "videoplayer.hadesupscaleranimefolder",
    "videoscreen.hadesdeband",
    "videoscreen.hadeschromaedges",
    "videoscreen.hadessharpness",
    "videoplayer.hadesfilmfields",
    "videoplayer.hadesgpuclock",
    "videoplayer.hades3ddepth",
    "videoplayer.hades3dbrighter",
    "videoplayer.hades3dmvc",
    "videoplayer.hades3dmvcbase",
    // Player > Discs
    "bluray.hadesbdlive",
    "bluray.hadessimulate3d",
    "disc.secondaryvideo",
    "disc.secondaryaudiodecode",
    // Player > Subtitles
    "subtitles.hadesbars",
    "subtitles.hadesbarsmargin",
    "subtitles.hadeskeepposition",
    "subtitles.hadeskeptposition", // (where the user moved subtitles: back to where Kodi puts them)
    "subtitles.bitmapzoom",
    "subtitles.bitmapposition",
    "subtitles.hadesbitmapwhen",
    "subtitles.hadesbitmapedge",
    "subtitles.hadesbitmapbrightness",
    "subtitles.hadesbitmapsaturation",
    "subtitles.hadesbitmaprange",
    "subtitles.hadesstereodepth",
    // System > Display
    "videoscreen.hadeshdmivrr",
    "videoscreen.hadesvrrvideomode",
    "videoscreen.hadesamdhdr10plusvrr",
    "videoscreen.hadeshdr10plusdp",
    "videoscreen.hadescontenttype",
    "videoscreen.hadeswholemultiple",
    "videoscreen.hadesdisplaywait", // (that of the display that is connected)
    "videoscreen.hadestry48hz",
    "videoscreen.hades3doutput",
    "videoscreen.hades3dlines", // (asked again)
    "videoscreen.hades3dcolour",
    "videoscreen.hadestwopictures",
    // System > Dolby Vision
    "videoscreen.hadesdvnative",
    "videoscreen.hadesdvmenus",
    "videoscreen.hadesdvmenuskept",
    "videoscreen.hadesdvsdrvideo",
    "videoscreen.hadesdvsdrexpand",
    "videoscreen.hadesdvlowlatency",
    "videoscreen.hadesdvllalways",
    "videoscreen.hadesdvllblackedid",
    "videoscreen.hadesdvllcurve",
    "videoscreen.hadesdvllmanual",
    "videoscreen.hadesdvllpeak",
    "videoscreen.hadesdvllgamut",
    "videoscreen.hadesdvllblack",
    "videoscreen.hadesdvhdmi14b",
    "videoscreen.hadesdv1080",
    "videoscreen.hadesdvprofile20",
    "videoscreen.hadesdvtrydisplay",
    "videoscreen.hadesdvconverter",
    "videoscreen.hadesdvdce",
    "videoscreen.hadesdvnotrims",
    "videoscreen.hadesdvtrimpasshdr",
    "videoscreen.hadesdvtrimpass",
    "videoscreen.hadesdvexpand",
    "videoscreen.hadesdvcm40",
    "videoscreen.hadesdvcm40manual",
    "videoscreen.hadesdvcm40peak",
    "videoscreen.hadesdvfromhdr10plusmode",
    "videoscreen.hadesdvfromhdr10",
    "videoscreen.hadeshlgasdv",
    "videoscreen.hadesdualhdr",
    "videoscreen.hadesdvashdr10",
    "videoscreen.hadesdvashdr10fel",
    "videoscreen.hadesdvashdr10plus",
    "videoscreen.hadesdvhdr10map",
    "videoscreen.hadesdvhdr10peak",
    "videoscreen.hadesdvhdr10gamut",
    "videoscreen.hadesdvhdr10curve",
    "videoscreen.hadesdvhdr10black",
    "videoscreen.hadeshdr10adapt",
    "videoscreen.hadeshdr10scenes",
    "videoscreen.hadeshdr10brightness",
    "videoscreen.hadeshdr10highlights",
    "videoscreen.hadeshdr10specks",
    "videoscreen.hadeshdr10lookahead",
    "videoscreen.hadeshdr10limiton",
    "videoscreen.hadeshdr10limit",
    "videoscreen.hadesdvpathmode",
    "videoscreen.hadesdvaheadmode",
    "videoscreen.hadesdvstepmode",
    "videoscreen.hadesdvcomposer",
    "videoscreen.hadesdvtransport",
    "videoscreen.hadesdvl5form",
    "videoscreen.hadesdvlevelorder",
    "videoscreen.hadesdvl254zero",
    "videoscreen.hadesdvl3neutral",
    "videoscreen.hadesdvblackstep",
    "videoscreen.hadesdvblacklift",
    "videoscreen.hadesdvbrighter",
    "videoscreen.hadesdvbrighterstart",
    "videoscreen.hadesdvbrighteramount",
    // (the picture profiles are turned off; the profiles themselves are kept, below)
    "videoscreen.hadesprofiles",
    "videoscreen.hadesdvavibt2020",
    "videoscreen.hadesdvkeeprepeats",
    "videoscreen.hadesdvgamutfine",
    "videoplayer.hadesbrightnessgraph",
    // System > HDR
    "videoscreen.hadeshdrassdr",
    "videoscreen.hadeshdr10menus",
    "videoscreen.hadessdrashdr10",
    "videoscreen.hadesdvsdrtarget",
    "videoscreen.hadesdvsdrwhite",
    "videoscreen.hadesdvsdrgamma",
    "videoscreen.hadesdvsdrcurve",
    "videoscreen.hadessdrhdrgamut",
    "videoscreen.hadessdrgamut",
    "videoscreen.hadessdrmenus",
    "videoscreen.hadessdrbt2020",
    "videoscreen.hadesguiwhite",
    "videoscreen.hadesguicurve",
    "videoscreen.hadeshdr10tunnel",
    "videoscreen.hadeshdr10tunnelall",
    "videoscreen.hadeshdrrgb12",
    "videoscreen.hadeshdr420",
    "videoscreen.hadescolorformat",
    "videoscreen.hadeshdrrange",
    "videoscreen.hadesmaxbpc",
    "videoscreen.hadespassivedeep",
    "videoscreen.hadesfloatoutput",
    "videoscreen.hadeshdrdepth",
    "videoscreen.hadeshdrmorebits",
    "videoscreen.hadeshdrdeepcolour",
    "videoscreen.hadesaviunderscan",
    "videoscreen.hadeshdrgmp",
    // System > Projector: the lens memories and picture modes (not the connection: below)
    "videoscreen.hadesprojectorlens",
    "videoscreen.hadesprojectorlensnarrow",
    "videoscreen.hadesprojectoranamorphicnarrow",
    "videoscreen.hadesprojectorlenswidefrom",
    "videoscreen.hadesprojectorlenswide",
    "videoscreen.hadesprojectoranamorphicwide",
    "videoscreen.hadesprojectorlenswidest",
    "videoscreen.hadesprojectoranamorphicwidest",
    "videoscreen.hadesprojectorlenswidestfrom",
    "videoscreen.hadesprojectorlenshold",
    "videoscreen.hadesprojectorlensstop",
    "videoscreen.hadesprojectormodemenus",
    "videoscreen.hadesprojectormodesdr",
    "videoscreen.hadesprojectormodesdr2020",
    "videoscreen.hadesprojectormodesdrp3",
    "videoscreen.hadesprojectormodehdr10",
    "videoscreen.hadesprojectormodehlg",
    "videoscreen.hadesprojectormodedv",
    "videoscreen.hadesprojectormode3d",
    "videoscreen.hadesprojectorstereo",
    "videoscreen.hadesprojectorosd",
    // ... what else goes with each kind of film, and the projector with the PC
    "videoscreen.hadesprojectorkinds",
    "videoscreen.hadesprojectorpoweron",
    "videoscreen.hadesprojectorpoweroff",
    "videoscreen.hadesprojectorhours",
    "videoscreen.hadesprojectorhourslimit",
    // System > Picture calibration: the LUT is turned off, its files are kept (below)
    "videoscreen.hadeslut3d",
    "videoscreen.hadeslut3drange",
    "videoscreen.hadeslut3dsdrgamut",
    // System > Audio
    "audiooutput.hadeslightforsound",
    "audiooutput.hadespcmlimit",
    "audiooutput.hadespcmdivide",
    "audiooutput.hadesdrc",
    "audiooutput.hadescentrelevel",
    "audiooutput.hadesdownmixlevels",
    "audiooutput.hadessurroundtodolby",
    "audiooutput.hadespconaudio",
    "audiooutput.hadeslivepassthrough",
    "audiooutput.hadesgpuhold",
    "audiooutput.hadesdialnorm",
    "audiooutput.hadesbeyondeld",
    "audiooutput.hadeslipsync",
    // added by other changes of 1.3: skipped where this build does not have them
    "audiooutput.hadesplacestart",
    "audiooutput.hadeswakereceiver",
    "subtitles.hadesspeechsync",
    // System > Internet access (2.0)
    "network.hadesaddonlookup",
    "network.hadesminimaluseragent",
    // System > Power saving, and Services > Control (3.0)
    "powermanagement.hadesasksystem",
    "services.hadesweb",
    // Media > Pictures
    "pictures.hadesmotionphotos",
    // System > Picture calibration: the picture by hand (that of the display that is connected; the files are kept, below)
    "videoscreen.hadesfinesdr",
    "videoscreen.hadesfinehdr",
    "videoscreen.hadesdisplaycolours",
    "videoscreen.hadesmapmidtones",
    "videoscreen.hadesmapshadows",
    "videoscreen.hadesmapshoulder",
    "videoscreen.hadesmapstart",
    "videoscreen.hadesmapcolour",
    "videoscreen.hadescurve",
    "videoscreen.hadesscenerise",
    "videoscreen.hadesscenefall",
    "videoscreen.hadesfilmpeak",
    "videoscreen.hadessaturation",
    "videoscreen.hadeshue",
    "videoscreen.hadessatred",
    "videoscreen.hadessatyellow",
    "videoscreen.hadessatgreen",
    "videoscreen.hadessatcyan",
    "videoscreen.hadessatblue",
    "videoscreen.hadessatmagenta",
    "videoscreen.hadeshuered",
    "videoscreen.hadeshueyellow",
    "videoscreen.hadeshuegreen",
    "videoscreen.hadeshuecyan",
    "videoscreen.hadeshueblue",
    "videoscreen.hadeshuemagenta",
    "videoscreen.hadesraisedblack",
    "videoscreen.hadesburntsubs",
    // ... and the shape of the screen
    "videoscreen.hadesscreenshape",
    "videoscreen.hadesscreenat",
    "videoscreen.hadesedgetop",
    "videoscreen.hadesedgebottom",
    "videoscreen.hadesedgeleft",
    "videoscreen.hadesedgeright",
    "videoscreen.hadesscreendv",
};

// The settings of Hades that the reset keeps, and why.
constexpr std::string_view HADES_RESET_KEPT[] = {
    // the connection to a projector: its type, address and password, and the address confirmed
    "videoscreen.hadesprojector",
    "videoscreen.hadesprojectoraddress",
    "videoscreen.hadesprojectorpassword",
    "videoscreen.hadesprojectorconfirmed",
    // the displays that the questions about HDR on Intel graphics were answered for
    "videoscreen.hadeshdrgmpasked",
    // files of the user: the 3D LUTs
    "videoscreen.hadeslut3dsdr",
    "videoscreen.hadeslut3dhdr",
    // ... the tables of greys of the displays, and the curves that the user drew (none in use after the reset, above)
    "videoscreen.hadesgreysdr",
    "videoscreen.hadesgreyhdr",
    "videoscreen.hadescurves",
    // ... and the picture profiles (off after the reset, above)
    "videoscreen.hadesprofilestext",
    // a preference of language, as Kodi's own language settings that the reset does not touch
    "locale.languagevariety",
    // states that Hades keeps, not options: earlier forms of settings taken over by others, the
    // measured latency of the display, the audio devices it chose
    "videoscreen.hadesvrrvideo",
    "videoscreen.hadesdvahead",
    "videoscreen.hadesdvstepdown",
    "videoscreen.hadesdvstep",
    "videoscreen.hadesdvpath",
    "videoscreen.hadeslatency",
    "videoscreen.hadesdvfromhdr10plus",
    "subtitles.hadesinbars",
    "subtitles.hadesinpicture",
    "audiooutput.hadesautodevice",
    "audiooutput.hadesautopassthroughdevice",
    "audiooutput.hadesdevicedisplay",
    "audiooutput.hadespassthroughdisplay",
    // the output that "multichannel PCM beyond what the display declares" is kept for (the option itself
    // is reset above)
    "audiooutput.hadesbeyondeldoutput",
    // actions, which have no value
    "audiooutput.hadesequalizer",
    "videoscreen.hadesprojectortest",
    "videoscreen.hadesprojectorcontrols",
    "videoscreen.hadesmeter",
    "videoscreen.hadesreset",
    // (the test patterns: an action too, it has no value)
    "videoscreen.hadespatterns",
    // (the window of the shape of the screen: an action, its values are reset above)
    "videoscreen.hadesscreenadjust",
    // (the test of a display converter: an action too; what it found is kept with the profile, as
    // a state, by the converter and the display)
    "videoscreen.hadesdvconvertertest",
    // (deleting what discs with BD-Live keep: an action too)
    "bluray.hadesbdliveclear",
    // (the editor of the picture profiles: an action)
    "videoscreen.hadesprofilesedit",
    // (one peak brightness copied to another setting: an action)
    "videoscreen.hadespeakcopy",
    // (letting in a phone, and those that were let in: actions)
    "services.hadeswebadd",
    "services.hadeswebphones",
    // (the settings of LibreELEC are in its own add-on, with its own reset)
};

// Boot options: they apply from the next start, and ask whether to restart when they change
constexpr std::string_view HADES_RESET_AT_START[] = {
    "videoscreen.hadesdvdce", "videoscreen.hadeshdrgmp", "audiooutput.hadespconaudio"};

void ResetHadesSettings()
{
  const auto settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string heading = CGUIUtils::GetHadesString(63711, 55711);
  // the boot options go last: each asks whether to restart, and a restart must find the others reset
  // and saved
  std::vector<std::shared_ptr<CSetting>> changed;
  std::vector<std::shared_ptr<CSetting>> changedAtStart;
  for (const std::string_view id : HADES_RESET)
  {
    const std::shared_ptr<CSetting> setting = settings->GetSetting(std::string(id));
    if (!setting || setting->IsDefault())
      continue;
    if (std::ranges::find(HADES_RESET_AT_START, id) != std::end(HADES_RESET_AT_START))
      changedAtStart.push_back(setting);
    else
      changed.push_back(setting);
  }
  const size_t count = changed.size() + changedAtStart.size();
  if (count == 0)
  {
    HELPERS::ShowOKDialogText(CVariant{heading}, CVariant{CGUIUtils::GetHadesString(63715, 55715)});
    return;
  }
  std::string text = StringUtils::Format(CGUIUtils::GetHadesString(63714, 55714), count);
  if (!changedAtStart.empty())
    text += " " + CGUIUtils::GetHadesString(63716, 55716);
  if (HELPERS::ShowYesNoDialogText(CVariant{heading}, CVariant{text}) != DialogResponse::CHOICE_YES)
    return;
  size_t reset = 0;
  const auto apply = [&reset](const std::shared_ptr<CSetting>& setting)
  {
    setting->Reset();
    if (setting->IsDefault())
      reset++;
    else
      CLog::Log(LOGWARNING, "Hades: the reset left {} away from its default", setting->GetId());
  };
  for (const auto& setting : changed)
    apply(setting);
  settings->Save();
  for (const auto& setting : changedAtStart)
  {
    apply(setting);
    settings->Save();
  }
  CLog::Log(LOGINFO, "Hades: {} of {} settings of LibreELEC Hades reset to their defaults", reset,
            count);
  CGUIDialogKaiToast::QueueNotification(
      CGUIDialogKaiToast::Info, heading,
      StringUtils::Format(CGUIUtils::GetHadesString(63717, 55717), reset));
}
} // namespace

void CDisplaySettings::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  const std::string &settingId = setting->GetId();
  if (settingId == CSettings::SETTING_VIDEOSCREEN_HADESPATTERNS)
  {
    ShowHadesPatterns();
    return;
  }
#ifdef HAVE_DVBRIDGE
  // Hades (3.0): the picture by hand: its window of sliders
  if (CGUIDialogHadesPicture::ShowOf(settingId))
    return;
  // ... and the guide that measures the display with a colour meter
  if (settingId == CSettings::SETTING_VIDEOSCREEN_HADESMETER)
  {
    KODI::WINDOWING::GBM::MEASURE::CSession::Get().Open();
    return;
  }
#endif
  // Hades: the test of Dolby Vision through the converter behind the output (the window system has
  // the output: CWinSystemGbm::TestDVConverter())
  if (settingId == CSettings::SETTING_VIDEOSCREEN_HADESDVCONVERTERTEST)
  {
    if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      winSystem->TestDVConverter();
    return;
  }
  if (settingId == CSettings::SETTING_VIDEOSCREEN_HADESRESET)
    ResetHadesSettings();
  else if (settingId == "videoscreen.cms3dlut")
  {
    std::string path = std::static_pointer_cast<const CSettingString>(setting)->GetValue();
    std::vector<CMediaSource> shares;
    CServiceBroker::GetMediaManager().GetLocalDrives(shares);
    if (CGUIDialogFileBrowser::ShowAndGetFile(
            shares, ".3dlut",
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36580), path))
    {
      std::static_pointer_cast<CSettingString>(std::const_pointer_cast<CSetting>(setting))->SetValue(path);
    }
  }
  else if (settingId == "videoscreen.displayprofile")
  {
    std::string path = std::static_pointer_cast<const CSettingString>(setting)->GetValue();
    std::vector<CMediaSource> shares;
    CServiceBroker::GetMediaManager().GetLocalDrives(shares);
    if (CGUIDialogFileBrowser::ShowAndGetFile(
            shares, ".icc|.icm",
            CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36581), path))
    {
      std::static_pointer_cast<CSettingString>(std::const_pointer_cast<CSetting>(setting))->SetValue(path);
    }
  }
}

namespace
{
// the prompt is raised on the thread that changes the setting
thread_local unsigned int s_confirmedChangeDepth = 0;
} // namespace

CDisplaySettings::CConfirmedChange::CConfirmedChange()
{
  ++s_confirmedChangeDepth;
}

CDisplaySettings::CConfirmedChange::~CConfirmedChange()
{
  --s_confirmedChangeDepth;
}

bool CDisplaySettings::IsChangeConfirmed()
{
  return s_confirmedChangeDepth > 0;
}

bool CDisplaySettings::OnSettingChanging(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return false;

  const std::string &settingId = setting->GetId();
  if (settingId == CSettings::SETTING_VIDEOSCREEN_RESOLUTION ||
      settingId == CSettings::SETTING_VIDEOSCREEN_SCREEN)
  {
    RESOLUTION newRes = RES_DESKTOP;
    if (settingId == CSettings::SETTING_VIDEOSCREEN_RESOLUTION)
      newRes =
          static_cast<RESOLUTION>(std::static_pointer_cast<const CSettingInt>(setting)->GetValue());
    else if (settingId == CSettings::SETTING_VIDEOSCREEN_SCREEN)
    {
      int screen = std::static_pointer_cast<const CSettingInt>(setting)->GetValue();

      // if triggered by a change of screenmode, screen may not have changed
      if (screen == GetCurrentDisplayMode())
        return true;

      // get desktop resolution for screen
      newRes = GetResolutionForScreen();
    }

    std::string screenmode = GetStringFromResolution(newRes);
    if (!CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(CSettings::SETTING_VIDEOSCREEN_SCREENMODE, screenmode))
      return false;
  }

  if (settingId == CSettings::SETTING_VIDEOSCREEN_SCREENMODE)
  {
    RESOLUTION oldRes = GetCurrentResolution();
    RESOLUTION newRes = GetResolutionFromString(std::static_pointer_cast<const CSettingString>(setting)->GetValue());

    SetCurrentResolution(newRes, false);
    CServiceBroker::GetWinSystem()->GetGfxContext().SetVideoResolution(newRes, false);

    // check if the old or the new resolution was/is windowed
    // in which case we don't show any prompt to the user
    if (oldRes != RES_WINDOW && newRes != RES_WINDOW && oldRes != newRes)
    {
      if (!m_resolutionChangeAborted)
      {
        if (!IsChangeConfirmed() &&
            HELPERS::ShowYesNoDialogText(CVariant{13110}, CVariant{13111}, CVariant{""},
                                         CVariant{""}, 15000) != DialogResponse::CHOICE_YES)
        {
          m_resolutionChangeAborted = true;
          return false;
        }
      }
      else
        m_resolutionChangeAborted = false;
    }
  }
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_MONITOR)
  {
    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
    // Hades: a window system that changes the monitor by itself (GBM) says what it did. Kodi is
    // shown on it only where it was moved there: the question to keep it follows then. A change
    // that is not kept, or that the window system refused, comes back here with the monitor of
    // before (the setting is put back), which the window system goes back to without a question.
    const bool reverting = m_resolutionChangeAborted;
    switch (winSystem->ChangeScreen(
        std::static_pointer_cast<const CSettingString>(setting)->GetValue(), reverting))
    {
      case CWinSystemBase::ScreenChange::DONE:
        m_resolutionChangeAborted = false;
        return true;
      case CWinSystemBase::ScreenChange::REFUSED:
        m_resolutionChangeAborted = true;
        return false;
      case CWinSystemBase::ScreenChange::MOVED:
        if (reverting)
        {
          m_resolutionChangeAborted = false;
          return true;
        }
        if (HELPERS::ShowYesNoDialogText(CVariant{13110}, CVariant{13111}, CVariant{""},
                                         CVariant{""}, 10000) != DialogResponse::CHOICE_YES)
        {
          m_resolutionChangeAborted = true;
          return false;
        }
        return true;
      case CWinSystemBase::ScreenChange::AS_ALWAYS:
        break;
    }

    if (winSystem->SupportsScreenMove())
    {
      const std::string screen =
          std::static_pointer_cast<const CSettingString>(setting)->GetValue();
      const unsigned int screenIdx = winSystem->GetScreenId(screen);
      winSystem->MoveToScreen(screenIdx);
    }
    winSystem->UpdateResolutions();
    RESOLUTION newRes = GetResolutionForScreen();

    SetCurrentResolution(newRes, false);
    winSystem->GetGfxContext().SetVideoResolution(newRes, true);

    if (!m_resolutionChangeAborted)
    {
      if (!IsChangeConfirmed() &&
          HELPERS::ShowYesNoDialogText(CVariant{13110}, CVariant{13111}, CVariant{""}, CVariant{""},
                                       10000) != DialogResponse::CHOICE_YES)
      {
        m_resolutionChangeAborted = true;
        return false;
      }
    }
    else
      m_resolutionChangeAborted = false;

    return true;
  }
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_10BITSURFACES)
  {
#ifdef TARGET_WINDOWS
    DX::DeviceResources::Get()->ApplyDisplaySettings();
    return true;
#endif
  }
#if defined(HAVE_X11) || defined(TARGET_WINDOWS_DESKTOP) || defined(TARGET_DARWIN_OSX)
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_BLANKDISPLAYS)
  {
    CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
#if defined(HAVE_X11)
    winSystem->UpdateResolutions();
#elif defined(TARGET_WINDOWS_DESKTOP) || defined(TARGET_DARWIN_OSX)
    CGraphicContext& gfxContext = winSystem->GetGfxContext();
    gfxContext.SetVideoResolution(gfxContext.GetVideoResolution(), true);
#endif
  }
#endif

  return true;
}

bool CDisplaySettings::OnSettingUpdate(const std::shared_ptr<CSetting>& setting,
                                       const char* oldSettingId,
                                       const TiXmlNode* oldSettingNode)
{
  if (!setting)
    return false;

  const std::string &settingId = setting->GetId();
  if (settingId == CSettings::SETTING_VIDEOSCREEN_SCREENMODE)
  {
    std::shared_ptr<CSettingString> screenmodeSetting = std::static_pointer_cast<CSettingString>(setting);
    std::string screenmode = screenmodeSetting->GetValue();
    // in Eden there was no character ("i" or "p") indicating interlaced/progressive
    // at the end so we just add a "p" and assume progressive
    // no 3d mode existed before, so just assume std modes
    if (screenmode.size() == 20)
      return screenmodeSetting->SetValue(screenmode + "pstd");
    if (screenmode.size() == 21)
      return screenmodeSetting->SetValue(screenmode + "std");
  }
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_PREFEREDSTEREOSCOPICMODE)
  {
    std::shared_ptr<CSettingInt> stereomodeSetting = std::static_pointer_cast<CSettingInt>(setting);
    const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
    const auto playbackMode = static_cast<STEREOSCOPIC_PLAYBACK_MODE>(
        settings->GetInt(CSettings::SETTING_VIDEOPLAYER_STEREOSCOPICPLAYBACKMODE));
    if (stereomodeSetting->GetValue() == static_cast<int>(RenderStereoMode::OFF))
    {
      // if preferred playback mode was OFF, update playback mode to ignore
      if (playbackMode == STEREOSCOPIC_PLAYBACK_MODE_PREFERRED)
        settings->SetInt(CSettings::SETTING_VIDEOPLAYER_STEREOSCOPICPLAYBACKMODE, STEREOSCOPIC_PLAYBACK_MODE_IGNORE);
      return stereomodeSetting->SetValue(static_cast<int>(RenderStereoMode::AUTO));
    }
    else if (stereomodeSetting->GetValue() == static_cast<int>(RenderStereoMode::MONO))
    {
      // if preferred playback mode was MONO, update playback mode
      if (playbackMode == STEREOSCOPIC_PLAYBACK_MODE_PREFERRED)
        settings->SetInt(CSettings::SETTING_VIDEOPLAYER_STEREOSCOPICPLAYBACKMODE, STEREOSCOPIC_PLAYBACK_MODE_MONO);
      return stereomodeSetting->SetValue(static_cast<int>(RenderStereoMode::AUTO));
    }
  }

  return false;
}

void CDisplaySettings::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;

  const std::string& settingId = setting->GetId();
  if (settingId == CSettings::SETTING_VIDEOSCREEN_WHITELIST)
    CResolutionUtils::PrintWhitelist();
  // Hades: the mode of the menus of the display in use (CWinSystemBase::ScreenModeChosen())
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_SCREENMODE)
  {
    if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      winSystem->ScreenModeChosen(
          std::static_pointer_cast<const CSettingString>(setting)->GetValue());
  }
  // Hades: "Try 48 Hz on this display" turned off: the answers of the displays go
  // (windowing/Mode48Trial.h)
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_HADESTRY48HZ)
  {
    if (!std::static_pointer_cast<const CSettingBool>(setting)->GetValue())
      KODI::WINDOWING::MODE48::CMode48::Forget();
  }
  // Hades: "Dolby Vision at 1080p", "HDR10+ over DisplayPort", "Dolby Vision for 3D films shown in 2D" and
  // "Try Dolby Vision on this display": turned on, they are tried with the display in use
  else if (settingId == CSettings::SETTING_VIDEOSCREEN_HADESDV1080 ||
           settingId == CSettings::SETTING_VIDEOSCREEN_HADESDVPROFILE20 ||
           settingId == CSettings::SETTING_VIDEOSCREEN_HADESDVTRYDISPLAY ||
           settingId == CSettings::SETTING_VIDEOSCREEN_HADESHDR10PLUSDP)
  {
    if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
      winSystem->TriedSettingChanged(
          settingId, std::static_pointer_cast<const CSettingBool>(setting)->GetValue());
  }
}

void CDisplaySettings::SetMonitor(const std::string& monitor)
{
  const std::shared_ptr<CSettings> settings = CServiceBroker::GetSettingsComponent()->GetSettings();
  const std::string curMonitor = settings->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR);
  if (curMonitor != monitor)
  {
    m_resolutionChangeAborted = true;
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_MONITOR, monitor);
  }
}

void CDisplaySettings::SetCurrentResolution(RESOLUTION resolution, bool save /* = false */)
{
  if (resolution == RES_WINDOW && !CServiceBroker::GetWinSystem()->CanDoWindowed())
    resolution = RES_DESKTOP;

  if (save)
  {
    // Save videoscreen.screenmode setting
    std::string mode = GetStringFromResolution(resolution);
    CServiceBroker::GetSettingsComponent()->GetSettings()->SetString(
        CSettings::SETTING_VIDEOSCREEN_SCREENMODE, mode);

    // Check if videoscreen.screen setting also needs to be saved
    // e.g. if ToggleFullscreen is called
    int currentDisplayMode = GetCurrentDisplayMode();
    int currentDisplayModeSetting = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOSCREEN_SCREEN);
    if (currentDisplayMode != currentDisplayModeSetting)
    {
      CServiceBroker::GetSettingsComponent()->GetSettings()->SetInt(CSettings::SETTING_VIDEOSCREEN_SCREEN, currentDisplayMode);
    }
  }
  else if (resolution != m_currentResolution)
  {
    m_currentResolution = resolution;
    SetChanged();
  }
}

RESOLUTION CDisplaySettings::GetDisplayResolution() const
{
  std::string mode = CServiceBroker::GetSettingsComponent()->GetSettings()->GetString(
      CSettings::SETTING_VIDEOSCREEN_SCREENMODE);
  // Hades: the mode of the menus of the display in use, where the settings hold another display's
  // (CWinSystemBase::ScreenModeFor())
  if (CWinSystemBase* winSystem = CServiceBroker::GetWinSystem())
    mode = winSystem->ScreenModeFor(mode);
  return GetResolutionFromString(mode);
}

const RESOLUTION_INFO& CDisplaySettings::GetResolutionInfo(size_t index) const
{
  std::unique_lock lock(m_critical);
  if (index >= m_resolutions.size())
    return EmptyResolution;

  return m_resolutions[index];
}

const RESOLUTION_INFO& CDisplaySettings::GetResolutionInfo(RESOLUTION resolution) const
{
  if (resolution <= RES_INVALID)
    return EmptyResolution;
  // Hades: one made for a video (AddDoubled())
  if (IsDoubled(resolution))
  {
    std::unique_lock lock(m_critical);
    const RESOLUTION_INFO* info = m_doubled.Of(resolution);
    return info ? *info : EmptyResolution;
  }

  return GetResolutionInfo((size_t)resolution);
}

RESOLUTION_INFO& CDisplaySettings::GetResolutionInfo(size_t index)
{
  std::unique_lock lock(m_critical);
  if (index >= m_resolutions.size())
  {
    EmptyModifiableResolution = RESOLUTION_INFO();
    return EmptyModifiableResolution;
  }

  return m_resolutions[index];
}

RESOLUTION_INFO& CDisplaySettings::GetResolutionInfo(RESOLUTION resolution)
{
  if (resolution <= RES_INVALID)
  {
    EmptyModifiableResolution = RESOLUTION_INFO();
    return EmptyModifiableResolution;
  }
  // Hades: one made for a video (AddDoubled()), as a copy: it is never changed (a calibration
  // made in it is not kept; it has the one of the mode that it is made of)
  if (IsDoubled(resolution))
  {
    std::unique_lock lock(m_critical);
    const RESOLUTION_INFO* info = m_doubled.Of(resolution);
    EmptyModifiableResolution = info ? *info : RESOLUTION_INFO();
    return EmptyModifiableResolution;
  }

  return GetResolutionInfo((size_t)resolution);
}

size_t CDisplaySettings::ResolutionInfoSize() const
{
  std::unique_lock lock(m_critical);
  return m_resolutions.size();
}

static_assert(RES_HADES_DOUBLED == KODI::WINDOWING::MODE48::FIRST_DOUBLED,
              "the places of the resolutions made for a video");

RESOLUTION CDisplaySettings::AddDoubled(const RESOLUTION_INFO& info,
                                        const std::string& question,
                                        RESOLUTION fallback,
                                        RESOLUTION start,
                                        RESOLUTION current)
{
  std::unique_lock lock(m_critical);
  const int res = m_doubled.Add(info, info.strDoubledFrom + "\n" + question,
                                static_cast<int>(fallback), static_cast<int>(start),
                                static_cast<int>(current));
  return res < 0 ? RES_INVALID : static_cast<RESOLUTION>(res);
}

bool CDisplaySettings::IsDoubled(RESOLUTION res)
{
  return KODI::WINDOWING::MODE48::CDoubledModes<RESOLUTION_INFO>::Is(static_cast<int>(res));
}

bool CDisplaySettings::IsLiveDoubled(RESOLUTION res) const
{
  std::unique_lock lock(m_critical);
  return m_doubled.Live(static_cast<int>(res));
}

RESOLUTION CDisplaySettings::DoubledFallback(RESOLUTION res) const
{
  std::unique_lock lock(m_critical);
  return static_cast<RESOLUTION>(m_doubled.FallbackOf(static_cast<int>(res)));
}

RESOLUTION CDisplaySettings::DoubledStart(RESOLUTION res) const
{
  std::unique_lock lock(m_critical);
  return static_cast<RESOLUTION>(m_doubled.StartOf(static_cast<int>(res)));
}

namespace
{
// The entry that the list keeps of a resolution (AddResolutionInfo())
RESOLUTION_INFO ListEntryOf(const RESOLUTION_INFO& resolution)
{
  RESOLUTION_INFO res(resolution);

  if((res.dwFlags & D3DPRESENTFLAG_MODE3DTB) == 0)
  {
    /* add corrections for some special case modes frame packing modes */

    if(res.iScreenWidth  == 1920
    && res.iScreenHeight == 2205)
    {
      res.iBlanking = 45;
      res.dwFlags  |= D3DPRESENTFLAG_MODE3DTB;
    }

    if(res.iScreenWidth  == 1280
    && res.iScreenHeight == 1470)
    {
      res.iBlanking = 30;
      res.dwFlags  |= D3DPRESENTFLAG_MODE3DTB;
    }
  }
  return res;
}
} // unnamed namespace

void CDisplaySettings::AddResolutionInfo(const RESOLUTION_INFO &resolution)
{
  std::unique_lock lock(m_critical);
  m_resolutions.push_back(ListEntryOf(resolution));
}

void CDisplaySettings::ReplaceCustomResolutions(const std::vector<RESOLUTION_INFO>& resolutions,
                                                std::optional<size_t> desktop)
{
  std::unique_lock lock(m_critical);
  RESOLUTION_LIST::Replace(m_resolutions, resolutions, desktop, RES_DESKTOP, RES_CUSTOM,
                           ListEntryOf, m_retired);
  // Hades: a resolution made for a video with the list before is of its places (AddDoubled())
  m_doubled.NewList();
  // Hades: ... and of the lists before, those that can no longer be read go (utils/RetiredKept.h)
  const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                          std::chrono::steady_clock::now().time_since_epoch())
                          .count();
  m_retiredSince.push_back(now);
  RETIRED_KEPT::LetGo(m_retired, m_retiredSince,
                      RETIRED_KEPT::ThatGo(m_retiredSince, now, [](std::size_t) { return false; }));
  ApplyCalibrations();
}

void CDisplaySettings::ApplyCalibrations()
{
  std::unique_lock lock(m_critical);
  // apply all calibrations to the resolutions
  for (ResolutionInfos::iterator itCal = m_calibrations.begin(); itCal != m_calibrations.end();
       ++itCal)
  {
    // find resolutions
    for (size_t res = RES_DESKTOP; res < m_resolutions.size(); ++res)
    {
      if (StringUtils::EqualsNoCase(itCal->strMode, m_resolutions[res].strMode))
      {
        // HACK for #28406: limitguisize inadvertently got enabled for single-plane rendering and
        // saved the resulting resolution as the calibrated resolution. Undo that here. This check
        // theoretically could catch a user-calibrated resolution but it would be an extreme
        // overscan that we are now disallowing.
        //! @todo remove once guisettings.xml files written before #28321 are gone from the wild
        if (m_resolutions[res].iScreenWidth > 1920 && m_resolutions[res].iScreenHeight > 1080 &&
            itCal->Overscan.left == 0 && itCal->Overscan.top == 0 &&
            itCal->iSubtitles == itCal->Overscan.bottom && itCal->fPixelRatio == 1.0f &&
            ((itCal->Overscan.right == 1280 && itCal->Overscan.bottom == 720) ||
             (itCal->Overscan.right == 1920 && itCal->Overscan.bottom == 1080)))
          break;

        // Overscan and subtitle position are in GUI coordinates, so a calibration made at another
        // GUI size (e.g. before the GUI size limit changed) is rescaled. One saved without its GUI
        // size is taken to be from whichever GUI size it could have been made at its right and
        // bottom edges are nearest: the current one, the full mode size or, on modes above 1080p
        // (the only ones older versions limited), a 720p/1080p limit. The guess is kept, so a later
        // change of GUI size rescales from it.
        const RESOLUTION_INFO& info = m_resolutions[res];
        int calWidth = itCal->iWidth;
        int calHeight = itCal->iHeight;
        if (calWidth <= 0 || calHeight <= 0)
        {
          calWidth = info.iWidth;
          calHeight = info.iHeight;
          const auto distance = [&](int width, int height)
          {
            return std::abs(itCal->Overscan.right - width) +
                   std::abs(itCal->Overscan.bottom - height);
          };
          for (const auto& [width, height] : {std::pair{info.iScreenWidth, info.iScreenHeight},
                                              std::pair{1920, 1080}, std::pair{1280, 720}})
          {
            const bool isScreen = width == info.iScreenWidth && height == info.iScreenHeight;
            if (width <= info.iScreenWidth && height <= info.iScreenHeight &&
                (isScreen || (info.iScreenWidth > 1920 && info.iScreenHeight > 1080)) &&
                distance(width, height) < distance(calWidth, calHeight))
            {
              calWidth = width;
              calHeight = height;
            }
          }
          itCal->iWidth = calWidth;
          itCal->iHeight = calHeight;
        }
        const auto scaleX = [&](int x)
        { return static_cast<int>(std::lround(static_cast<double>(x) * info.iWidth / calWidth)); };
        const auto scaleY = [&](int y)
        {
          return static_cast<int>(std::lround(static_cast<double>(y) * info.iHeight / calHeight));
        };

        // overscan
        m_resolutions[res].Overscan.left = scaleX(itCal->Overscan.left);
        if (m_resolutions[res].Overscan.left < -m_resolutions[res].iWidth/4)
          m_resolutions[res].Overscan.left = -m_resolutions[res].iWidth/4;
        if (m_resolutions[res].Overscan.left > m_resolutions[res].iWidth/4)
          m_resolutions[res].Overscan.left = m_resolutions[res].iWidth/4;

        m_resolutions[res].Overscan.top = scaleY(itCal->Overscan.top);
        if (m_resolutions[res].Overscan.top < -m_resolutions[res].iHeight/4)
          m_resolutions[res].Overscan.top = -m_resolutions[res].iHeight/4;
        if (m_resolutions[res].Overscan.top > m_resolutions[res].iHeight/4)
          m_resolutions[res].Overscan.top = m_resolutions[res].iHeight/4;

        m_resolutions[res].Overscan.right = scaleX(itCal->Overscan.right);
        if (m_resolutions[res].Overscan.right < m_resolutions[res].iWidth / 2)
          m_resolutions[res].Overscan.right = m_resolutions[res].iWidth / 2;
        if (m_resolutions[res].Overscan.right > m_resolutions[res].iWidth * 3/2)
          m_resolutions[res].Overscan.right = m_resolutions[res].iWidth *3/2;

        m_resolutions[res].Overscan.bottom = scaleY(itCal->Overscan.bottom);
        if (m_resolutions[res].Overscan.bottom < m_resolutions[res].iHeight / 2)
          m_resolutions[res].Overscan.bottom = m_resolutions[res].iHeight / 2;
        if (m_resolutions[res].Overscan.bottom > m_resolutions[res].iHeight * 3/2)
          m_resolutions[res].Overscan.bottom = m_resolutions[res].iHeight * 3/2;

        m_resolutions[res].iSubtitles = scaleY(itCal->iSubtitles);
        if (m_resolutions[res].iSubtitles < 0)
          m_resolutions[res].iSubtitles = 0;
        if (m_resolutions[res].iSubtitles > m_resolutions[res].iHeight * 3 / 2)
          m_resolutions[res].iSubtitles = m_resolutions[res].iHeight * 3 / 2;

        m_resolutions[res].fPixelRatio = itCal->fPixelRatio;
        if (m_resolutions[res].fPixelRatio < 0.5f)
          m_resolutions[res].fPixelRatio = 0.5f;
        if (m_resolutions[res].fPixelRatio > 2.0f)
          m_resolutions[res].fPixelRatio = 2.0f;
        break;
      }
    }
  }
}

void CDisplaySettings::UpdateCalibrations()
{
  std::unique_lock lock(m_critical);

  if (m_resolutions.size() <= RES_DESKTOP)
    return;

  // Add new (unique) resolutions
  for (ResolutionInfos::const_iterator res(m_resolutions.cbegin() + RES_CUSTOM); res != m_resolutions.cend(); ++res)
    if (std::ranges::find_if(m_calibrations, [&](const RESOLUTION_INFO& info)
                             { return StringUtils::EqualsNoCase(res->strMode, info.strMode); }) ==
        m_calibrations.cend())
      m_calibrations.emplace_back(*res);

  for (auto it = m_calibrations.begin(); it != m_calibrations.end();)
  {
    const ResolutionInfos::const_iterator res(std::find_if(
        m_resolutions.cbegin() + RES_DESKTOP, m_resolutions.cend(), [&](const RESOLUTION_INFO& info)
        { return StringUtils::EqualsNoCase(it->strMode, info.strMode); }));

    if (res != m_resolutions.cend())
    {
      // A calibration whose mode is live and still at its defaults holds no user adjustment.
      if (IsDefaultCalibration(*res))
      {
        it = m_calibrations.erase(it);
        continue;
      }
      *it = *res;
    }
    ++it;
  }
}

void CDisplaySettings::ClearCalibrations()
{
  std::unique_lock lock(m_critical);
  m_calibrations.clear();
}

DisplayMode CDisplaySettings::GetCurrentDisplayMode() const
{
  if (GetCurrentResolution() == RES_WINDOW)
    return DM_WINDOWED;

  return DM_FULLSCREEN;
}

RESOLUTION CDisplaySettings::FindBestMatchingResolution(const std::map<RESOLUTION, RESOLUTION_INFO> &resolutionInfos, int width, int height, float refreshrate, unsigned flags)
{
  // find the closest match to these in our res vector.  If we have the screen, we score the res
  RESOLUTION bestRes = RES_DESKTOP;
  float bestScore = FLT_MAX;
  flags &= D3DPRESENTFLAG_MODEMASK;

  for (std::map<RESOLUTION, RESOLUTION_INFO>::const_iterator it = resolutionInfos.begin(); it != resolutionInfos.end(); ++it)
  {
    const RESOLUTION_INFO &info = it->second;

    if ((info.dwFlags & D3DPRESENTFLAG_MODEMASK) != flags)
      continue;

    float score = 10 * (square_error((float)info.iScreenWidth, (float)width) +
                  square_error((float)info.iScreenHeight, (float)height) +
                  square_error(info.fRefreshRate, refreshrate));
    if (score < bestScore)
    {
      bestScore = score;
      bestRes = it->first;
    }
  }

  return bestRes;
}

RESOLUTION CDisplaySettings::GetResolutionFromString(const std::string &strResolution)
{

  if (strResolution == "DESKTOP")
    return RES_DESKTOP;
  else if (strResolution == "WINDOW")
    return RES_WINDOW;
  else if (strResolution.size() >= 20)
  {
    // format: WWWWWHHHHHRRR.RRRRRP333, where W = width, H = height, R = refresh, P = interlace, 3 = stereo mode
    const auto width =
        static_cast<int>(std::strtol(StringUtils::Mid(strResolution, 0, 5).c_str(), nullptr, 10));
    const auto height =
        static_cast<int>(std::strtol(StringUtils::Mid(strResolution, 5, 5).c_str(), nullptr, 10));
    const auto refresh =
        static_cast<float>(std::strtod(StringUtils::Mid(strResolution, 10, 9).c_str(), nullptr));
    unsigned flags = 0;

    // look for 'i' and treat everything else as progressive,
    if(StringUtils::Mid(strResolution, 19,1) == "i")
      flags |= D3DPRESENTFLAG_INTERLACED;

    if(StringUtils::Mid(strResolution, 20,3) == "sbs")
      flags |= D3DPRESENTFLAG_MODE3DSBS;
    else if(StringUtils::Mid(strResolution, 20,3) == "tab")
      flags |= D3DPRESENTFLAG_MODE3DTB;

    std::map<RESOLUTION, RESOLUTION_INFO> resolutionInfos;
    for (size_t resolution = RES_DESKTOP; resolution < CDisplaySettings::GetInstance().ResolutionInfoSize(); resolution++)
      resolutionInfos.try_emplace(static_cast<RESOLUTION>(resolution),
                                  CDisplaySettings::GetInstance().GetResolutionInfo(resolution));

    return FindBestMatchingResolution(resolutionInfos, width, height, refresh, flags);
  }

  return RES_DESKTOP;
}

std::string CDisplaySettings::GetStringFromResolution(RESOLUTION resolution, float refreshrate /* = 0.0f */)
{
  if (resolution == RES_WINDOW)
    return "WINDOW";

  if (resolution >= RES_DESKTOP &&
      resolution < static_cast<RESOLUTION>(CDisplaySettings::GetInstance().ResolutionInfoSize()))
  {
    const RESOLUTION_INFO &info = CDisplaySettings::GetInstance().GetResolutionInfo(resolution);
    // also handle RES_DESKTOP resolutions with non-default refresh rates
    if (resolution != RES_DESKTOP || (refreshrate > 0.0f && refreshrate != info.fRefreshRate))
    {
      return StringUtils::Format("{:05}{:05}{:09.5f}{}", info.iScreenWidth, info.iScreenHeight,
                                 refreshrate > 0.0f ? refreshrate : info.fRefreshRate,
                                 ModeFlagsToString(info.dwFlags, true));
    }
  }

  return "DESKTOP";
}

RESOLUTION CDisplaySettings::GetResolutionForScreen()
{
  DisplayMode mode = CServiceBroker::GetSettingsComponent()->GetSettings()->GetInt(CSettings::SETTING_VIDEOSCREEN_SCREEN);
  if (mode == DM_WINDOWED)
    return RES_WINDOW;

  return RES_DESKTOP;
}

void CDisplaySettings::SettingOptionsModesFiller(const std::shared_ptr<const CSetting>& setting,
                                                 std::vector<StringSettingOption>& list,
                                                 std::string& current)
{
  for (auto index = static_cast<unsigned int>(RES_CUSTOM);
       index < CDisplaySettings::GetInstance().ResolutionInfoSize(); ++index)
  {
    const RESOLUTION_INFO& mode = CDisplaySettings::GetInstance().GetResolutionInfo(index);

    if (mode.dwFlags ^ D3DPRESENTFLAG_INTERLACED)
    {
      const std::string screenmode =
          GetStringFromResolution(static_cast<RESOLUTION>(index), mode.fRefreshRate);

      list.emplace_back(
          StringUtils::Format("{}x{}{} {:0.2f}Hz", mode.iScreenWidth, mode.iScreenHeight,
                              ModeFlagsToString(mode.dwFlags, false), mode.fRefreshRate),
          screenmode);
    }
  }

  std::ranges::sort(list, [](const StringSettingOption& i, const StringSettingOption& j)
                    { return (i.value > j.value); });
}

void CDisplaySettings::SettingOptionsRefreshChangeDelaysFiller(
    const SettingConstPtr& /*setting*/, std::vector<IntegerSettingOption>& list, int& /*current*/)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13551), 0);

  for (int i = 1; i <= MAX_REFRESH_CHANGE_DELAY; i++)
    list.emplace_back(
        StringUtils::Format(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(13553),
                            static_cast<double>(i) / 10.0),
        i);
}

void CDisplaySettings::SettingOptionsRefreshRatesFiller(const SettingConstPtr& setting,
                                                        std::vector<StringSettingOption>& list,
                                                        std::string& current)
{
  // get the proper resolution
  RESOLUTION res = CDisplaySettings::GetInstance().GetDisplayResolution();
  if (res < RES_WINDOW)
    return;

  // only add "Windowed" if in windowed mode
  if (res == RES_WINDOW)
  {
    current = "WINDOW";
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(242),
                      current);
    return;
  }

  RESOLUTION_INFO resInfo = CDisplaySettings::GetInstance().GetResolutionInfo(res);
  // The only meaningful parts of res here are iScreenWidth, iScreenHeight
  std::vector<REFRESHRATE> refreshrates = CServiceBroker::GetWinSystem()->RefreshRates(resInfo.iScreenWidth, resInfo.iScreenHeight, resInfo.dwFlags);

  bool match = false;
  for (const auto& refreshrate : refreshrates)
  {
    const std::string screenmode = GetStringFromResolution(
        static_cast<RESOLUTION>(refreshrate.ResInfo_Index), refreshrate.RefreshRate);
    if (!match && StringUtils::EqualsNoCase(std::static_pointer_cast<const CSettingString>(setting)->GetValue(), screenmode))
      match = true;
    list.emplace_back(StringUtils::Format("{:.2f}", refreshrate.RefreshRate), screenmode);
  }

  // Hades: not from an empty list (the display no longer has a mode of that size, after a change
  // of its EDID): the setting keeps its value, and there is nothing to fall back to
  if (!match && !refreshrates.empty())
    current = GetStringFromResolution(res, CServiceBroker::GetWinSystem()->DefaultRefreshRate(refreshrates).RefreshRate);
}

void CDisplaySettings::SettingOptionsResolutionsFiller(const SettingConstPtr& setting,
                                                       std::vector<IntegerSettingOption>& list,
                                                       int& current)
{
  RESOLUTION res = CDisplaySettings::GetInstance().GetDisplayResolution();
  RESOLUTION_INFO info = CDisplaySettings::GetInstance().GetResolutionInfo(res);
  if (res == RES_WINDOW)
  {
    current = res;
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(242), res);
  }
  else
  {
    std::map<RESOLUTION, RESOLUTION_INFO> resolutionInfos;
    std::vector<RESOLUTION_WHR> resolutions = CServiceBroker::GetWinSystem()->ScreenResolutions(info.fRefreshRate);
    for (const auto& resolution : resolutions)
    {
      const std::string resLabel =
          StringUtils::Format("{}x{}{}{}", resolution.m_screenWidth, resolution.m_screenHeight,
                              ModeFlagsToString(resolution.flags, false),
                              resolution.width > resolution.m_screenWidth &&
                                      resolution.height > resolution.m_screenHeight
                                  ? " (HiDPI)"
                                  : "");
      list.emplace_back(resLabel, resolution.ResInfo_Index);

      resolutionInfos.try_emplace(
          static_cast<RESOLUTION>(resolution.ResInfo_Index),
          CDisplaySettings::GetInstance().GetResolutionInfo(resolution.ResInfo_Index));
    }

    // ids are unique, so try to find a match by id first. Then resort to best matching resolution.
    if (!info.strId.empty())
    {
      const auto it = std::ranges::find_if(
          resolutionInfos, [&info](const std::pair<RESOLUTION, RESOLUTION_INFO>& resItem)
          { return info.strId == resItem.second.strId; });
      current =
          it != resolutionInfos.end()
              ? it->first
              : FindBestMatchingResolution(resolutionInfos, info.iScreenWidth, info.iScreenHeight,
                                           info.fRefreshRate, info.dwFlags);
    }
    else
    {
      current = FindBestMatchingResolution(resolutionInfos, info.iScreenWidth, info.iScreenHeight,
                                           info.fRefreshRate, info.dwFlags);
    }
  }
}

void CDisplaySettings::SettingOptionsDispModeFiller(const SettingConstPtr& /*setting*/,
                                                    std::vector<IntegerSettingOption>& list,
                                                    int& /*current*/)
{
  // The user should only be able to disable windowed modes with the canwindowed
  // setting. When the user sets canwindowed to true but the windowing system
  // does not support windowed modes, we would just shoot ourselves in the foot
  // by offering the option.
  if (CServiceBroker::GetSettingsComponent()->GetAdvancedSettings()->m_canWindowed && CServiceBroker::GetWinSystem()->CanDoWindowed())
    list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(242),
                      DM_WINDOWED);

  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(244),
                    DM_FULLSCREEN);
}

void CDisplaySettings::SettingOptionsStereoscopicModesFiller(
    const SettingConstPtr& /*setting*/, std::vector<IntegerSettingOption>& list, int& /*current*/)
{
  CGUIComponent *gui = CServiceBroker::GetGUI();
  if (gui)
  {
    const CStereoscopicsManager &stereoscopicsManager = gui->GetStereoscopicsManager();
    // Hades: the mode in use named as it goes to the display, as the notification names it: "Over /
    // Under" for a side-by-side video drawn for frame packing looked like a wrong detection (issue
    // #33)
    const RenderStereoMode inUse = stereoscopicsManager.GetStereoMode();

    for (int i = static_cast<int>(RenderStereoMode::OFF);
         i < static_cast<int>(RenderStereoMode::COUNT); ++i)
    {
      const auto mode = static_cast<RenderStereoMode>(i);
      if (CServiceBroker::GetRenderSystem()->SupportsStereo(mode))
        list.emplace_back(mode == inUse ? stereoscopicsManager.GetLabelOfModeInUse()
                                        : stereoscopicsManager.GetLabelForStereoMode(mode),
                          i);
      // Hades: side by side with each eye whole after side by side, where the window system has it,
      // as in the list of 3D modes and of the preferred mode: choosing it here is that choice of the
      // user (CStereoscopicsManager::OnSettingChanged()). Not where side by side is in use and goes
      // out so already: its entry names it (GetLabelOfModeInUse()).
      if (mode == RenderStereoMode::SPLIT_VERTICAL &&
          CServiceBroker::GetWinSystem()->OffersStereoWholeEyes() &&
          CServiceBroker::GetRenderSystem()->SupportsStereo(mode) &&
          !(inUse == mode && stereoscopicsManager.WholeEyesShown()))
        list.emplace_back(
            stereoscopicsManager.GetLabelForStereoMode(RenderStereoMode::SPLIT_VERTICAL_FULL),
            static_cast<int>(RenderStereoMode::SPLIT_VERTICAL_FULL));
    }
  }
}

void CDisplaySettings::SettingOptionsPreferredStereoscopicViewModesFiller(
    const SettingConstPtr& /*setting*/, std::vector<IntegerSettingOption>& list, int& /*current*/)
{
  const CStereoscopicsManager &stereoscopicsManager = CServiceBroker::GetGUI()->GetStereoscopicsManager();

  list.emplace_back(stereoscopicsManager.GetLabelForStereoMode(RenderStereoMode::AUTO),
                    static_cast<int>(RenderStereoMode::AUTO)); // option for autodetect
  // don't add "off" to the list of preferred modes as this doesn't make sense
  for (int i = static_cast<int>(RenderStereoMode::OFF) + 1;
       i < static_cast<int>(RenderStereoMode::COUNT); ++i)
  {
    const auto mode = static_cast<RenderStereoMode>(i);
    // also skip "mono" mode which is no real stereoscopic mode
    if (mode != RenderStereoMode::MONO && CServiceBroker::GetRenderSystem()->SupportsStereo(mode))
      list.emplace_back(stereoscopicsManager.GetLabelForStereoMode(mode), i);
    // Hades: side by side with each eye whole after side by side, where the window system has it
    if (mode == RenderStereoMode::SPLIT_VERTICAL &&
        CServiceBroker::GetWinSystem()->OffersStereoWholeEyes() &&
        CServiceBroker::GetRenderSystem()->SupportsStereo(mode))
      list.emplace_back(
          stereoscopicsManager.GetLabelForStereoMode(RenderStereoMode::SPLIT_VERTICAL_FULL),
          static_cast<int>(RenderStereoMode::SPLIT_VERTICAL_FULL));
  }
}

void CDisplaySettings::SettingOptionsMonitorsFiller(const SettingConstPtr& setting,
                                                    std::vector<StringSettingOption>& list,
                                                    std::string& current)
{
  CWinSystemBase* winSystem = CServiceBroker::GetWinSystem();
  if (!winSystem)
    return;

  const std::shared_ptr<const CSettingsComponent> settingsComponent =
      CServiceBroker::GetSettingsComponent();
  if (!settingsComponent)
    return;

  const std::shared_ptr<const CSettings> settings = settingsComponent->GetSettings();
  if (!settings)
    return;

  // Hades: each shown by what the window system shows it by (the name of its display), and kept
  // by its name as before
  const std::vector<CWinSystemBase::OutputOption> monitors = winSystem->GetConnectedOutputOptions();
  std::string currentMonitor = settings->GetString(CSettings::SETTING_VIDEOSCREEN_MONITOR);

  bool foundMonitor = false;
  for (auto const& monitor : monitors)
  {
    if (monitor.value == currentMonitor)
    {
      foundMonitor = true;
    }
    list.emplace_back(monitor.label, monitor.value);
  }

  if (!foundMonitor && !current.empty())
  {
    // Add current value so no monitor change is triggered when entering the settings screen and
    // the preferred monitor is preserved
    list.emplace_back(winSystem->GetMissingOutputLabel(current), current);
  }
}

void CDisplaySettings::ClearCustomResolutions()
{
  // (Hades: under the lock of the list, as AddResolutionInfo())
  std::unique_lock lock(m_critical);
  // Hades: a resolution made for a video with the list before is of its places (AddDoubled())
  m_doubled.NewList();
  if (m_resolutions.size() > RES_CUSTOM)
  {
    std::vector<RESOLUTION_INFO>::iterator firstCustom = m_resolutions.begin()+RES_CUSTOM;
    m_resolutions.erase(firstCustom, m_resolutions.end());
  }
}

void CDisplaySettings::SettingOptionsCmsModesFiller(const SettingConstPtr& /*setting*/,
                                                    std::vector<IntegerSettingOption>& list,
                                                    int& /*current*/)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36580),
                    CMS_MODE_3DLUT);
#ifdef HAVE_LCMS2
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36581),
                    CMS_MODE_PROFILE);
#endif
}

void CDisplaySettings::SettingOptionsCmsWhitepointsFiller(const SettingConstPtr& /*setting*/,
                                                          std::vector<IntegerSettingOption>& list,
                                                          int& /*current*/)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36586),
                    CMS_WHITEPOINT_D65);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36587),
                    CMS_WHITEPOINT_D93);
}

void CDisplaySettings::SettingOptionsCmsPrimariesFiller(const SettingConstPtr& /*setting*/,
                                                        std::vector<IntegerSettingOption>& list,
                                                        int& /*current*/)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36588),
                    CMS_PRIMARIES_AUTO);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36589),
                    CMS_PRIMARIES_BT709);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36579),
                    CMS_PRIMARIES_BT2020);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36590),
                    CMS_PRIMARIES_170M);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36591),
                    CMS_PRIMARIES_BT470M);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36592),
                    CMS_PRIMARIES_BT470BG);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36593),
                    CMS_PRIMARIES_240M);
}

void CDisplaySettings::SettingOptionsCmsGammaModesFiller(const SettingConstPtr& /*setting*/,
                                                         std::vector<IntegerSettingOption>& list,
                                                         int& /*current*/)
{
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36582),
                    CMS_TRC_BT1886);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36583),
                    CMS_TRC_INPUT_OFFSET);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36584),
                    CMS_TRC_OUTPUT_OFFSET);
  list.emplace_back(CServiceBroker::GetResourcesComponent().GetLocalizeStrings().Get(36585),
                    CMS_TRC_ABSOLUTE);
}

