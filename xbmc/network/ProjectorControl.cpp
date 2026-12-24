/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "ProjectorControl.h"

#include "ProjectorDialog.h"
#include "ProjectorFeed.h"
#include "ServiceBroker.h"
#include "application/ApplicationComponents.h"
#include "application/ApplicationPlayer.h"
#include "dialogs/GUIDialogKaiToast.h"
#include "dialogs/GUIDialogProgress.h"
#include "filesystem/File.h"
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
#include <charconv>
#include <chrono>
#include <cstdio>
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
  std::string stereo; //!< Hades: what it was switched to
  Failure problem = Failure::NONE;
  bool off = false;
  bool blockedAddress = false;
};
std::mutex g_statusLock;
Status g_status;

// Hades: the control, for what is asked of it from other threads; never held while the projector is talked to
std::mutex g_controlLock;
CProjectorControl* g_control = nullptr;

//! ms of the steady clock, as CSession::EndBy() takes them
int64_t SteadyMs()
{
  return std::chrono::duration_cast<std::chrono::milliseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

//! this start of the system; "" where the kernel does not say
std::string BootId()
{
  std::string id;
  if (std::FILE* file = std::fopen("/proc/sys/kernel/random/boot_id", "re"))
  {
    char text[64] = {};
    if (std::fgets(text, sizeof(text), file))
      id = Trimmed(text);
    std::fclose(file);
  }
  return id;
}

constexpr const char* MEMORY_FILE = "special://masterprofile/hades-projector.txt";

// Hades: by hand, a JVC takes the next command as soon as it has acknowledged the one before (3.8 of its documents), and
// an Epson after its colon: no second between two steps of the lens
constexpr Timeouts BY_HAND{3000, 5000, 10000, 60000, 150};
//! ... and while the PC waits to go off
constexpr Timeouts GOING{2000, 2000, 2000, 2000, 100};
constexpr int GOING_MS = 6000;
//! ... and to give a projector its 2D back as Kodi ends
constexpr int BACK_MS = 4000;
//! ... and one that is off or does not answer then is asked again this often
constexpr double BACK_SECONDS = 30.0;
//! ... and the question whether to turn it off, at most, with what the PC waits for all of it
constexpr int64_t HELD_MS = 40000;
} // namespace

CProjectorControl::CProjectorControl() : CThread("ProjectorControl")
{
  if (const auto settings = SettingsNow())
    settings->GetSettingsManager()->RegisterCallback(
        this, {CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOR,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORADDRESS,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORTEST,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTOROSD,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORCONTROLS,
               CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORKINDS});
  Create();
  std::lock_guard lock(g_controlLock);
  g_control = this;
}

CProjectorControl::~CProjectorControl()
{
  {
    std::lock_guard lock(g_controlLock);
    g_control = nullptr;
  }
  if (const auto settings = SettingsNow())
    settings->GetSettingsManager()->UnregisterCallback(this);
  m_bStop = true;
  m_stopTalk = true;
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
  // (Hades: what else goes with each kind, and the projector with the PC)
  config.kindsText = settings->GetString(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORKINDS);
  if (!config.kindsText.empty())
    config.kinds = ReadKinds(config.kindsText);
  config.stereo = config.brand == Brand::JVC && settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORSTEREO);
  if (CanSwitch(config.brand))
  {
    config.powerOn = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORPOWERON);
    config.powerOff = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORPOWEROFF);
    config.hours = settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORHOURS);
    config.hoursLimit = settings->GetInt(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORHOURSLIMIT);
  }
  return config;
}

bool CProjectorControl::Allowed(const Config& config)
{
  const Address address = ReadAddress(config.address);
  return config.brand != Brand::NONE && address.valid &&
         (address.home || config.address == config.confirmed);
}

void CProjectorControl::Process()
{
  while (!m_bStop)
  {
    // Hades: while the control is off, nothing until a setting of the control or the test wakes it
    // (OnSettingChanged(), OnSettingAction()); while it is on, as often as the picture is followed (and
    // while the player controls are always kept in a band: whether a video plays)
    // (Hades: and sooner while somebody looks at the projector, or asks something of it)
    int ms = ControlWaitMs(!m_configRead || m_config.Active() || m_testAsked != 0);
    if (const int panel = m_panel->WaitMs(Now()); ms > 0 && panel > 0)
      ms = std::min(ms, panel);
    if (ms < 0)
      m_wake.Wait();
    else
      m_wake.Wait(std::chrono::milliseconds(ms));
    if (m_bStop)
      break;
    // (Hades: the PC goes, and waits for the projector to be told: before anything else)
    if (const int message = m_goes.exchange(0))
    {
      m_stopTalk = false;
      // (Kodi went between the two: it stops this too)
      if (m_bStop)
        break;
      TurnOff(message);
      continue;
    }
    if (m_askedFor && (m_answer != 0 || Now() >= m_askUntil))
    {
      Goes(m_askedFor);
      continue;
    }
    Tick();
    WriteDiary();
  }
  if (m_configRead)
    GiveStereoBack(m_config);
  EndTalk();
  WriteDiary(true);
}

