/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProjectorControl.h"

#include "ProjectorFeed.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogProgress.h"
#include "guilib/GUIComponent.h"
#include "guilib/GUIWindowManager.h"
#include "guilib/WindowIDs.h"
#include "guilib/GUIUtils.h"
#include "messaging/ApplicationMessenger.h"
#include "messaging/helpers/DialogHelper.h"
#include "messaging/helpers/DialogOKHelper.h"
#include "resources/LocalizeStrings.h"
#include "resources/ResourcesComponent.h"
#include "settings/Settings.h"
#include "settings/SettingsComponent.h"
#include "settings/lib/Setting.h"
#include "settings/lib/SettingsManager.h"
#include "utils/Digest.h"
#include "utils/StringUtils.h"
#include "utils/Variant.h"
#include "utils/log.h"

#include <algorithm>
#include <chrono>
#include <mutex>

using namespace std::chrono_literals;

namespace PROJECTOR
{

namespace
{
// the core strings of the control (English), translated in Estuary at the same place from 54700
// (GUIDialogSettingsBase::GetLocalizedString() for the settings, CGUIUtils::GetHadesString())
constexpr uint32_t CORE = 62700;
constexpr uint32_t ESTUARY = 54700;
std::string Text(uint32_t core)
{
  return CGUIUtils::GetHadesString(core, ESTUARY + (core - CORE));
}
std::string Trimmed(std::string text)
{
  StringUtils::Trim(text);
  return text;
}
std::string Fill(std::string text,
                 const std::string& a,
                 const std::string& b = "",
                 const std::string& c = "")
{
  StringUtils::Replace(text, "{0}", a);
  StringUtils::Replace(text, "{1}", b);
  StringUtils::Replace(text, "{2}", c);
  return text;
}
// a word of the player information: Estuary's string, as $ADDON[skin.estuary n] takes it for the
// rows of the page in every skin; English where there is none (as WinSystemGbmGLESContext does)
std::string Word(uint32_t id, const char* english)
{
  const std::string& text =
      CServiceBroker::GetResourcesComponent().GetLocalizeStrings().GetAddonString("skin.estuary",
                                                                                  id);
  return text.empty() ? std::string(english) : text;
}

std::string PowerText(Power power)
{
  switch (power)
  {
    case Power::ON:
      return Text(62763);
    case Power::STANDBY:
      return Text(62764);
    case Power::WARMING:
      return Text(62765);
    case Power::COOLING:
      return Text(62766);
    case Power::ERROR:
      return Text(62767);
    case Power::UNKNOWN:
      break;
  }
  return Text(62768);
}

//! Hades: an anamorphic mode in the words of the interface: Off translated, A to D as the projector
//! names them
std::string AnamorphicWord(int value)
{
  return value == 0 ? Text(62703) : std::string(AnamorphicName(value));
}

//! the settings of the picture mode of each kind of signal (Signal)
const char* ModeSetting(Signal signal)
{
  switch (signal)
  {
    case Signal::SDR:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODESDR;
    case Signal::HDR10:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODEHDR10;
    case Signal::HLG:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODEHLG;
    case Signal::DOLBY_VISION:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODEDV;
    case Signal::THREE_D:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODE3D;
    case Signal::MENUS:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODEMENUS;
    case Signal::SDR_BT2020:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODESDR2020;
    case Signal::SDR_P3:
      return CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORMODESDRP3;
    case Signal::NONE:
      break;
  }
  return nullptr;
}
constexpr Signal KINDS[] = {Signal::SDR,          Signal::HDR10,   Signal::HLG,
                            Signal::DOLBY_VISION, Signal::THREE_D, Signal::MENUS,
                            Signal::SDR_BT2020,   Signal::SDR_P3};

std::shared_ptr<CSettings> SettingsNow()
{
  const auto component = CServiceBroker::GetSettingsComponent();
  return component ? component->GetSettings() : nullptr;
}

Brand BrandSet()
{
  const auto settings = SettingsNow();
  return settings ? BrandOf(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOR))
                  : Brand::NONE;
}

// what the player information shows (PlayerInfoText()), set by the thread of the control
struct Status
{
  Brand brand = Brand::NONE;
  bool lens = false;
  int memory = 0;
  int anamorphic = NO_ANAMORPHIC;
  Signal signal = Signal::NONE;
  int code = -1;
  Failure problem = Failure::NONE;
  bool off = false;
  bool blockedAddress = false;
};
std::mutex g_statusLock;
Status g_status;
} // namespace

