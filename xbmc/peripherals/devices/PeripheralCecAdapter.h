/*
 *  Copyright (C) 2005-2024 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#if !defined(HAVE_LIBCEC)
#include "Peripheral.h"

namespace PERIPHERALS
{
/*!
 * \ingroup peripherals
 *
 * An empty implementation, so CPeripherals can be compiled without a bunch of
 * #ifdef's when libCEC is not available.
 */
class CPeripheralCecAdapter : public CPeripheral
{
public:
  bool HasAudioControl(void) { return false; }
  void VolumeUp(void) {}
  void VolumeDown(void) {}
  bool IsMuted(void) { return false; }
  void ToggleMute(void) {}
  bool ToggleDeviceState(CecStateChange mode = STATE_SWITCH_TOGGLE, bool forceType = false)
  {
    return false;
  }
  CecPowerStatus GetDevicePowerStatus(void) { return CecPowerStatus::NO_ADAPTER; }

  int GetButton(void) { return 0; }
  unsigned int GetHoldTime(void) { return 0; }
  void ResetButton(void) {}
};
} // namespace PERIPHERALS

#else

#include "PeripheralCecLine.h"
#include "PeripheralCecPicture.h"
#include "PeripheralCecState.h"
#include "PeripheralHID.h"
#include "XBDateTime.h"
#include "input/cec/ICecInputProvider.h"
#include "interfaces/AnnouncementManager.h"
#include "threads/CriticalSection.h"
#include "threads/Thread.h"

#include <atomic>
#include <chrono>
#include <queue>
#include <vector>

// undefine macro isset, it collides with function in cectypes.h
#ifdef isset
#undef isset
#endif
#include <libcec/cectypes.h>

class CVariant;

namespace CEC
{
class ICECAdapter;
};

namespace KODI::CEC
{
class ICecKeyHandler;
} // namespace KODI::CEC

