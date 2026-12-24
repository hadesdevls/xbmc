/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/AudioEngine/Interfaces/AESink.h"
#include "cores/AudioEngine/Utils/AEDeviceInfo.h"
#include "cores/AudioEngine/Utils/AEUtil.h"
#include "threads/CriticalSection.h"
#include "threads/SystemClock.h"
#include "threads/Thread.h"

#include <cstddef>
#include <memory>

#include <pulse/pulseaudio.h>
#include <pulse/simple.h>

class CDriverMonitor;

class CAESinkPULSE : public IAESink
{
public:
  const char *GetName() override { return "PULSE"; }

  CAESinkPULSE();
  ~CAESinkPULSE() override;

  static bool Register(bool allowPipeWireCompatServer);
  static std::unique_ptr<IAESink> Create(std::string& device, AEAudioFormat& desiredFormat);
  static void EnumerateDevicesEx(AEDeviceInfoList &list, bool force = false);
  static void Cleanup();

  bool Initialize(AEAudioFormat &format, std::string &device) override;
  void Deinitialize() override;

  virtual double GetDelay() { return 0.0; }
  void GetDelay(AEDelayStatus& status) override;
  double GetCacheTotal() override;
  unsigned int AddPackets(uint8_t **data, unsigned int frames, unsigned int offset) override;
  void Drain() override;
  AEPlayedOutput GetPlayedOutput() const override { return m_played; } // Hades

  bool HasVolume() override { return true; }
  void SetVolume(float volume) override;

  bool IsInitialized();
  void UpdateInternalVolume(const pa_cvolume* nVol);
  pa_stream* GetInternalStream();
  CCriticalSection m_sec;

private:
  static void StreamRequestCallback(pa_stream* stream, size_t length, void* userdata);
  bool WaitForWrite();
  void Pause(bool pause);

  bool m_IsAllocated;
  bool m_passthrough;
  bool m_IsStreamPaused;

  AEAudioFormat m_format;
  unsigned int m_BytesPerSecond;
  unsigned int m_BufferSize;
  unsigned int m_Channels;
  double m_maxLatency;

  pa_stream *m_Stream;
  pa_cvolume m_Volume;
  bool m_volume_needs_update;
  uint32_t m_periodSize;
  AEPlayedOutput m_played; // Hades

  // Protected by the PulseAudio mainloop lock while the loop is running.
  size_t m_requestedBytes{0};
  pa_time_event* m_writeTimer{nullptr};
  pa_context *m_Context;
  pa_threaded_mainloop *m_MainLoop;

  static std::unique_ptr<CDriverMonitor> m_pMonitor;
};