CProjectorControl::CProjectorControl() : CThread("ProjectorControl")
{
  if (const auto settings = SettingsNow())
    settings->GetSettingsManager()->RegisterCallback(
        this, {CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOR,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORTEST,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOROSD});
  Create();
}

CProjectorControl::~CProjectorControl()
{
  if (const auto settings = SettingsNow())
    settings->GetSettingsManager()->UnregisterCallback(this);
  m_bStop = true;
  m_testStop = true;
  m_wake.Set();
  StopThread(true);
  SetBarsWanted(false);
  SetGamutWanted(false);
  SetSafeBand(0.0);
  std::lock_guard lock(g_statusLock);
  g_status = {};
}

double CProjectorControl::Now() const
{
  return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

CProjectorControl::Config CProjectorControl::ReadConfig()
{
  Config config;
  const auto settings = SettingsNow();
  if (!settings)
    return config;
  // (Hades: the player controls inside a scope picture: "always" needs no projector)
  config.osd = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOROSD);
  config.brand = BrandOf(settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOR));
  if (config.brand == Brand::NONE)
    return config;
  config.address =
      Trimmed(settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS));
  config.password = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORPASSWORD);
  config.confirmed = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORCONFIRMED);
  config.lens = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENS);
  LensSettings& s = config.lensSettings;
  s.narrowMemory = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSNARROW);
  s.wideFrom = settings->GetNumber(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDEFROM);
  s.wideMemory = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDE);
  s.widestMemory = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDEST);
  s.widestFrom = settings->GetNumber(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDESTFROM);
  s.holdSeconds = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSHOLD);
  s.backAtStop = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSSTOP);
  // (Hades: the anamorphic mode, of a protocol that has it: a value it has not is left alone)
  const auto anamorphic = [&](const char* id)
  {
    const int value = settings->GetInt(id);
    return value >= 0 && value < AnamorphicModesOf(config.brand) ? value : NO_ANAMORPHIC;
  };
  s.narrowAnamorphic = anamorphic(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORANAMORPHICNARROW);
  s.wideAnamorphic = anamorphic(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORANAMORPHICWIDE);
  s.widestAnamorphic = anamorphic(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORANAMORPHICWIDEST);
  for (const Signal kind : KINDS)
    config.modes[static_cast<int>(kind)] = settings->GetInt(ModeSetting(kind));
  return config;
}

void CProjectorControl::Process()
{
  while (!m_bStop)
  {
    // Hades: while the control is off, nothing until a setting of the control or the test wakes it
    // (OnSettingChanged(), OnSettingAction()); while it is on, as often as the picture is followed (and
    // while the player controls are always kept in a band: whether a video plays)
    if (const int ms = ControlWaitMs(!m_configRead || m_config.Active()); ms < 0)
      m_wake.Wait();
    else
      m_wake.Wait(std::chrono::milliseconds(ms));
    if (m_bStop)
      break;
    Tick();
  }
}

std::unique_ptr<CSession> CProjectorControl::MakeSession(const Config& config,
                                                         const std::atomic<bool>* stop)
{
  const std::string prefix =
      StringUtils::Format("Projector: {} {}: ", BrandName(config.brand), config.address);
  auto session = std::make_unique<CSession>(
      config.brand, config.address, DefaultPort(config.brand), config.password,
      [](const std::string& data)
      { return KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256, data); },
      [prefix](const std::string& line) { CLog::Log(LOGINFO, "{}{}", prefix, line); },
      stop ? stop : &m_bStop);
  session->PreferHashedPassword(m_hashed);
  return session;
}