namespace PERIPHERALS
{
class CPeripheralCecAdapterUpdateThread;
class CPeripheralCecAdapterReopenJob;

typedef struct
{
  int iButton;
  unsigned int iDuration;
} CecButtonPress;

typedef enum
{
  VOLUME_CHANGE_NONE,
  VOLUME_CHANGE_UP,
  VOLUME_CHANGE_DOWN,
  VOLUME_CHANGE_MUTE
} CecVolumeChange;

class CPeripheralCecAdapter : public CPeripheralHID,
                              public KODI::CEC::ICecInputProvider,
                              public ANNOUNCEMENT::IAnnouncer,
                              private CThread
{
  friend class CPeripheralCecAdapterUpdateThread;
  friend class CPeripheralCecAdapterReopenJob;

public:
  CPeripheralCecAdapter(CPeripherals& manager,
                        const PeripheralScanResult& scanResult,
                        CPeripheralBus* bus);
  ~CPeripheralCecAdapter(void) override;

  void Announce(ANNOUNCEMENT::AnnouncementFlag flag,
                const std::string& sender,
                const std::string& message,
                const CVariant& data) override;

  // audio control
  bool HasAudioControl(void);
  void VolumeUp(void);
  void VolumeDown(void);
  void ToggleMute(void);
  bool IsMuted(void);

  // CPeripheral callbacks
  void OnSettingChanged(const std::string& strChangedSetting) override;
  void OnDeviceRemoved(void) override;
  //! Hades: on another output than Kodi's picture, that the TV's remote does not reach Kodi
  //! through this adapter (issue #24)
  std::optional<std::pair<int, std::string>> GetSettingsNote() const override;

  // input
  int GetButton(void);
  unsigned int GetHoldTime(void);
  void ResetButton(void);

  // Implementation of ICecInputProvider
  std::optional<CKey> GetCecKey() override;

  // public CEC methods
  void ActivateSource(void);
  void StandbyDevices(void);
  bool ToggleDeviceState(CecStateChange mode = STATE_SWITCH_TOGGLE, bool forceType = false);
  CecPowerStatus GetDevicePowerStatus(void);

private:
  bool InitialiseFeature(const PeripheralFeature feature) override;
  void ResetMembers(void);
  void Process(void) override;
  bool IsRunning(void) const;

  bool OpenConnection(void);
  bool ReopenConnection(bool bAsync = false);

  void SetConfigurationFromSettings(void);
  void SetConfigurationFromLibCEC(const CEC::libcec_configuration& config);
  void SetVersionInfo(const CEC::libcec_configuration& configuration);

  static void ReadLogicalAddresses(const std::string& strString,
                                   CEC::cec_logical_addresses& addresses);
  static void ReadLogicalAddresses(int iLocalisedId, CEC::cec_logical_addresses& addresses);
  bool WriteLogicalAddresses(const CEC::cec_logical_addresses& addresses,
                             const std::string& strSettingName,
                             const std::string& strAdvancedSettingName);

  void ProcessActivateSource(void);
  void ProcessStandbyDevices(void);
  void ProcessVolumeChange(void);
  //! Hades: whether the adapter is on the output with Kodi's picture (CEC_PICTURE::Decide()), with
  //! a line in the log when that changes
  CEC_PICTURE::Verdict JudgePicture(void);
  //! Hades: whether the line of an adapter of the kernel answers at all, asked with a poll of the
  //! TV before libCEC opens it (CEC_LINE); UNKNOWN for another adapter
  CEC_LINE::Line AskLine();
  //! Hades: a wait of the thread of the adapter that ends when the thread is stopped
  void WaitUnlessStopped(std::chrono::milliseconds duration);
  //! Hades: the configuration made again when Kodi's picture moves to another output
  void ProcessPictureChange(void);
  //! Hades: the adapter of the kernel looked at once a second while libCEC uses it: a claim of its
  //! logical address that failed is asked again, and its losses are said in the log (CEC_STATE,
  //! issue #24)
  void ProcessAdapterState(void);
  //! Hades: libCEC told whether a route to Kodi takes the TV's input through this adapter
  //! (CECSetTakesNoTvInput() of libcec-9015): not through an adapter of another output
  void TellTakesNoTvInput(void);
  //! Hades: the name of a DRM connector (DP-1...) from the number of its card and its id; empty
  //! where sysfs does not say
  static std::string ConnectorName(unsigned int card, uint32_t connectorId);

  void PushCecKeypress(const CEC::cec_keypress& key);
  void PushCecKeypress(const CecButtonPress& key);
  void GetNextKey(void);

  /*!
   * @brief Move volume control to a device on the bus, or back to Kodi.
   * @param address The device that handles volume and mute, CECDEVICE_UNKNOWN for Kodi's own mixer.
   *
   * Unmutes Kodi and sets its volume to maximum when a device takes over, so that all attenuation
   * happens in one place. Does nothing when control is already where it is asked to be.
   */
  void SetVolumeTarget(CEC::cec_logical_address address);
  CEC::cec_logical_address GetVolumeTarget(void);
  void SetTvVolumeTarget(CEC::cec_logical_address address);
  CEC::cec_logical_address GetTvVolumeTarget(void);
  /*!
   * @brief Move volume control between the amp and whatever handles it in the amp's absence.
   * @param bSetTo True to let the amp handle volume and mute, false to hand them to the TV, or to
   *               Kodi when the TV is not expected to act on them.
   */
  void SetAmpControlsVolume(bool bSetTo);
  void SetAmpMuted(bool bSetTo);
  void SetMenuLanguage(const char* strLanguage);
  void OnTvStandby(void);
  //! Hades: an error or a warning of libCEC in kodi.log, without its repetitions (CecLogMessage())
  void LogCecProblem(int level, const std::string& message);
  //! Hades: the count of the repetitions of the last one, and of those not written, once their
  //! minute has gone (or always)
  void FlushCecProblem(bool always);
  void FlushCecProblemLocked(bool repeats, bool dropped, std::chrono::steady_clock::time_point now);

  // callbacks from libCEC
  static void CecLogMessage(void* cbParam, const CEC::cec_log_message* message);
  static void CecCommand(void* cbParam, const CEC::cec_command* command);
  static void CecConfiguration(void* cbParam, const CEC::libcec_configuration* config);
  static void CecAlert(void* cbParam,
                       const CEC::libcec_alert alert,
                       const CEC::libcec_parameter data);
  static void CecSourceActivated(void* param,
                                 const CEC::cec_logical_address address,
                                 const uint8_t activated);
  static void CecKeyPress(void* cbParam, const CEC::cec_keypress* key);

  CEC::ICECAdapter* m_cecAdapter{nullptr};
  bool m_bStarted;
  bool m_bHasButton;
  /* set by the update thread once the keys may be accepted, without m_critSection, and read
     without it by libCEC's callback thread and by the announcements */
  std::atomic<bool> m_bIsReady;
  /* device that receives volume and mute commands, or CECDEVICE_UNKNOWN when Kodi's own mixer
     handles them */
  CEC::cec_logical_address m_volumeTarget;
  /* CECDEVICE_TV while the TV is expected to act on volume commands, so that it can take over
     whenever no amp handles them. CECDEVICE_UNKNOWN leaves those to Kodi's own mixer */
  CEC::cec_logical_address m_tvVolumeTarget;
  std::string m_strMenuLanguage;
  CDateTime m_standbySent;
  std::vector<CecButtonPress> m_buttonQueue;
  CecButtonPress m_currentButton;
  std::queue<CecVolumeChange> m_volumeChangeQueue;
  std::chrono::time_point<std::chrono::steady_clock> m_lastKeypress;
  CecVolumeChange m_lastChange;
  int m_iExitCode;
  bool m_bIsMuted;
  bool m_bGoingToStandby;
  bool m_bIsRunning;
  bool m_bDeviceRemoved;
  CPeripheralCecAdapterUpdateThread* m_queryThread;
  CEC::ICECCallbacks m_callbacks;
  mutable CCriticalSection m_critSection;
  CEC::libcec_configuration m_configuration;
  bool m_bActiveSourcePending;
  bool m_bStandbyPending;
  CDateTime m_preventActivateSourceOnPlay;
  bool m_bActiveSourceBeforeStandby;
  bool m_bOnPlayReceived;
  bool m_bPlaybackPaused;
  std::string m_strComPort;
  bool m_bPowerOnScreensaver;
  bool m_bUseTVMenuLanguage;
  bool m_bSendInactiveSource;
  bool m_bShutdownOnStandby;
  //! Hades: whether the adapter is on the output with Kodi's picture, as its configuration was made
  //! (JudgePicture()); the generation of KODI::UTILS::CDrivenOutput it was judged at; what the
  //! user's settings say of what it changes, which the settings keep; what the log said last
  std::atomic<CEC_PICTURE::Verdict> m_picture{CEC_PICTURE::Verdict::UNKNOWN};
  uint64_t m_pictureGeneration{0};
  CEC_PICTURE::TvInput m_userTvInput;
  std::string m_pictureTold;
  //! Hades: GetSettingsNote(): the outputs of the adapter and of the picture while they differ
  mutable std::mutex m_noteLock;
  std::string m_noteAdapter;
  std::string m_notePicture;
  //! Hades: LogCecProblem(): the last error or warning of libCEC, when it was logged, and how many
  //! times it came again since
  std::mutex m_logProblemMutex;
  std::string m_lastProblem;
  int m_lastProblemLevel{0};
  std::chrono::steady_clock::time_point m_lastProblemTime;
  unsigned int m_lastProblemRepeats{0};
  static constexpr unsigned int MAX_CEC_PROBLEMS_PER_MINUTE{20};
  std::chrono::steady_clock::time_point m_problemWindowStart{};
  unsigned int m_problemsInWindow{0};
  unsigned int m_problemsDropped{0};
  //! Hades: ProcessAdapterState(): what the adapter was found to be, and when it is looked at next
  CEC_STATE::CWatch m_stateWatch;
  std::chrono::steady_clock::time_point m_stateNext{};
};

class CPeripheralCecAdapterUpdateThread : public CThread
{
public:
  CPeripheralCecAdapterUpdateThread(CPeripheralCecAdapter* adapter,
                                    CEC::libcec_configuration* configuration);
  ~CPeripheralCecAdapterUpdateThread(void) override;

  void Signal(void);
  bool UpdateConfiguration(CEC::libcec_configuration* configuration);

protected:
  void UpdateMenuLanguage(void);
  void UpdateTvVolumeTarget(void);
  /*!
   * @brief Settle which device handles volume and mute, asking the amp only what that needs.
   * @return True when a CEC capable amp is on the bus, whether or not it handles the volume.
   */
  bool UpdateAudioSystemStatus(void);
  bool WaitReady(void);
  bool SetInitialConfiguration(void);
  void Process(void) override;

  CPeripheralCecAdapter* m_adapter;
  CEvent m_event;
  CCriticalSection m_critSection;
  CEC::libcec_configuration m_configuration;
  CEC::libcec_configuration m_nextConfiguration;
  bool m_bNextConfigurationScheduled = false;
  bool m_bIsUpdating = true;
};
} // namespace PERIPHERALS

#endif
