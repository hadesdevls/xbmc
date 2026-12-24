/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDAudioCodec.h"
#include "cores/AudioEngine/Utils/AEAudioFormat.h"
#include "cores/AudioEngine/Utils/AEBitstreamPacker.h"
#include "cores/AudioEngine/Utils/AEStreamInfo.h"
#include "cores/AudioEngine/Utils/DialnormOverride.h"
#include "cores/AudioEngine/Utils/EAC3Burst.h"
#include "cores/AudioEngine/Utils/TrueHDTimes.h"

#include <deque>
#include <list>
#include <memory>
#include <optional>
#include <vector>

class CProcessInfo;
class CPackerMAT;

class CDVDAudioCodecPassthrough : public CDVDAudioCodec
{
public:
  CDVDAudioCodecPassthrough(CProcessInfo &processInfo, CAEStreamInfo::DataType streamType);
  ~CDVDAudioCodecPassthrough() override;

  bool Open(CDVDStreamInfo &hints, CDVDCodecOptions &options) override;
  void Dispose() override;
  bool AddData(const DemuxPacket &packet) override;
  void GetData(DVDAudioFrame &frame) override;
  void Reset() override;
  void SetNextPacket(const DemuxPacket* next) override;
  void EndOfStream() override;
  AEAudioFormat GetFormat() override { return m_format; }
  bool NeedPassthrough() override { return true; }
  std::string GetName() override { return m_codecName; }
  int GetBufferSize() override;

private:
  int GetData(uint8_t** dst);
  //! Hades: room for size bytes not taken by the parser, false (and the buffer as it was) if none
  bool ReserveBacklog(std::size_t size);
  unsigned int PackTrueHD();
  //! Take one complete MAT burst, preserving its own start and time.
  void TakeMATFrame();
  //! Hades: the time of what comes out: that of this unit, less this much
  void SetTrueHDPts(int64_t unit, double secondsBefore, double frameSeconds);
  //! Hades: an E-AC-3 frame of fewer than six blocks goes on in a burst of six (EAC3Burst.h)
  void JoinEAC3();
  bool TakeParsedUnit();
  //! Finish complete bursts before accepting a packet from another source.
  bool FinishEAC3Source();
  void Dialnorm();
  void DialnormSummary();
  void PublishDialnormSent(std::optional<int> sent);
  CAEStreamParser m_parser;
  uint64_t m_parsedBytes{0}; //!< Byte position after the input accepted by the parser
  struct PacketTime
  {
    uint64_t start;
    double pts;
  };
  //! E-AC-3 and DTS can span packets. Keep only unconsumed input times.
  std::optional<std::deque<PacketTime>> m_packetTimes;
  bool m_isDTS{false};
  bool m_knownDTSCore{false};
  bool m_dtsEnded{false};
  struct PacketSource
  {
    int64_t demuxer;
    int stream;
    int group;
    bool operator==(const PacketSource&) const = default;
  };
  PacketSource m_eac3Source{};
  bool m_extendingEAC3{false}; //!< Part of a late dependent is now in the parser
  unsigned int m_shortUnitSize{0}; //!< Held in m_buffer until its last dependent is known
  uint8_t* m_buffer = nullptr;
  unsigned int m_bufferSize = 0;
  unsigned int m_dataSize = 0;
  AEAudioFormat m_format;
  uint8_t *m_backlogBuffer = nullptr;
  unsigned int m_backlogBufferSize = 0;
  unsigned int m_backlogSize = 0;
  double m_currentPts = DVD_NOPTS_VALUE;
  double m_nextPts = DVD_NOPTS_VALUE;
  std::string m_codecName;

  // TrueHD specifics
  std::unique_ptr<CPackerMAT> m_packerMAT;
  bool m_matEnded{false};
  std::vector<uint8_t> m_trueHDBuffer;
  unsigned int m_trueHDoffset = 0;
  unsigned int m_trueHDframes = 0;
  //! Hades: the times of the units, the bytes that the parser took since the last reset, the first
  //! unit of those packed for a RAW device, and the time of what comes out next (DVD_NOPTS_VALUE
  //! while none is known)
  AE::CTrueHDTimes m_trueHDTimes;
  int64_t m_trueHDFirstUnit = 0;
  double m_trueHDPts = DVD_NOPTS_VALUE;
  bool m_deviceIsRAW{false};

  AE::CEAC3Burst m_eac3Burst; //!< Hades: the frames of E-AC-3 of the burst that is not complete

  // Hades: the dialogue normalisation sent as 0 dB (setting audiooutput.hadesdialnorm), read for
  // every frame so that a change applies at once; what was done is in the log
  KODI::AE::DIALNORM::CStream m_dialnorm;
  std::optional<bool> m_dialnormOn;
  std::optional<int> m_dialnormSent; //!< what the player information was told is sent
};