void CProjectorControl::Tick()
{
  const Config config = ReadConfig();
  if (!m_configRead || !config.SameLink(m_config))
  {
    // another projector, address or password: everything is asked again
    m_sentMemory = 0;
    m_sentAnamorphic = ANAMORPHIC_UNKNOWN;
    m_sentSignal = Signal::NONE;
    m_sentCode = -1;
    m_modeSignal = Signal::NONE;
    m_modeCode = -1;
    m_failures = 0;
    m_retryAt = 0.0;
    m_lensQuietUntil = 0.0;
    m_blocked = false;
    m_addressSaid = false;
    m_noticeGiven = false;
    m_hashed = false;
    m_model.clear();
    m_problem = Failure::NONE;
    m_off = false;
    m_lens.Reset();
    m_signal.Reset();
    if (m_configRead || config.brand != Brand::NONE)
      CLog::Log(LOGINFO, "Projector: control {}{}{}",
                config.brand == Brand::NONE ? "off" : BrandName(config.brand),
                config.brand == Brand::NONE ? "" : " at ",
                config.brand == Brand::NONE ? "" : config.address);
  }
  else if (m_signal.Taken() != Signal::NONE)
  {
    // the user chose another mode for the kind of signal of now: it is sent
    const int index = static_cast<int>(m_signal.Taken());
    if (config.modes[index] != m_config.modes[index])
    {
      m_modeSignal = m_signal.Taken();
      m_modeCode = config.modes[index];
    }
  }
  if (config.lens != m_config.lens || config.brand == Brand::NONE)
    m_lens.Reset();
  m_config = config;
  m_configRead = true;
  SetBarsWanted(config.brand != Brand::NONE && config.lens);
  SetGamutWanted(config.brand != Brand::NONE);

  const auto player = CServiceBroker::GetAppComponents().GetComponent<CApplicationPlayer>();
  const bool playing = player && player->IsPlayingVideo();

  const unsigned int testAsked = m_testAsked.exchange(0);
  const Address address = ReadAddress(config.address);
  const bool allowed = config.brand != Brand::NONE && address.valid &&
                       (address.home || config.address == config.confirmed);
  if (testAsked)
  {
    const std::string text = !allowed ? (config.brand == Brand::NONE || !address.valid
                                             ? Text(62761)
                                             : Fill(Text(62760), config.address))
                                      : RunTest(config);
    {
      std::lock_guard lock(m_testLock);
      m_testText = text;
      m_testDoneNumber = testAsked;
    }
    m_testDone.Set();
  }
  if (!allowed)
  {
    if (config.brand != Brand::NONE && !m_addressSaid)
    {
      m_addressSaid = true;
      CLog::Log(LOGWARNING, "Projector: nothing is sent: {}",
                !address.valid ? "the address is not an IP address"
                               : "the address is not of a home network, and was not confirmed");
    }
    // (Hades: no projector followed: the band of the player controls only where it is always kept)
    FollowOsd(config, playing, false);
    Publish();
    return;
  }

  const double now = Now();
  const Fed fed = Read();

  LensWanted lens;
  if (config.lens)
  {
    // (no picture presented in the last second, or a video in 3D, whose frame holds two pictures: the
    // lens stays where it is)
    Shape shape = fed.shape;
    if (fed.pictureAge > 1.0 || fed.signal == Signal::THREE_D)
      shape.valid = false;
    lens = m_lens.Update(now, playing, shape, config.lensSettings);
    if (lens.changed)
    {
      // (Hades: and the anamorphic mode, where one is set for the class; a class may have neither)
      std::string wanted = lens.memory > 0 ? StringUtils::Format("lens memory {}", lens.memory)
                                           : std::string("no lens memory");
      if (lens.anamorphic != NO_ANAMORPHIC)
        wanted += StringUtils::Format(", anamorphic {}", AnamorphicName(lens.anamorphic));
      if (lens.why == WHY_STOP)
        CLog::Log(LOGINFO, "Projector: {} wanted: {}", wanted, lens.why);
      else
        CLog::Log(LOGINFO, "Projector: {} wanted: {} ({:.2f}:1, {})", wanted, lens.why, lens.ratio,
                  fed.how);
    }
  }
  // (Hades: the menus and SDR in a wide gamut are kinds of their own where the user gave them a mode;
  // a gamut not told in the last 2 s is BT.709's)
  const Signal kind = KindOf(fed.signalAge < 2.0 ? fed.signal : Signal::NONE, playing,
                             fed.gamutAge < 2.0 ? fed.gamut : 0,
                             config.modes[static_cast<int>(Signal::MENUS)] != AS_SDR_VIDEO,
                             config.modes[static_cast<int>(Signal::SDR_BT2020)] != AS_SDR_VIDEO,
                             config.modes[static_cast<int>(Signal::SDR_P3)] != AS_SDR_VIDEO);
  // (Hades: and the mode of the output: a change of it starts the wait again)
  const Signal taken = m_signal.Update(now, kind, fed.mode);
  if (taken != Signal::NONE)
  {
    m_modeSignal = taken;
    m_modeCode = config.modes[static_cast<int>(taken)];
    const char* name = m_modeCode >= 0 ? ModeNameOf(config.brand, m_modeCode) : nullptr;
    CLog::Log(LOGINFO, "Projector: the signal is {}: picture mode {}", SignalName(taken),
              name ? name : "left as it is");
  }

  const bool lensWaits = config.lens && lens.memory > 0 && lens.memory != m_sentMemory;
  const bool lensDue = lensWaits && now >= m_lensQuietUntil;
  // (Hades: the anamorphic mode after its lens memory, which recalls one of its own: not before it)
  const bool anamorphicDue = config.lens && lens.anamorphic != NO_ANAMORPHIC &&
                             lens.anamorphic != m_sentAnamorphic && (!lensWaits || lensDue);
  const bool modeDue = m_modeSignal != Signal::NONE && m_modeCode >= 0 &&
                       !(m_modeSignal == m_sentSignal && m_modeCode == m_sentCode);
  // (Hades: and not before the least time after the last talk, TalkGapSeconds())
  if ((lensDue || anamorphicDue || modeDue) && !m_blocked && now >= m_retryAt && now >= m_talkAfter)
    Send(config, playing, lensDue ? lens.memory : 0,
         anamorphicDue ? lens.anamorphic : NO_ANAMORPHIC, modeDue ? m_modeSignal : Signal::NONE,
         modeDue ? m_modeCode : -1);
  // (Hades: the player controls inside the picture while the projector shows it as scope: what the
  // control wants of the lens, whether or not the projector has taken it yet)
  FollowOsd(config, playing, config.lens && ShowsScope(m_lens.Now()));
  Publish();
}

