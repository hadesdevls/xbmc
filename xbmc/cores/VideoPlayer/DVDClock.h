/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "threads/CriticalSection.h"

#include <atomic>
#include <memory>
#include <stdint.h>

class CVideoReferenceClock;

class CDVDClock
{
public:

  CDVDClock();
  ~CDVDClock();

  double GetClock(bool interpolated = true);
  double GetClock(double& absolute, bool interpolated = true);

  double ErrorAdjust(double error, const char* log);
  void Discontinuity(double clock, double absolute);
  void Discontinuity(double clock = 0LL)
  {
    Discontinuity(clock, GetAbsoluteClock());
  }

  void Reset() { m_bReset = true; }
  void SetSpeed(int iSpeed);
  void SetSpeedAdjust(double adjust);
  double GetSpeedAdjust() const;

  double GetClockSpeed()
      const; /**< get the current speed of the clock relative normal system time */

  /* tells clock at what framerate video is, to  *
   * allow it to adjust speed for a better match */
  int UpdateFramerate(double fps, double* interval = NULL);

  void SetMaxSpeedAdjust(double speed);

  double GetAbsoluteClock(bool interpolated = true);
  double GetFrequency() { return (double)m_systemFrequency ; }

  bool GetClockInfo(int& MissedVblanks, double& ClockSpeed, double& RefreshRate) const;
  void SetVsyncAdjust(double adjustment);
  double GetVsyncAdjust();
  /*!
   * \brief Hades: how far ahead of this clock with its vsync adjustment the sound plays, as the
   *        audio engine last measured it (CAudioSinkAE), in DVD time; known: false while there is
   *        no such measurement (no sound, a stream that starts, flushed or paused)
   *
   * Without resampling the engine leaves the sound where it started for as long as it is within
   * the limit of the player (CVideoPlayerAudio::OutputPacket(), 50 ms): what is seen against what
   * is heard is then the picture against this clock with this error in it.
   */
  void SetAudioSyncError(double error, bool known)
  {
    m_audioSyncError.store(error, std::memory_order_relaxed);
    m_audioSyncKnown.store(known, std::memory_order_release);
  }
  bool GetAudioSyncError(double& error) const
  {
    if (!m_audioSyncKnown.load(std::memory_order_acquire))
      return false;
    error = m_audioSyncError.load(std::memory_order_relaxed);
    return true;
  }

  void Pause(bool pause);
  bool IsPaused() const;
  void Advance(double time);

protected:
  double SystemToAbsolute(int64_t system) const;
  int64_t AbsoluteToSystem(double absolute) const;
  double SystemToPlaying(int64_t system);

  mutable CCriticalSection m_critSection;
  int64_t m_systemUsed;
  int64_t m_startClock;
  int64_t m_pauseClock;
  double m_iDisc;
  bool m_bReset;
  bool m_paused;
  int m_speedAfterPause;
  std::unique_ptr<CVideoReferenceClock> m_videoRefClock;

  int64_t m_systemFrequency;
  int64_t m_systemOffset;
  CCriticalSection m_systemsection;

  int64_t m_systemAdjust;
  int64_t m_lastSystemTime;
  double m_speedAdjust;
  double m_vSyncAdjust;
  double m_frameTime;

  double m_maxspeedadjust;
  CCriticalSection m_speedsection;

  std::atomic<double> m_audioSyncError{0.0}; //!< Hades: see SetAudioSyncError()
  std::atomic<bool> m_audioSyncKnown{false};
};