void CProjectorControl::WriteDiary(bool all)
{
  for (const std::string& line : m_panel->Diary(Now(), all))
    CLog::Log(LOGINFO, "Projector: {} {}: {}", BrandName(m_config.brand), m_config.address, line);
}

int CProjectorControl::LevelOf(const std::string& trouble, int level)
{
  const bool again = trouble == m_saidTrouble;
  m_saidTrouble = trouble;
  return again ? LOGDEBUG : level;
}

std::unique_ptr<CSession> CProjectorControl::MakeSession(const Config& config,
                                                         const std::atomic<bool>* stop,
                                                         const Timeouts& timeouts,
                                                         Written written)
{
  const std::string prefix =
      StringUtils::Format("Projector: {} {}: ", BrandName(config.brand), config.address);
  auto session = std::make_unique<CSession>(
      config.brand, config.address, DefaultPort(config.brand), config.password,
      [](const std::string& data)
      { return KODI::UTILITY::CDigest::Calculate(KODI::UTILITY::CDigest::Type::SHA256, data); },
      [prefix, written](Line kind, const std::string& line)
      {
        const Written least = kind == Line::CHANGE ? Written::CHANGES
                              : kind == Line::LINK ? Written::LINK
                                                   : Written::ALL;
        CLog::Log(written >= least ? LOGINFO : LOGDEBUG, "{}{}", prefix, line);
      },
      stop ? stop : &m_stopTalk, timeouts);
  session->PreferHashedPassword(m_hashed);
  return session;
}