void CProjectorControl::FollowOsd(const Config& config, bool playing, bool scope)
{
  const double band = SafeBand(config.osd, playing, scope, m_lens.Now().ratio);
  SetSafeBand(band);
  // the skin: its frame is 16:9, 1080 high (Estuary), whatever the output's size
  const int units = InsetSkinUnits(InsetOf(band, 16.0 / 9.0));
  const std::string steps = InsetSteps(units);
  const double now = Now();
  if (steps == m_osdSteps && (steps.empty() || now - m_osdToldAt < OSD_RETELL_SECONDS))
    return;
  if (steps != m_osdSteps)
    CLog::Log(LOGINFO, "Projector: the player controls {}",
              steps.empty() ? std::string("as the skin places them")
                            : StringUtils::Format("inside a band of {:.2f}:1 ({} of 1080 above and "
                                                  "below)",
                                                  band, units));
  m_osdSteps = steps;
  m_osdToldAt = now;
  // (on the thread of the interface, which owns the windows: a builtin, as Kodi's own code posts one)
  const auto messenger = CServiceBroker::GetAppMessenger();
  if (!messenger)
    return;
  if (steps.empty())
  {
    messenger->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                       "ClearProperty(hades.osd.inset,home)");
    messenger->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                       "ClearProperty(hades.osd.insetsteps,home)");
  }
  else
  {
    messenger->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                       StringUtils::Format("SetProperty(hades.osd.inset,{},home)", units));
    messenger->PostMsg(TMSG_EXECUTE_BUILT_IN, -1, -1, nullptr,
                       StringUtils::Format("SetProperty(hades.osd.insetsteps,{},home)", steps));
  }
}

std::string CProjectorControl::RunTest(const Config& config)
{
  CLog::Log(LOGINFO, "Projector: test of the connection");
  // (Hades: a talk too: the next one not before TalkGapSeconds() after it)
  const TalkEnd end(*this);
  // (stopped where the user cancels it, or the settings no longer wait for it)
  auto session = MakeSession(config, &m_testStop);
  Result result = session->Open();
  Power power = Power::UNKNOWN;
  std::string model;
  if (result.Ok())
    result = session->GetPower(power);
  if (result.Ok())
  {
    const Result read = session->GetModel(model);
    if (!read.Ok() && read.failure != Failure::NOT_AVAILABLE)
      result = read;
  }
  session->Close();
  std::string text;
  const std::string name = BrandName(config.brand);
  switch (result.failure)
  {
    case Failure::NONE:
      m_hashed = session->UsedHashedPassword();
      m_model = model;
      text = model.empty() ? Fill(Text(62752), name, PowerText(power))
                           : Fill(Text(62751), name, model, PowerText(power));
      // (the settings may have been fixed: what waited is tried again now)
      m_blocked = false;
      m_failures = 0;
      m_retryAt = 0.0;
      m_problem = Failure::NONE;
      break;
    case Failure::PASSWORD_REFUSED:
      text = Fill(Text(62754), name);
      break;
    case Failure::PASSWORD_NEEDED:
      text = Fill(Text(62755), name);
      break;
    case Failure::BUSY:
      text = Fill(Text(62756), name);
      break;
    case Failure::NO_ANSWER:
      text = Fill(Text(62769), name);
      break;
    case Failure::PROTOCOL:
    case Failure::REJECTED:
      text = Fill(Text(62762), name, result.detail);
      break;
    default:
      text = Fill(Text(62753), name, config.address);
      break;
  }
  CLog::Log(LOGINFO, "Projector: test: {}{}{}", FailureName(result.failure),
            result.detail.empty() ? "" : ": ", result.detail);
  return text;
}

