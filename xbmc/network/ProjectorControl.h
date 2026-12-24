/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file
 * \brief Hades: network control of a home-cinema projector (System > Display, "Projector control
 *        over the network", off by default).
 *
 * The user chooses the protocol of the projector (JVC D-ILA, Sony ADCP or SDCP, Epson ESC/VP.net),
 * writes its IP address and, where it has one, its network password. Hades then:
 *  - selects the lens memory of the shape of the picture (constant image height: the user maps up to
 *    three classes of shape to memories), at the start of a video and when the shape changes and
 *    lasts, and, if the user wants it, the memory of narrower pictures when the video ends; on a JVC
 *    the anamorphic mode of each class too, where the user set one (after the memory, which recalls
 *    an anamorphic mode of its own);
 *  - selects the picture mode that the user chose for the kind of signal (SDR, HDR10, HLG, Dolby
 *    Vision, 3D; and, where the user gave them one, the menus and SDR in BT.2020 or DCI-P3), when the
 *    kind changes.
 * What to ask of it: ProjectorPolicy.h; the protocols: ProjectorLink.h; what the player tells it:
 * ProjectorFeed.h.
 *
 * Hades: and it keeps the player controls and the subtitles inside the picture of a film wider than
 * the screen while the projector shows it as scope (or always, by its setting, for those who zoom or
 * stretch by hand): ProjectorPolicy.h, SafeBand().
 *
 * Safety: Hades only connects, over TCP, to the address the user wrote (an IP address: no name is
 * looked up), on the port of the protocol; it never listens. An address outside the home networks
 * (RFC 1918, link-local, IPv6 unique local) is refused unless the user confirmed it when writing it
 * (videoscreen.hadesprojectorconfirmed holds the address confirmed). The password is kept as Kodi
 * keeps the password of its web server (guisettings.xml, shown hidden), and never written to the
 * log: what is sent of it is said as "(password)".
 *
 * Robustness: everything runs on a thread of its own, which the player never waits for. A talk with
 * the projector has timeouts on every step; one command at a time; after a lens memory, no other one
 * for LENS_QUIET_SECONDS (a lens takes many seconds to move, and a JVC answers only once it has). A
 * projector that does not answer, or is off, is asked again after 5 s, then twice as long each time
 * up to 5 minutes, and the user is told once (only while a video plays), not at every try. Hades:
 * nothing is sent until the output has lasted SIGNAL_SECONDS (its kind and its mode, as a refresh
 * rate set for a video), no talk begins sooner than a second after the last one ended, and for
 * SETTLE_SECONDS after the output changed a projector that is busy or slow (locking onto the new
 * signal) is asked again every 2 s without a notice (ProjectorPolicy.h, QuietRetry()). A command
 * that the projector refuses is not repeated: it is said once, and in kodi.log with its answer.
 * kodi.log has the connection, what is sent to change something with its answer, and what the
 * projector says that is not what it said before; in the debug level of the log, every byte sent and
 * received (the password aside), as in the test of the connection. The player information has a row
 * while it is on.
 *
 * Hades: and what else the projector has (ProjectorCommands.h): its light, its aperture, its gamma... by hand
 * (ProjectorPanel.h: from the settings, or the browser of a phone), or with each kind of film; its power, with that of
 * the PC, where the user wants it; and the hours of its light. All of it on the same thread, after what the film needs.
 *
 * Hades: and it is switched to 3D, and back, for a 3D picture that the display is told nothing of (ProjectorStereo.h).
 */

#include "ProjectorCommands.h"
#include "ProjectorLink.h"
#include "ProjectorPanel.h"
#include "ProjectorPolicy.h"
#include "ProjectorStereo.h"
#include "settings/lib/ISettingCallback.h"
#include "settings/lib/SettingDefinitions.h"
#include "threads/CriticalSection.h"
#include "threads/Event.h"
#include "threads/Thread.h"

#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <vector>

class CSetting;

namespace PROJECTOR
{

class CProjectorControl : public CThread, public ISettingCallback
{
public:
  CProjectorControl();
  ~CProjectorControl() override;

  // ISettingCallback
  bool OnSettingChanging(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingChanged(const std::shared_ptr<const CSetting>& setting) override;
  void OnSettingAction(const std::shared_ptr<const CSetting>& setting) override;

  //! the picture modes of the protocol chosen ("hadesprojectormodes")
  static void ModesFiller(const std::shared_ptr<const CSetting>& setting,
                          IntegerSettingOptions& list,
                          int& current);
  //! Hades: the same with "As for SDR video" first, for the menus and SDR in a wide gamut
  //! ("hadesprojectormodesorsdr")
  static void ModesOrSdrFiller(const std::shared_ptr<const CSetting>& setting,
                               IntegerSettingOptions& list,
                               int& current);
  //! its lens memories ("hadesprojectormemories"), and the same with "None" first
  //! ("hadesprojectormemoriesornone")
  static void MemoriesFiller(const std::shared_ptr<const CSetting>& setting,
                             IntegerSettingOptions& list,
                             int& current);
  static void MemoriesOrNoneFiller(const std::shared_ptr<const CSetting>& setting,
                                   IntegerSettingOptions& list,
                                   int& current);
  //! Hades: the anamorphic modes of a JVC, with "Leave it as it is" first ("hadesprojectoranamorphic")
  static void AnamorphicFiller(const std::shared_ptr<const CSetting>& setting,
                               IntegerSettingOptions& list,
                               int& current);

  // Hades: what the settings and the pages see of the projector, and ask of it (the functions at the end of this file)
  struct Seen
  {
    bool allowed = false; //!< its address is one that something may be sent to
    bool mine = false; //!< it is Hades that turned it on
    CPanel::Told told;
  };
  Seen Look();
  Outcome Request(const Ask& ask);
  void UnlockLens(bool unlocked);
  //! The PC goes off, or to sleep: true, the message comes again once the projector has been told
  bool HoldPower(int message);
  void Woke();
  void Restarts();
  //! Whether it can be switched to 3D: asked of it where that is not known yet, and known in a moment
  CanStereo AskStereo();
  //! Whether to turn off a projector that Hades did not turn on, asked at the TV
  void AskAtTheTv();

  //! a lens memory is left alone for this long after one was selected
  static constexpr double LENS_QUIET_SECONDS = 10.0;

protected:
  void Process() override;

private:
  struct Config
  {
    Brand brand = Brand::NONE;
    std::string address;
    std::string password;
    std::string confirmed;
    bool lens = false;
    LensSettings lensSettings;
    //! the picture mode of each kind of signal (Signal), -1: leave it (Hades: AS_SDR_VIDEO, the menus
    //! and SDR in a wide gamut: the mode of SDR video)
    int modes[SIGNAL_KINDS] = {-1, -1, -1, -1, -1, -1, AS_SDR_VIDEO, AS_SDR_VIDEO, AS_SDR_VIDEO};
    //! Hades: what else goes with each kind of signal (ReadKinds())
    std::string kindsText;
    KindExtras kinds;
    bool stereo = false; //!< Hades: switched to 3D (ProjectorStereo.h)
    bool powerOn = false;
    bool powerOff = false;
    bool hours = false;
    int hoursLimit = 0;
    //! Hades: the player controls inside a scope picture (OsdSafe)
    int osd = static_cast<int>(OsdSafe::SCOPE);
    //! the thread follows something: a projector, or the player controls always kept in a band
    bool Active() const { return brand != Brand::NONE || osd == static_cast<int>(OsdSafe::ALWAYS); }
    bool SameLink(const Config& o) const
    {
      return brand == o.brand && address == o.address && password == o.password &&
             confirmed == o.confirmed;
    }
  };
  static Config ReadConfig();
  void Tick();
  //! the test of the connection: what the settings show of it
  std::string RunTest(const Config& config);
  //! (memory 0: none; anamorphic NO_ANAMORPHIC: none; signal NONE: no picture mode)
  //! (Hades: stereo, what m_stereo wants of it)
  void Send(const Config& config,
            bool playing,
            int memory,
            int anamorphic,
            Signal signal,
            int mode,
            bool stereo);
  //! Hades: what it had before Hades switched it to 3D, where that is still to be given back to this one; else ""
  std::string StereoToGiveBack(const Config& config);
  //! Hades: the projector switched to wanted (StereoCode()), or back. \param has it says that it has what it needs
  Result TurnStereo(const Config& config, CSession& session, std::string_view wanted, bool& has);
  //! Hades: ... in the talk that the film needs. \return false: the talk is over
  bool SendStereo(const Config& config, CSession& session, bool playing, bool settling, bool& clean);
  //! Hades: ... and back in a talk of its own, as Kodi ends or another projector is chosen: seconds at most
  void GiveStereoBack(const Config& config);
  //! Hades: until the projector lets the next talk in
  void WaitForTurn();
  //! Hades: what of a talk goes to the log at its normal level; the rest to its debug level. Each one has those before
  enum class Written : uint8_t
  {
    NOTHING, //!< it has words of its own: who looks at the projector (CPanel::Diary()), the hours
    CHANGES, //!< what is changed: one that is tried again and again
    LINK, //!< and the connection
    ALL, //!< the test of the connection
  };
  //! a talk with the projector, stopped by stop (the thread's stop where none is given)
  std::unique_ptr<CSession> MakeSession(const Config& config,
                                        const std::atomic<bool>* stop = nullptr,
                                        const Timeouts& timeouts = {},
                                        Written written = Written::LINK);
  //! Hades: what somebody who looks at the projector did and saw of it, to the log
  void WriteDiary(bool all = false);
  //! Hades: the level in the log of what went wrong: what went wrong at the try before too is not said again
  int LevelOf(const std::string& trouble, int level);
  //! Hades: whether something may be sent to that address
  static bool Allowed(const Config& config);
  //! Hades: what somebody who looks at the projector asks of it (ProjectorPanel.h), a few moments at a time
  void Talk(const Config& config);
  void EndTalk();
  //! Hades: what else goes with the kind of signal, after its picture mode. \return false: the talk is over
  bool SendExtras(const Config& config, CSession& session, bool playing, bool settling, bool& clean);
  //! Hades: the model, where it is not known yet
  Result KnowModel(CSession& session);
  //! Hades: the projector with the PC: on when it starts or wakes, off when it goes
  void TurnOn(const Config& config);
  void TurnOff(int message);
  void Goes(int message);
  //! Hades: the hours of its light, now and then
  void CountHours(const Config& config);
  void ReadMemory();
  void WriteMemory();
  //! a failure of a talk: its retry, its notice (once), its line in the player information; Hades:
  //! settling, the talk began while the output settled (QuietRetry())
  void Failed(const Config& config,
              const Result& result,
              bool playing,
              const char* doing,
              bool settling = false);
  //! Hades: at the end of a talk (its session closed before): the next one not before
  //! TalkGapSeconds()
  struct TalkEnd
  {
    explicit TalkEnd(CProjectorControl& control) : m_control(control) {}
    ~TalkEnd() { m_control.m_talkAfter = m_control.Now() + TalkGapSeconds(); }
    TalkEnd(const TalkEnd&) = delete;
    TalkEnd& operator=(const TalkEnd&) = delete;
    CProjectorControl& m_control;
  };
  void Notify(const std::string& text);
  void Publish();
  //! Hades: the band that the player controls and the subtitles are kept in (SafeBand()): to the
  //! renderer (SetSafeBand()), and to the skin (the properties hades.osd.inset and
  //! hades.osd.insetsteps of the Home window, set on the thread of the interface)
  void FollowOsd(const Config& config, bool playing, bool scope);
  double Now() const;

  CEvent m_wake;
  //! Hades: what stops a talk: Kodi goes, or the PC
  std::atomic<bool> m_stopTalk{false};
  // (the thread's own state)
  Config m_config;
  bool m_configRead = false;
  CLensFollow m_lens;
  CSignalFollow m_signal;
  int m_sentMemory = 0;
  //! the anamorphic mode sent (ANAMORPHIC_UNKNOWN: none yet, or a lens memory recalled one of its own)
  static constexpr int ANAMORPHIC_UNKNOWN = -2;
  int m_sentAnamorphic = ANAMORPHIC_UNKNOWN;
  double m_lensQuietUntil = 0.0;
  Signal m_modeSignal = Signal::NONE; //!< the kind whose mode is to be sent
  int m_modeCode = -1;
  Signal m_sentSignal = Signal::NONE;
  int m_sentCode = -1;
  int m_failures = 0;
  double m_retryAt = 0.0;
  double m_talkAfter = 0.0; //!< (Hades) TalkEnd
  bool m_blocked = false; //!< the password: nothing more until the settings change
  bool m_addressSaid = false;
  bool m_noticeGiven = false;
  std::string m_saidTrouble; //!< (Hades) LevelOf()
  bool m_hashed = false;
  std::string m_model;
  // (Hades: what else goes with the kind of signal of now, that is still to be sent)
  Extras m_extras;
  bool m_extrasLast = false; //!< ... after the lens, not before it
  //! what it did not take, with the kind of film: not tried again until the settings change
  std::set<std::tuple<Signal, Item, std::string>> m_refusedExtras;
  // (Hades: ProjectorStereo.h)
  CStereoFollow m_stereo;
  std::atomic<CanStereo> m_canStereo{CanStereo::UNKNOWN};
  std::atomic<bool> m_stereoAsked{false};
  std::string m_stereoShown; //!< what it was switched to
  // (Hades: the talk of who looks at the projector: open while they do, as a JVC takes a second to let one in)
  const std::unique_ptr<CPanel> m_panel = std::make_unique<CPanel>();
  std::unique_ptr<CSession> m_talk;
  double m_panelRetryAt = 0.0;
  static constexpr double PANEL_RETRY_SECONDS = 4.0;
  static constexpr double PANEL_TURN_SECONDS = 0.5;
  // (Hades: the projector with the PC)
  std::atomic<bool> m_allowed{false};
  std::atomic<bool> m_woke{false};
  std::atomic<int> m_goes{0}; //!< the message of the PC that goes, and is held
  enum class Leaving : int
  {
    NO,
    ASKED, //!< the projector is being told
    TOLD, //!< the message comes again, and goes on
  };
  std::atomic<Leaving> m_leaving{Leaving::NO};
  std::atomic<int64_t> m_leavingSince{0};
  std::atomic<int> m_answer{0}; //!< what was said at the TV: 1 yes, -1 no
  int m_askedFor = 0; //!< the message whose question is at the TV
  double m_askUntil = 0.0;
  static constexpr int ASK_SECONDS = 15;
  static constexpr double TURN_ON_SECONDS = 180.0; //!< for how long it is tried: the network comes up meanwhile
  double m_turnOnUntil = 0.0;
  double m_turnOnAt = 0.0;
  double m_hoursAt = -1.0;
  static constexpr double HOURS_EVERY_SECONDS = 2 * 3600.0;
  // (Hades: what is known of it from one start to the next, special://masterprofile/hades-projector.txt)
  struct Memory
  {
    std::string boot; //!< the last start of the system that was seen
    bool mine = false; //!< it is Hades that turned it on
    bool restarts = false; //!< the PC was restarted, not turned off
    HoursSaid hours;
    StereoHad stereo;
  };
  CCriticalSection m_memoryLock;
  Memory m_memory;
  bool m_memoryRead = false;
  // (what the player information shows: PlayerInfoText())
  Failure m_problem = Failure::NONE;
  bool m_off = false;
  // (Hades: what the skin was told of the band, and when: told again every OSD_RETELL_SECONDS while
  // there is one, as a skin loaded again has lost the properties of its windows)
  std::string m_osdSteps;
  double m_osdToldAt = 0.0;
  static constexpr double OSD_RETELL_SECONDS = 10.0;

  // the test of the connection, asked by the settings (OnSettingAction): the number of the test asked and not taken
  // yet by the thread (0: none), the last number given (the thread of the GUI), the stop of a test that the user
  // cancelled or that was waited for too long, and the text of the last test done with its number
  std::atomic<unsigned int> m_testAsked{0};
  unsigned int m_testNumber = 0;
  std::atomic<bool> m_testStop{false};
  CEvent m_testDone;
  CCriticalSection m_testLock;
  std::string m_testText;
  unsigned int m_testDoneNumber = 0;

  // an address outside the home networks that the user confirmed while writing it
  CCriticalSection m_confirmLock;
  std::string m_confirming;
};

//! The row of the player information: "" while the control is off
std::string PlayerInfoText();

// Hades: the projector's own controls (ProjectorPanel.h), from any thread; none of these waits for the projector

//! What is known of it, and it is looked at from now on for a while; brand NONE: no projector is chosen
struct Look
{
  Brand brand = Brand::NONE;
  bool allowed = false; //!< its address is one that something may be sent to
  bool mine = false; //!< it is Hades that turned it on
  CPanel::Told told;
};
Look LookAtIt();
//! Which one is chosen in the settings; nothing is asked of it
Brand ChosenBrand();
Outcome Request(const Ask& ask);
void UnlockLens(bool unlocked);

/*!
 * \brief The PC goes off or to sleep (TMSG_POWERDOWN, TMSG_SUSPEND, TMSG_HIBERNATE), on the application thread
 * \return true: the projector is told first, and the message comes again, in a few seconds at most
 */
bool HoldPower(int message);
//! Whether the projector that is chosen can be switched to 3D by Hades (AskStereo()); NO where none is
CanStereo CanSwitchToStereo();

//! The PC is restarted: a projector that Hades turned on is still so afterwards
void PcRestarts();
void PcWoke();

} // namespace PROJECTOR