void CProjectorControl::Tick()
{
  const Config config = ReadConfig();
  if (!m_configRead || !config.SameLink(m_config))
  {
    if (m_configRead)
      GiveStereoBack(m_config);
    // another projector, address or password: everything is asked again
    m_stereo = {};
    m_stereoShown.clear();
    m_canStereo = CanStereo::UNKNOWN;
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
    m_saidTrouble.clear();
    m_hashed = false;
    m_model.clear();
    m_problem = Failure::NONE;
    m_off = false;
    m_lens.Reset();
    m_signal.Reset();
    // (Hades: and what is known of it by who looks at it)
    m_extras.clear();
    m_refusedExtras.clear();
    EndTalk();
    m_panelRetryAt = 0.0;
    m_allowed = Allowed(config);
    m_panel->Reset(m_allowed ? config.brand : Brand::NONE);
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
    // (Hades: or something else that goes with it)
    if (config.kindsText != m_config.kindsText)
    {
      m_refusedExtras.clear();
      for (const auto& extra : config.kinds[index])
      {
        const Extras& before = m_config.kinds[index];
        if (std::ranges::find(before, extra) == before.end())
          m_extras.push_back(extra);
      }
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

  // (Hades: a JVC serves one connection at a time: the test waits a moment after another talk)
  if (m_testAsked != 0)
    EndTalk();
  const unsigned int testAsked = Now() >= m_talkAfter ? m_testAsked.exchange(0) : 0;
  const Address address = ReadAddress(config.address);
  const bool allowed = Allowed(config);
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

  // (Hades: with the PC, where the user wants it)
  if (!m_memoryRead)
    ReadMemory();
  if (m_woke.exchange(false))
  {
    // (the connection of before did not outlive the sleep)
    EndTalk();
    m_panelRetryAt = 0.0;
    m_failures = 0;
    m_retryAt = 0.0;
    if (config.powerOn)
      m_turnOnUntil = Now() + TURN_ON_SECONDS;
  }
  if (config.powerOn && Now() < m_turnOnUntil && Now() >= m_turnOnAt && Now() >= m_talkAfter && !m_blocked)
    TurnOn(config);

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
  // (Hades: or something else of their own: ReadKinds())
  const auto own = [&config](Signal kind)
  {
    return config.modes[static_cast<int>(kind)] != AS_SDR_VIDEO ||
           !config.kinds[static_cast<size_t>(kind)].empty();
  };
  const Signal kind = KindOf(fed.signalAge < 2.0 ? fed.signal : Signal::NONE, playing,
                             fed.gamutAge < 2.0 ? fed.gamut : 0,
                             own(Signal::MENUS), own(Signal::SDR_BT2020), own(Signal::SDR_P3));
  // (Hades: and the mode of the output: a change of it starts the wait again)
  const Signal taken = m_signal.Update(now, kind, fed.mode);
  if (taken != Signal::NONE)
  {
    m_modeSignal = taken;
    m_modeCode = config.modes[static_cast<int>(taken)];
    // (Hades: a kind that has only something else of its own has the picture mode of SDR video)
    if (m_modeCode == AS_SDR_VIDEO)
      m_modeCode = config.modes[static_cast<int>(Signal::SDR)];
    m_extras = config.kinds[static_cast<size_t>(taken)];
    m_extrasLast = false;
    m_panel->Changed();
    const char* name = m_modeCode >= 0 ? ModeNameOf(config.brand, m_modeCode) : nullptr;
    CLog::Log(LOGINFO, "Projector: the signal is {}: picture mode {}", SignalName(taken),
              name ? name : "left as it is");
  }

  // (Hades: a 3D picture that the display is told nothing of)
  if (m_stereo.Update(now, fed.signalAge < 2.0, config.stereo && playing ? fed.untold : UntoldStereo::NONE, fed.mode) &&
      m_stereo.Taken() != UntoldStereo::NONE)
    CLog::Log(LOGINFO, "Projector: a 3D picture that it is told nothing of: {}{}", StereoName(m_stereo.Taken()),
              m_canStereo == CanStereo::NO ? ": it cannot be switched to it from here" : "");
  if (m_stereo.Taken() != UntoldStereo::NONE && m_canStereo == CanStereo::NO)
    m_stereo.Done();
  const bool stereoDue =
      m_stereo.Due(now, !StereoToGiveBack(config).empty(),
                   m_stereoAsked && config.stereo && m_canStereo == CanStereo::UNKNOWN);

  const bool lensWaits = config.lens && lens.memory > 0 && lens.memory != m_sentMemory;
  const bool lensDue = lensWaits && now >= m_lensQuietUntil;
  // (Hades: the anamorphic mode after its lens memory, which recalls one of its own: not before it)
  const bool anamorphicDue = config.lens && lens.anamorphic != NO_ANAMORPHIC &&
                             lens.anamorphic != m_sentAnamorphic && (!lensWaits || lensDue);
  const bool modeDue = m_modeSignal != Signal::NONE && m_modeCode >= 0 &&
                       !(m_modeSignal == m_sentSignal && m_modeCode == m_sentCode);
  // (Hades: and not before the least time after the last talk, TalkGapSeconds())
  if ((lensDue || anamorphicDue || modeDue || stereoDue || !m_extras.empty()) && !m_blocked && now >= m_retryAt)
  {
    // (Hades: what the film needs before what somebody looks at: a JVC serves one connection at a time)
    EndTalk();
    if (now >= m_talkAfter)
      Send(config, playing, lensDue ? lens.memory : 0,
           anamorphicDue ? lens.anamorphic : NO_ANAMORPHIC, modeDue ? m_modeSignal : Signal::NONE,
           modeDue ? m_modeCode : -1, stereoDue);
  }
  else
  {
    Talk(config);
    if (config.hours && !playing && !m_talk && !m_blocked && now >= m_talkAfter)
      CountHours(config);
  }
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
  auto session = MakeSession(config, &m_testStop, {}, Written::ALL);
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

void CProjectorControl::Send(const Config& config,
                             bool playing,
                             int memory,
                             int anamorphic,
                             Signal signal,
                             int mode,
                             bool stereo)
{
  // Hades: the next talk not before TalkGapSeconds() after this one has ended (its session closed)
  const TalkEnd end(*this);
  // Hades: begun while the output settles (CSignalFollow::Settling()): what fails is asked again soon
  // and quietly (QuietRetry(), CommandRefused())
  const bool settling = m_signal.Settling(Now());
  auto session = MakeSession(config, nullptr, {}, m_saidTrouble.empty() ? Written::LINK : Written::CHANGES);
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
  m_panel->Learn(power, m_model);
  if (power != Power::ON)
  {
    session->Close();
    m_off = true;
    m_failures++;
    // (Hades: one that is still in 3D, and is turned on again: before the menus have to be read in it)
    const double after =
        StereoToGiveBack(config).empty() ? RetryAfter(m_failures) : std::min(RetryAfter(m_failures), BACK_SECONDS);
    m_retryAt = Now() + after;
    if (m_canStereo == CanStereo::UNKNOWN)
      m_stereoAsked = false;
    CLog::Log(LevelOf(PowerName(power), LOGINFO), "Projector: it is {}: nothing sent; asked again in {:.0f} s",
              PowerName(power), after);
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
  // (Hades: 3D first: some picture modes of a JVC are only for it)
  if (stereo && !SendStereo(config, *session, playing, settling, clean))
    return;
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
    m_panel->Changed();
  }
  if (!m_extras.empty() && !m_extrasLast && !SendExtras(config, *session, playing, settling, clean))
    return;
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
  if (!m_extras.empty() && !SendExtras(config, *session, playing, settling, clean))
    return;
  session->Close();
  m_failures = 0;
  m_retryAt = 0.0;
  m_saidTrouble.clear();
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
        LevelOf(std::string(doing) + FailureName(result.failure), LOGINFO),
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
  CLog::Log(LevelOf(std::string(doing) + FailureName(result.failure), LOGWARNING),
            "Projector: {}: {}{}{}; asked again in {:.0f} s", doing, FailureName(result.failure),
            result.detail.empty() ? "" : ": ", result.detail, RetryAfter(m_failures));
  if (playing && !m_noticeGiven)
  {
    m_noticeGiven = true;
    Notify(notice);
  }
}

Result CProjectorControl::KnowModel(CSession& session)
{
  if (m_config.brand != Brand::JVC || !m_model.empty())
    return {};
  return session.GetModel(m_model);
}

bool CProjectorControl::SendExtras(
    const Config& config, CSession& session, bool playing, bool settling, bool& clean)
{
  Result result = KnowModel(session);
  if (result.Ok())
    m_panel->Learn(Power::ON, m_model);
  const uint16_t model = ModelOf(config.brand, m_model);
  while (result.Ok() && !m_extras.empty())
  {
    const auto [item, value] = m_extras.front();
    const Row* row = RowOf(item, model);
    if (!row || !Takes(*row, model, value))
    {
      // (kept for another projector, or another model: not this one's)
      CLog::Log(LOGINFO, "Projector: {}={}: the {} has no such thing: not sent", IdOf(item), value,
                m_model.empty() ? BrandName(config.brand) : m_model);
      m_extras.erase(m_extras.begin());
      continue;
    }
    // (one that it did not take with this kind of film costs a wait of seconds each time, before the lens moves)
    const std::tuple refusal{m_signal.Taken(), item, value};
    if (m_refusedExtras.contains(refusal))
    {
      CLog::Log(LOGINFO, "Projector: {}={}: it did not take it before: not sent", IdOf(item), value);
      m_extras.erase(m_extras.begin());
      continue;
    }
    result = session.SetItem(*row, value);
    CLog::Log(LOGINFO, "Projector: {}={} for {}: {}{}{}", IdOf(item), value, SignalName(m_signal.Taken()),
              FailureName(result.failure), result.detail.empty() ? "" : ": ", result.detail);
    if (!result.Ok())
    {
      if (!CommandRefused(result.failure, settling))
      {
        // (it may still be locking onto the signal, or not have that value: the lens does not wait for the next try)
        m_extrasLast = true;
        break;
      }
      clean = false;
      m_problem = Failure::REJECTED;
      m_refusedExtras.insert(refusal);
      const Value* named = ValueOf(*row, model, value);
      Notify(Fill(Text(62757), BrandName(config.brand),
                  ItemText(item) + ": " + (named ? ValueText(*named) : value)));
      result = {};
    }
    m_extras.erase(m_extras.begin());
    // (a silence ends the talk, as what comes after it could be the answer to this: the rest in another one)
    if (!session.IsOpen())
      return false;
  }
  if (result.Ok())
    return true;
  session.Close();
  Failed(config, result, playing, "selecting what goes with the kind of film", settling);
  return false;
}

// ----------------------------------------------------- Hades: the projector switched to 3D (ProjectorStereo.h)

std::string CProjectorControl::StereoToGiveBack(const Config& config)
{
  std::unique_lock lock(m_memoryLock);
  return m_memory.stereo.address == config.address && config.brand == Brand::JVC ? m_memory.stereo.value : "";
}

Result CProjectorControl::TurnStereo(const Config& config, CSession& session, std::string_view wanted, bool& has)
{
  has = false;
  Result result = KnowModel(session);
  if (!result.Ok())
    return result;
  const uint16_t model = ModelOf(config.brand, m_model);
  const Row* row = RowOf(Item::STEREO, model);
  if (!row)
    return {Failure::NOT_AVAILABLE, "its maker publishes no command for it"};
  for (bool sent = false;; sent = true)
  {
    std::string value;
    result = session.GetItem(*row, value, GOING.answerMs);
    if (!result.Ok())
      return result;
    if (!Takes(*row, model, value))
      return {Failure::PROTOCOL, "IS3D: " + Printable(value)};
    const StereoStep step = NextStereoStep(wanted, value, StereoToGiveBack(config));
    // (written before anything is sent: if the PC lost its power now, the next start gives it back)
    {
      std::unique_lock lock(m_memoryLock);
      const StereoHad had{step.had, step.had.empty() ? "" : config.address};
      // (what another projector had is that one's)
      if (had != m_memory.stereo && (had.Any() || m_memory.stereo.address == config.address))
      {
        m_memory.stereo = had;
        WriteMemory();
      }
    }
    has = step.send.empty();
    if (has || sent)
    {
      const Value* named = ValueOf(*row, model, value);
      CLog::Log(LOGINFO, "Projector: 3D: it has {}{}", named ? named->name : value,
                has ? "" : ", although it took the command");
      m_stereoShown = ForcedStereo(value) && named ? named->name : "";
      return result;
    }
    result = session.SetItem(*row, step.send);
    CLog::Log(LOGINFO, "Projector: 3D={} (it had {}): {}{}{}", step.send, value, FailureName(result.failure),
              result.detail.empty() ? "" : ": ", result.detail);
    if (!result.Ok())
      return result;
  }
}

bool CProjectorControl::SendStereo(
    const Config& config, CSession& session, bool playing, bool settling, bool& clean)
{
  const std::string_view wanted = StereoCode(m_stereo.Taken());
  bool has = false;
  const Result result = TurnStereo(config, session, wanted, has);
  m_stereoAsked = false;
  if (result.Ok())
  {
    m_canStereo = CanStereo::YES;
    if (has)
    {
      m_stereo.Done();
      return true;
    }
    if (m_stereo.Again(Now()))
      return true;
  }
  else if (result.failure == Failure::NOT_AVAILABLE)
  {
    CLog::Log(LOGINFO, "Projector: 3D: the {} cannot be switched from here: {}",
              m_model.empty() ? BrandName(config.brand) : m_model, result.detail);
    m_canStereo = CanStereo::NO;
    m_stereo.Done();
    return true;
  }
  else if (result.failure == Failure::NO_ANSWER && settling)
  {
    // (asked again in a moment; what else the film needs does not wait for it)
    m_stereo.Later(Now() + SETTLE_RETRY_SECONDS);
    return session.IsOpen();
  }
  else if (!CommandRefused(result.failure, settling))
  {
    session.Close();
    Failed(config, result, playing, "switching it to 3D", settling);
    return false;
  }
  // (it does not take it, or takes it and does not do it)
  m_panel->Changed();
  if (wanted.empty())
    m_stereo.Later(Now() + BACK_SECONDS);
  else
  {
    if (m_canStereo == CanStereo::UNKNOWN)
      m_canStereo = CanStereo::NO;
    m_stereo.Done();
    clean = false;
    m_problem = Failure::REJECTED;
    Notify(Fill(Text(62757), BrandName(config.brand),
                ItemText(Item::STEREO) + ": " + std::string(StereoName(m_stereo.Taken()))));
  }
  return session.IsOpen();
}

void CProjectorControl::WaitForTurn()
{
  while (Now() < m_talkAfter)
    std::this_thread::sleep_for(50ms);
}

void CProjectorControl::GiveStereoBack(const Config& config)
{
  if (StereoToGiveBack(config).empty() || !Allowed(config) || m_blocked)
    return;
  EndTalk();
  WaitForTurn();
  static const std::atomic<bool> never{false};
  const TalkEnd end(*this);
  auto session = MakeSession(config, &never, GOING, Written::CHANGES);
  session->EndBy(SteadyMs() + BACK_MS);
  Result result = session->Open();
  Power power = Power::UNKNOWN;
  if (result.Ok())
    result = session->GetPower(power);
  bool has = false;
  if (result.Ok() && power == Power::ON)
    result = TurnStereo(config, *session, "", has);
  session->Close();
  if (!has)
    CLog::Log(LOGWARNING, "Projector: 3D: what it had could not be given back ({}): the next time that it answers",
              result.Ok() ? PowerName(power) : FailureName(result.failure));
}

CanStereo CProjectorControl::AskStereo()
{
  const CanStereo can = m_allowed ? m_canStereo.load() : CanStereo::NO;
  if (can == CanStereo::UNKNOWN && !m_stereoAsked.exchange(true))
    m_wake.Set();
  return can;
}

// ------------------------------------------------------------ Hades: the projector's own controls, by hand

void CProjectorControl::EndTalk()
{
  if (!m_talk)
    return;
  m_talk->Close();
  m_talk.reset();
  m_talkAfter = Now() + TalkGapSeconds();
}

void CProjectorControl::Talk(const Config& config)
{
  const double now = Now();
  if (!m_panel->Wants(now))
  {
    // (nobody looks any longer: the connection is for somebody else)
    if (m_talk && m_panel->WaitMs(now) < 0)
      EndTalk();
    return;
  }
  if (m_blocked)
  {
    m_panel->Unreachable({m_problem, ""}, now);
    return;
  }
  const bool first = !m_talk;
  if (first)
  {
    if (now < m_talkAfter || now < m_panelRetryAt)
      return;
    m_talk = MakeSession(config, nullptr, BY_HAND, Written::NOTHING);
    const Result result = m_talk->Open();
    if (!result.Ok())
    {
      EndTalk();
      if (result.failure == Failure::STOPPED)
        return;
      m_panelRetryAt = Now() + PANEL_RETRY_SECONDS;
      if (result.failure == Failure::PASSWORD_NEEDED || result.failure == Failure::PASSWORD_REFUSED)
      {
        // (nothing more is tried until the settings change, as with what the film needs)
        m_blocked = true;
        m_problem = result.failure;
      }
      m_panel->Unreachable(result, Now());
      return;
    }
    m_hashed = m_talk->UsedHashedPassword();
  }
  const double until = now + PANEL_TURN_SECONDS;
  const CPanel::Turned turned =
      m_panel->Turn(*m_talk, first, [this] { return Now(); }, [this, until] { return m_stopTalk || Now() >= until; });
  if (turned.power >= 0)
  {
    std::unique_lock lock(m_memoryLock);
    m_memory.mine = turned.power == 1;
    m_memory.restarts = false;
    WriteMemory();
    // (what the film needs is sent once it is on, not at the end of a long wait)
    m_failures = 0;
    m_retryAt = 0.0;
  }
  if (turned.result.Ok())
  {
    if (!m_talk->IsOpen())
      EndTalk();
    return;
  }
  // (a connection that was open for a while may just have ended: it is gone only if it does not answer to a new one)
  EndTalk();
  if (first && turned.result.failure != Failure::STOPPED)
  {
    m_panelRetryAt = Now() + PANEL_RETRY_SECONDS;
    m_panel->Unreachable(turned.result, Now());
  }
}

CProjectorControl::Seen CProjectorControl::Look()
{
  Seen seen;
  seen.allowed = m_allowed;
  {
    std::unique_lock lock(m_memoryLock);
    seen.mine = m_memory.mine;
  }
  m_panel->Watch(Now());
  seen.told = m_panel->Now(Now());
  m_wake.Set();
  return seen;
}

Outcome CProjectorControl::Request(const Ask& ask)
{
  const Outcome outcome = m_panel->Put(ask, Now());
  if (outcome == Outcome::WAITS)
    m_wake.Set();
  return outcome;
}

void CProjectorControl::UnlockLens(bool unlocked)
{
  m_panel->Unlock(unlocked, Now());
}

// ------------------------------------------------------------------------ Hades: the projector with the PC

void CProjectorControl::ReadMemory()
{
  std::unique_lock lock(m_memoryLock);
  m_memoryRead = true;
  m_hoursAt = Now() + 30.0;
  Memory memory;
  XFILE::CFile file;
  std::vector<uint8_t> read;
  if (XFILE::CFile::Exists(MEMORY_FILE) && file.LoadFile(CURL(MEMORY_FILE), read) > 0 && read.size() < 1000)
  {
    // ("1 <start> <mine> <restarts> <hours said> <limit> <stage>", and " <3D that it had> <whose>" while there is one)
    const std::vector<std::string> parts =
        StringUtils::Split(Trimmed(std::string(read.begin(), read.end())), " ");
    const auto number = [&parts](size_t at)
    {
      int value = 0;
      std::from_chars(parts[at].data(), parts[at].data() + parts[at].size(), value);
      return value;
    };
    if ((parts.size() == 7 || parts.size() == 9) && parts[0] == "1")
      memory = {parts[1], number(2) == 1, number(3) == 1, {number(4), number(5), number(6)}, {}};
    if (parts.size() == 9 && ReadAddress(parts[8]).valid && !StereoWord(parts[7]).empty())
      memory.stereo = {parts[7], parts[8]};
  }
  m_memory = memory;
  const std::string boot = BootId();
  if (boot.empty() || boot == m_memory.boot)
    return;
  // (the first time that Kodi runs since the PC was turned on. Who turned the projector on before is only known if the
  // PC was restarted from here)
  m_memory.mine = m_memory.mine && m_memory.restarts;
  m_memory.restarts = false;
  m_memory.boot = boot;
  WriteMemory();
  if (m_config.powerOn)
    m_turnOnUntil = Now() + TURN_ON_SECONDS;
}

void CProjectorControl::WriteMemory()
{
  const HoursSaid& hours = m_memory.hours;
  const std::string stereo = m_memory.stereo.Any() ? " " + m_memory.stereo.value + " " + m_memory.stereo.address : "";
  const std::string text = StringUtils::Format("1 {} {} {} {} {} {}{}\n", m_memory.boot.empty() ? "-" : m_memory.boot,
                                               m_memory.mine ? 1 : 0, m_memory.restarts ? 1 : 0, hours.hundreds,
                                               hours.limit, hours.stage, stereo);
  const std::string temporary = std::string(MEMORY_FILE) + ".new";
  XFILE::CFile file;
  bool written = file.OpenForWrite(temporary, true) &&
                 file.Write(text.data(), text.size()) == static_cast<ssize_t>(text.size());
  file.Close();
  written = written && XFILE::CFile::Rename(temporary, MEMORY_FILE);
  if (!written)
    CLog::Log(LOGWARNING, "Projector: {} could not be written", MEMORY_FILE);
}

void CProjectorControl::TurnOn(const Config& config)
{
  EndTalk();
  const TalkEnd end(*this);
  auto session = MakeSession(config, nullptr, GOING, Written::CHANGES);
  Result result = session->Open();
  Power power = Power::UNKNOWN;
  if (result.Ok())
    result = session->GetPower(power);
  if (result.Ok() && power == Power::STANDBY)
  {
    result = session->SetPower(true);
    if (result.Ok())
    {
      std::unique_lock lock(m_memoryLock);
      m_memory.mine = true;
      WriteMemory();
      // (what the film needs is sent once it is on, not at the end of a long wait)
      m_failures = 0;
      m_retryAt = 0.0;
    }
  }
  session->Close();
  if (result.failure == Failure::STOPPED)
    return;
  CLog::Log(LevelOf(std::string("with the PC") + PowerName(power) + FailureName(result.failure), LOGINFO),
            "Projector: with the PC: it is {}: {}{}{}", PowerName(power),
            result.Ok() ? (power == Power::STANDBY ? "turned on" : "left as it is") : FailureName(result.failure),
            result.detail.empty() ? "" : ": ", result.detail);
  // (the network may not be up yet; one that cools down can be turned on once it has)
  if (result.Ok() ? power == Power::COOLING
                  : result.failure == Failure::UNREACHABLE || result.failure == Failure::NO_ANSWER ||
                        result.failure == Failure::BUSY)
    m_turnOnAt = Now() + (power == Power::COOLING ? 10.0 : 3.0);
  else
  {
    m_turnOnUntil = 0.0;
    m_saidTrouble.clear();
  }
}

bool CProjectorControl::HoldPower(int message)
{
  const auto settings = SettingsNow();
  if (m_leaving == Leaving::TOLD || !settings || !m_allowed || !CanSwitch(BrandSet()) ||
      !settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORPOWEROFF))
  {
    m_leaving = Leaving::NO;
    return false;
  }
  if (m_leaving == Leaving::ASKED)
  {
    // (asked again meanwhile. The thread always comes to an end; if it did not, the PC is not held for ever)
    if (SteadyMs() - m_leavingSince < HELD_MS)
      return true;
    m_leaving = Leaving::NO;
    return false;
  }
  m_leaving = Leaving::ASKED;
  m_leavingSince = SteadyMs();
  m_answer = 0;
  // (a talk that waits for a lens that moves, or for a projector that does not answer, ends now)
  m_stopTalk = true;
  m_goes = message;
  m_wake.Set();
  return true;
}

void CProjectorControl::TurnOff(int message)
{
  EndTalk();
  // (a JVC lets the next one in a moment after the one before has gone)
  while (Now() < m_talkAfter && !m_stopTalk)
    m_wake.Wait(50ms);
  const Config config = ReadConfig();
  m_askedFor = 0;
  if (config.powerOff && Allowed(config))
  {
    const TalkEnd end(*this);
    auto session = MakeSession(config, nullptr, GOING);
    session->EndBy(SteadyMs() + GOING_MS);
    Result result = session->Open();
    Power power = Power::UNKNOWN;
    if (result.Ok())
      result = session->GetPower(power);
    bool mine;
    {
      std::unique_lock lock(m_memoryLock);
      mine = m_memory.mine;
    }
    // (3D first: one that is off answers nothing)
    if (bool has; result.Ok() && power == Power::ON && !StereoToGiveBack(config).empty())
    {
      TurnStereo(config, *session, "", has);
      if (!session->IsOpen())
      {
        m_talkAfter = Now() + TalkGapSeconds();
        WaitForTurn();
        session = MakeSession(config, nullptr, GOING);
        session->EndBy(SteadyMs() + GOING_MS / 2);
        result = session->Open();
      }
    }
    if (result.Ok() && power == Power::ON && (mine || m_answer == 1))
    {
      result = session->SetPower(false);
      if (result.Ok())
      {
        std::unique_lock lock(m_memoryLock);
        m_memory.mine = false;
        WriteMemory();
      }
      CLog::Log(LOGINFO, "Projector: the PC goes: turned off: {}{}{}", FailureName(result.failure),
                result.detail.empty() ? "" : ": ", result.detail);
    }
    else if (result.Ok() && power == Power::ON && m_answer == 0)
    {
      // (somebody else turned it on: they say so, or it stays on)
      session->Close();
      m_askedFor = message;
      m_askUntil = Now() + ASK_SECONDS + 2.0;
      static KODI::MESSAGING::ThreadMessageCallback question{
          [](void*)
          {
            CProjectorControl* control;
            {
              std::lock_guard lock(g_controlLock);
              control = g_control;
            }
            // (the control lives as long as this thread, the one of the interface, does not take it down)
            if (control)
              control->AskAtTheTv();
          },
          nullptr};
      CServiceBroker::GetAppMessenger()->PostMsg(TMSG_CALLBACK, -1, -1, &question);
      return;
    }
    else
      CLog::Log(LOGINFO, "Projector: the PC goes: it is {}: left as it is{}{}", PowerName(power),
                result.Ok() ? "" : ": ", result.Ok() ? "" : FailureName(result.failure));
  }
  m_leaving = Leaving::TOLD;
  CServiceBroker::GetAppMessenger()->PostMsg(static_cast<uint32_t>(message));
}

void CProjectorControl::AskAtTheTv()
{
  const bool yes =
      KODI::MESSAGING::HELPERS::ShowYesNoDialogText(CVariant{Text(62750)}, CVariant{Text(66415)}, CVariant{}, CVariant{},
                                                    ASK_SECONDS * 1000) ==
      KODI::MESSAGING::HELPERS::DialogResponse::CHOICE_YES;
  m_answer = yes ? 1 : -1;
  m_wake.Set();
}

void CProjectorControl::Goes(int message)
{
  m_askedFor = 0;
  if (m_answer == 1)
    return TurnOff(message);
  CLog::Log(LOGINFO, "Projector: the PC goes: Hades did not turn it on, and nobody said to turn it off: it stays on");
  m_leaving = Leaving::TOLD;
  CServiceBroker::GetAppMessenger()->PostMsg(static_cast<uint32_t>(message));
}

void CProjectorControl::Woke()
{
  m_woke = true;
  m_wake.Set();
}

void CProjectorControl::Restarts()
{
  std::unique_lock lock(m_memoryLock);
  if (!m_memoryRead || !m_memory.mine)
    return;
  m_memory.restarts = true;
  WriteMemory();
}

void CProjectorControl::CountHours(const Config& config)
{
  if (m_hoursAt < 0.0 || Now() < m_hoursAt)
    return;
  m_hoursAt = Now() + HOURS_EVERY_SECONDS;
  const TalkEnd end(*this);
  auto session = MakeSession(config, nullptr, GOING, Written::NOTHING);
  Result result = session->Open();
  Power power = Power::UNKNOWN;
  if (result.Ok())
    result = session->GetPower(power);
  std::string said;
  if (result.Ok() && power == Power::ON)
  {
    result = KnowModel(*session);
    if (result.Ok())
      if (const Row* row = RowOf(Item::HOURS, ModelOf(config.brand, m_model)))
        result = session->GetItem(*row, said, GOING.answerMs);
  }
  session->Close();
  const std::optional<int> hours = NumberOf(config.brand, said);
  if (!hours)
  {
    // (off, or busy: in a while)
    m_hoursAt = Now() + 600.0;
    return;
  }
  std::unique_lock lock(m_memoryLock);
  const HoursNotice notice = HoursToSay(*hours, config.hoursLimit, m_memory.hours);
  WriteMemory();
  CLog::Log(LOGINFO, "Projector: its light has {} h", *hours);
  if (notice == HoursNotice::NONE)
    return;
  const std::string text =
      Fill(Text(notice == HoursNotice::EVERY ? 66417 : notice == HoursNotice::NEAR ? 66418 : 66419),
           std::to_string(*hours), std::to_string(config.hoursLimit));
  CGUIDialogKaiToast::QueueNotification(CGUIDialogKaiToast::Info, Text(62750), text, 10000);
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
  status.stereo = m_stereoShown;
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
  if (setting && setting->GetId() == CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORCONTROLS)
    return ShowProjectorControls();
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
  if (!status.stereo.empty())
    parts.push_back("3D: " + status.stereo);
  if (parts.empty())
    parts.push_back(Word(54790, "nothing sent yet"));
  std::string text = std::string(BrandName(status.brand)) + ": ";
  for (size_t i = 0; i < parts.size(); i++)
    text += (i ? ", " : "") + parts[i];
  return text;
}

// ---------------------------------------------- Hades: the projector's own controls, from any thread

Look LookAtIt()
{
  Look look;
  std::lock_guard lock(g_controlLock);
  if (!g_control)
    return look;
  CProjectorControl::Seen seen = g_control->Look();
  look.brand = BrandSet();
  look.allowed = seen.allowed;
  look.mine = seen.mine;
  look.told = std::move(seen.told);
  // (chosen a moment ago: the thread has not seen it yet)
  if (look.told.brand != look.brand)
    look.told = {};
  return look;
}

Brand ChosenBrand()
{
  return BrandSet();
}

Outcome Request(const Ask& ask)
{
  std::lock_guard lock(g_controlLock);
  return g_control ? g_control->Request(ask) : Outcome::NOT_THAT;
}

void UnlockLens(bool unlocked)
{
  std::lock_guard lock(g_controlLock);
  if (g_control)
    g_control->UnlockLens(unlocked);
}

bool HoldPower(int message)
{
  std::lock_guard lock(g_controlLock);
  return g_control && g_control->HoldPower(message);
}

CanStereo CanSwitchToStereo()
{
  const auto settings = SettingsNow();
  if (BrandSet() != Brand::JVC || !settings->GetBool(CSettings::SETTING_VIDEOSCREEN_HADESPROJECTORSTEREO))
    return CanStereo::NO;
  std::lock_guard lock(g_controlLock);
  return g_control ? g_control->AskStereo() : CanStereo::NO;
}

void PcRestarts()
{
  std::lock_guard lock(g_controlLock);
  if (g_control)
    g_control->Restarts();
}

void PcWoke()
{
  std::lock_guard lock(g_controlLock);
  if (g_control)
    g_control->Woke();
}

} // namespace PROJECTOR