void CProjectorControl::Send(
    const Config& config, bool playing, int memory, int anamorphic, Signal signal, int mode)
{
  // Hades: the next talk not before TalkGapSeconds() after this one has ended (its session closed)
  const TalkEnd end(*this);
  // Hades: begun while the output settles (CSignalFollow::Settling()): what fails is asked again soon
  // and quietly (QuietRetry(), CommandRefused())
  const bool settling = m_signal.Settling(Now());
  auto session = MakeSession(config);
  Result result = session->Open();
  if (!result.Ok())
  {
    Failed(config, result, playing, "connecting", settling);
    return;
  }
  m_hashed = session->UsedHashedPassword();
  Power power = Power::UNKNOWN;
  result = session->GetPower(power);
  if (!result.Ok())
  {
    session->Close();
    Failed(config, result, playing, "reading its power", settling);
    return;
  }
  if (power != Power::ON)
  {
    session->Close();
    m_off = true;
    m_failures++;
    m_retryAt = Now() + RetryAfter(m_failures);
    CLog::Log(LOGINFO, "Projector: it is {}: nothing sent; asked again in {:.0f} s",
              PowerName(power), RetryAfter(m_failures));
    if (playing && !m_noticeGiven)
    {
      m_noticeGiven = true;
      Notify(Fill(Text(62758), BrandName(config.brand)));
    }
    return;
  }
  m_off = false;
  // a command that the projector refuses, or that it took without saying so in time, is not sent
  // again (it may have been done: a lens that moved); one whose connection was lost is (Hades: and
  // one that it did not answer while the output settled, CommandRefused())
  const auto refused = [settling](const Result& r) { return CommandRefused(r.failure, settling); };
  bool clean = true;
  if (signal != Signal::NONE)
  {
    result = session->SetPictureMode(mode);
    const char* name = ModeNameOf(config.brand, mode);
    CLog::Log(LOGINFO, "Projector: picture mode {} for {}: {}{}{}", name ? name : "?",
              SignalName(signal), FailureName(result.failure), result.detail.empty() ? "" : ": ",
              result.detail);
    if (result.Ok() || refused(result))
    {
      m_sentSignal = signal;
      m_sentCode = mode;
    }
    if (!result.Ok())
    {
      if (!refused(result))
      {
        session->Close();
        Failed(config, result, playing, "selecting the picture mode", settling);
        return;
      }
      clean = false;
      m_problem = Failure::REJECTED;
      // (the command in the words of the player information, in the language of the interface)
      const std::string named = name ? name : "?";
      Notify(Fill(Text(62757), BrandName(config.brand), Fill(Word(54785, "mode {0}"), named)));
    }
  }
  if (memory > 0)
  {
    result = session->SetLensMemory(memory);
    m_lensQuietUntil = Now() + LENS_QUIET_SECONDS;
    CLog::Log(LOGINFO, "Projector: lens memory {}: {}{}{}", memory, FailureName(result.failure),
              result.detail.empty() ? "" : ": ", result.detail);
    if (result.Ok() || refused(result))
      m_sentMemory = memory;
    // (Hades: a JVC's installation mode recalls an anamorphic mode of its own: the one of the class is
    // sent again after it)
    m_sentAnamorphic = ANAMORPHIC_UNKNOWN;
    if (!result.Ok())
    {
      if (!refused(result))
      {
        session->Close();
        Failed(config, result, playing, "selecting the lens memory", settling);
        return;
      }
      clean = false;
      m_problem = Failure::REJECTED;
      Notify(Fill(Text(62757), BrandName(config.brand),
                  Fill(Word(54794, "memory {0}"), std::to_string(memory))));
    }
  }
  // Hades: the anamorphic mode of the class (JVC), after its lens memory
  if (anamorphic != NO_ANAMORPHIC)
  {
    result = session->SetAnamorphic(anamorphic);
    CLog::Log(LOGINFO, "Projector: anamorphic {}: {}{}{}", AnamorphicName(anamorphic),
              FailureName(result.failure), result.detail.empty() ? "" : ": ", result.detail);
    if (result.Ok() || refused(result))
      m_sentAnamorphic = anamorphic;
    if (!result.Ok())
    {
      if (!refused(result))
      {
        session->Close();
        Failed(config, result, playing, "selecting the anamorphic mode", settling);
        return;
      }
      clean = false;
      m_problem = Failure::REJECTED;
      Notify(Fill(Text(62757), BrandName(config.brand),
                  Fill(Word(54795, "anamorphic {0}"), AnamorphicWord(anamorphic))));
    }
  }
  session->Close();
  m_failures = 0;
  m_retryAt = 0.0;
  if (clean)
  {
    m_problem = Failure::NONE;
    m_noticeGiven = false;
  }
}

void CProjectorControl::Failed(
    const Config& config, const Result& result, bool playing, const char* doing, bool settling)
{
  if (result.failure == Failure::STOPPED)
    return;
  m_problem = result.failure;
  // Hades: the output changed a moment ago, and the projector may still be locking onto it: asked
  // again soon, with no notice and no failure counted (QuietRetry()); said as before once the output
  // has settled
  if (QuietRetry(result.failure, settling))
  {
    m_retryAt = Now() + SETTLE_RETRY_SECONDS;
    CLog::Log(
        LOGINFO,
        "Projector: {}: {}{}{}; the output changed {:.0f} s ago and the projector may still be "
        "locking onto it: asked again in {:.0f} s",
        doing, FailureName(result.failure), result.detail.empty() ? "" : ": ", result.detail,
        m_signal.SinceChange(Now()), SETTLE_RETRY_SECONDS);
    return;
  }
  const std::string name = BrandName(config.brand);
  std::string notice;
  switch (result.failure)
  {
    case Failure::PASSWORD_REFUSED:
    case Failure::PASSWORD_NEEDED:
    case Failure::ADDRESS:
      // (nothing more is tried until the settings change, or a test of the connection works)
      m_blocked = true;
      CLog::Log(LOGWARNING, "Projector: {}: {}{}{}; nothing more is sent until its settings change",
                doing, FailureName(result.failure), result.detail.empty() ? "" : ": ",
                result.detail);
      Notify(result.failure == Failure::PASSWORD_NEEDED ? Fill(Text(62755), name)
             : result.failure == Failure::ADDRESS       ? Text(62759)
                                                        : Fill(Text(62754), name));
      return;
    case Failure::BUSY:
      notice = Fill(Text(62756), name);
      break;
    case Failure::PROTOCOL:
      notice = Fill(Text(62762), name, result.detail);
      break;
    case Failure::NO_ANSWER:
      notice = Fill(Text(62769), name);
      break;
    default:
      notice = Fill(Text(62753), name, config.address);
      break;
  }
  m_failures++;
  m_retryAt = Now() + RetryAfter(m_failures);
  CLog::Log(LOGWARNING, "Projector: {}: {}{}{}; asked again in {:.0f} s", doing,
            FailureName(result.failure), result.detail.empty() ? "" : ": ", result.detail,
            RetryAfter(m_failures));
  if (playing && !m_noticeGiven)
  {
    m_noticeGiven = true;
    Notify(notice);
  }
}

void CProjectorControl::Notify(const std::string& text)
{
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Warning, Text(62750), text, 8000);
}

void CProjectorControl::Publish()
{
  Status status;
  status.brand = m_config.brand;
  status.lens = m_config.lens;
  status.memory = m_sentMemory;
  status.anamorphic = m_sentAnamorphic >= 0 ? m_sentAnamorphic : NO_ANAMORPHIC;
  status.signal = m_sentSignal;
  status.code = m_sentCode;
  status.problem = m_blocked || m_failures > 0 ? m_problem : Failure::NONE;
  status.off = m_off;
  status.blockedAddress = m_addressSaid;
  std::lock_guard lock(g_statusLock);
  g_status = status;
}

bool CProjectorControl::OnSettingChanging(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting || setting->GetId() != CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS)
    return true;
  const auto text = std::static_pointer_cast<const CSettingString>(setting);
  const std::string value = Trimmed(text->GetValue());
  if (value.empty())
    return true;
  const Address address = ReadAddress(value);
  if (!address.valid)
  {
    KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{Text(62750)}, CVariant{Text(62759)});
    return false;
  }
  if (address.home)
    return true;
  // an address outside the home networks: only once the user says so
  if (KODI::MESSAGING::HELPERS::ShowYesNoDialogText(CVariant{Text(62750)},
                                                    CVariant{Fill(Text(62760), value)}) !=
      KODI::MESSAGING::HELPERS::DialogResponse::CHOICE_YES)
    return false;
  std::lock_guard lock(m_confirmLock);
  m_confirming = value;
  return true;
}

void CProjectorControl::OnSettingChanged(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting)
    return;
  const auto settings = SettingsNow();
  if (!settings)
    return;
  const std::string& id = setting->GetId();
  if (id == CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS)
  {
    const std::string value =
        Trimmed(settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS));
    std::string confirmed;
    {
      std::lock_guard lock(m_confirmLock);
      if (m_confirming == value)
        confirmed = value;
      m_confirming.clear();
    }
    // (an address of a home network needs no confirmation: one kept from before goes)
    settings->SetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORCONFIRMED, confirmed);
  }
  else if (id == CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOR)
  {
    // the modes and memories of another protocol are other numbers: those that it does not have
    // go back to their defaults
    const Brand brand = BrandSet();
    for (const Signal kind : KINDS)
    {
      const int code = settings->GetInt(ModeSetting(kind));
      if (code >= 0 && !ModeNameOf(brand, code))
        settings->SetInt(ModeSetting(kind), -1);
    }
    const int memories = MemoriesOf(brand);
    if (memories > 0)
    {
      if (settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSNARROW) > memories)
        settings->SetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSNARROW, 1);
      if (settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDE) > memories)
        settings->SetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDE, 2);
      if (settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDEST) > memories)
        settings->SetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORLENSWIDEST, 0);
    }
  }
  m_wake.Set();
}

void CProjectorControl::OnSettingAction(const std::shared_ptr<const CSetting>& setting)
{
  if (!setting || setting->GetId() != CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORTEST)
    return;
  // the test runs on the thread of the control, which is the only one that talks to the projector
  // (a JVC takes one connection at a time). The thread may be waiting for a lens that moves (up to a
  // minute): the settings wait for the test with a progress that the user can cancel, and for
  // TestWaitMs() at most; a test that is not waited for any more is taken back, or stopped
  const unsigned int number = ++m_testNumber;
  m_testStop = false;
  m_testDone.Reset();
  m_testAsked = number;
  m_wake.Set();
  const int limitMs = TestWaitMs(Timeouts());
  const auto start = std::chrono::steady_clock::now();
  auto* progress = CServiceBroker::GetGUI()->GetWindowManager().GetWindow<CGUIDialogProgress>(
      WINDOW_DIALOG_PROGRESS);
  if (progress)
  {
    progress->SetHeading(CVariant{Text(62750)});
    progress->SetText(CVariant{Text(62770)});
    progress->SetCanCancel(true);
    progress->ShowProgressBar(true);
    progress->SetPercentage(0);
    progress->Open();
  }
  std::string text;
  bool done = false;
  bool cancelled = false;
  for (;;)
  {
    if (m_testDone.Wait(100ms))
    {
      std::lock_guard lock(m_testLock);
      if (m_testDoneNumber == number)
      {
        text = m_testText;
        done = true;
        break;
      }
    }
    const auto elapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                               std::chrono::steady_clock::now() - start)
                               .count();
    if (progress)
    {
      progress->SetPercentage(static_cast<int>(std::min<int64_t>(100, elapsedMs * 100 / limitMs)));
      progress->Progress();
      if (progress->IsCanceled())
      {
        cancelled = true;
        break;
      }
    }
    if (elapsedMs >= limitMs)
      break;
  }
  if (progress)
    progress->Close();
  if (!done)
  {
    unsigned int asked = number;
    const bool takenBack = m_testAsked.compare_exchange_strong(asked, 0);
    m_testStop = true;
    CLog::Log(LOGINFO, "Projector: test of the connection {} ({})",
              cancelled ? "cancelled by the user" : "not answered in time",
              takenBack ? "not begun" : "stopped");
    if (cancelled)
      return;
    text = Fill(Text(62771), BrandName(BrandSet()), std::to_string(limitMs / 1000));
  }
  KODI::MESSAGING::HELPERS::ShowOKDialogText(CVariant{Text(62750)}, CVariant{text});
}

namespace
{
void Modes(IntegerSettingOptions& list, int& current, bool asSdr)
{
  // (Hades: the menus and SDR in a wide gamut: "As for SDR video" first, their default)
  if (asSdr)
    list.emplace_back(Text(62745), AS_SDR_VIDEO);
  list.emplace_back(Text(62738), -1);
  bool found = current == -1 || (asSdr && current == AS_SDR_VIDEO);
  for (const auto& mode : ModesOf(BrandSet()))
  {
    list.emplace_back(mode.name, mode.code);
    found = found || mode.code == current;
  }
  if (!found)
    current = asSdr ? AS_SDR_VIDEO : -1;
}
} // namespace

void CProjectorControl::ModesFiller(const std::shared_ptr<const CSetting>& setting,
                                    IntegerSettingOptions& list,
                                    int& current)
{
  Modes(list, current, false);
}

void CProjectorControl::ModesOrSdrFiller(const std::shared_ptr<const CSetting>& setting,
                                         IntegerSettingOptions& list,
                                         int& current)
{
  Modes(list, current, true);
}

namespace
{
void Memories(IntegerSettingOptions& list, int& current, bool none)
{
  const Brand brand = BrandSet();
  const int count = brand == Brand::NONE ? 10 : MemoriesOf(brand);
  bool found = false;
  if (none)
  {
    list.emplace_back(Text(62740), 0);
    found = current == 0;
  }
  for (int memory = 1; memory <= count; memory++)
  {
    std::string label = Fill(Text(62739), std::to_string(memory));
    const char* own = MemoryOwnName(brand, memory);
    if (*own)
      label += StringUtils::Format(" ({})", own);
    list.emplace_back(label, memory);
    found = found || memory == current;
  }
  if (!found && !list.empty())
    current = list.front().value;
}
} // namespace

void CProjectorControl::MemoriesFiller(const std::shared_ptr<const CSetting>& setting,
                                       IntegerSettingOptions& list,
                                       int& current)
{
  Memories(list, current, false);
}

void CProjectorControl::MemoriesOrNoneFiller(const std::shared_ptr<const CSetting>& setting,
                                             IntegerSettingOptions& list,
                                             int& current)
{
  Memories(list, current, true);
}

void CProjectorControl::AnamorphicFiller(const std::shared_ptr<const CSetting>& setting,
                                         IntegerSettingOptions& list,
                                         int& current)
{
  // (the names the projector shows: Off, and A to D as its menu names them)
  list.emplace_back(Text(62738), NO_ANAMORPHIC);
  list.emplace_back(Text(62703), 0);
  const int count = AnamorphicModesOf(Brand::JVC);
  for (int value = 1; value < count; value++)
    list.emplace_back(AnamorphicName(value), value);
  if (current < NO_ANAMORPHIC || current >= count)
    current = NO_ANAMORPHIC;
}

std::string PlayerInfoText()
{
  Status status;
  {
    std::lock_guard lock(g_statusLock);
    status = g_status;
  }
  if (status.brand == Brand::NONE)
    return "";
  std::vector<std::string> parts;
  if (status.blockedAddress)
    parts.push_back(Word(54793, "nothing sent: the address is not allowed"));
  else if (status.off)
    parts.push_back(Word(54789, "off or warming up"));
  else
    switch (status.problem)
    {
      case Failure::NONE:
        break;
      case Failure::PASSWORD_REFUSED:
        parts.push_back(Word(54787, "password refused"));
        break;
      case Failure::PASSWORD_NEEDED:
        parts.push_back(Word(54788, "asks for a password"));
        break;
      case Failure::BUSY:
        parts.push_back(Word(54791, "busy with another connection"));
        break;
      case Failure::REJECTED:
        parts.push_back(Word(54792, "refused a command"));
        break;
      default:
        parts.push_back(Word(54786, "not answering"));
        break;
    }
  // (what stands in the way is what the row says then; otherwise what was selected)
  if (!parts.empty())
    return std::string(BrandName(status.brand)) + ": " + parts.front();
  // (Hades: the anamorphic mode of a JVC, where one was sent: A to D with the memory, "memory 2 + A", in
  // the two lines of the row; alone where no memory was sent, Off included)
  const bool anamorphic = status.lens && status.anamorphic != NO_ANAMORPHIC;
  if (status.lens && status.memory > 0)
  {
    std::string memory = std::to_string(status.memory);
    if (anamorphic && status.anamorphic > 0)
      memory += " + " + AnamorphicWord(status.anamorphic);
    const Fed fed = Read();
    std::string how = Word(54784, "frame");
    if (fed.howKind == HowKind::LEVEL5)
      how = Word(54782, "level 5");
    else if (fed.howKind == HowKind::MEASURED)
      how = Word(54783, "measured");
    if (fed.shape.valid && fed.pictureAge < 2.0)
      parts.push_back(Fill(Word(54781, "memory {0} for {1}:1 ({2})"), memory,
                           StringUtils::Format("{:.2f}", fed.shape.ratio), how));
    else
      parts.push_back(Fill(Word(54794, "memory {0}"), memory));
  }
  else if (anamorphic)
    parts.push_back(Fill(Word(54795, "anamorphic {0}"), AnamorphicWord(status.anamorphic)));
  if (status.code >= 0)
  {
    // (the name of the mode without what the list of the settings adds in brackets)
    const char* name = ModeNameOf(status.brand, status.code);
    std::string shown = name ? name : "?";
    if (const size_t at = shown.find(" ("); at != std::string::npos)
      shown.erase(at);
    parts.push_back(Fill(Word(54785, "mode {0}"), shown));
  }
  if (parts.empty())
    parts.push_back(Word(54790, "nothing sent yet"));
  std::string text = std::string(BrandName(status.brand)) + ": ";
  for (size_t i = 0; i < parts.size(); i++)
    text += (i ? ", " : "") + parts[i];
  return text;
}

} // namespace PROJECTOR
