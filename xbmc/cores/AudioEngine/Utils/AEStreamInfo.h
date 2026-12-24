/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "AEPackIEC61937.h"
#include "AEChannelInfo.h"
#include <stdint.h>

/* ffmpeg re-defines this, so undef it to squash the warning */
#undef restrict

extern "C" {
#include <libavutil/crc.h>
}

class CAEStreamInfo
{
public:
  double GetDuration() const;
  bool operator==(const CAEStreamInfo& info) const;

  enum DataType
  {
    STREAM_TYPE_NULL,
    STREAM_TYPE_AC3,
    STREAM_TYPE_DTS_512,
    STREAM_TYPE_DTS_1024,
    STREAM_TYPE_DTS_2048,
    STREAM_TYPE_DTSHD,
    STREAM_TYPE_DTSHD_CORE,
    STREAM_TYPE_EAC3,
    STREAM_TYPE_MLP,
    STREAM_TYPE_TRUEHD,
    STREAM_TYPE_DTSHD_MA
  };
  DataType m_type = STREAM_TYPE_NULL;
  unsigned int m_sampleRate = 0;
  unsigned int m_channels;
  bool m_dataIsLE = true;
  // The two sources selectable for integer downsampling. These flags
  // describe the stream before conversion, independently of the carrier.
  enum class PcmSource : uint8_t
  {
    OTHER = 0,
    DSD64 = 1,
    PCM_352 = 2
  };
  PcmSource m_pcmSource{PcmSource::OTHER};
  // The duration comes from the core, including when only that core is sent.
  uint16_t m_dtsSamples = 512;
  unsigned int m_dtsPeriod = 0;
  unsigned int m_repeat = 0;
  unsigned int m_frameSize = 0;

  static constexpr unsigned int DTSHDCarrierRate(unsigned int rate)
  {
    // A zero rate asks about the default output before a stream is known.
    return rate && rate % 11025 == 0 ? 176400 : 192000;
  }
};

class CAEStreamParser
{
public:

  CAEStreamParser();
  ~CAEStreamParser() = default;

  int AddData(uint8_t *data, unsigned int size, uint8_t **buffer = NULL, unsigned int *bufferSize = 0);

  //! What immediately follows the bytes of this packet, when already available.
  //! A queued header is only a hint to keep a unit. It is never consumed here.
  enum class NextAC3 : uint8_t
  {
    UNKNOWN,
    PARTIAL,
    DEPENDENT,
    INDEPENDENT,
  };
  static NextAC3 NextAC3Header(const uint8_t* data, unsigned int size);
  void SetNextAC3(NextAC3 next) { m_following = next; }
  NextAC3 FollowingAC3() const { return m_following; }
  //! The last E-AC-3 unit ended right at a packet boundary with no following header.
  bool CanExtendEAC3() const
  {
    return m_nextAC3 == NextAC3::UNKNOWN && !m_bufferSize && m_hasSync &&
           m_expectedType == CAEStreamInfo::STREAM_TYPE_EAC3 &&
           m_info.m_type == CAEStreamInfo::STREAM_TYPE_EAC3;
  }
  //! Put that unit back before parsing a possible late dependent.
  bool ExtendEAC3(const uint8_t* unit, unsigned int size);

  //! Accept an exact final core only after the caller has ended plain DTS.
  void FinishDTS(bool knownCore);
  void SetCoreOnly(bool value) { m_coreOnly = value; }
  void SetDTSHDMA(bool value) { m_dtsHDMA = value; }
  /*!
   \brief Only sync on streams of the same family (AC3/E-AC3, DTS, TrueHD) as type.
   STREAM_TYPE_NULL (the default) accepts any family.
   */
  void SetExpectedType(CAEStreamInfo::DataType type) { m_expectedType = type; }
  unsigned int IsValid() const { return m_hasSync; }
  unsigned int GetSampleRate() const { return m_info.m_sampleRate; }
  unsigned int GetChannels() const { return m_info.m_channels; }
  unsigned int GetFrameSize() const { return m_fsize; }
  // unsigned int GetDTSBlocks() const { return m_dtsBlocks; }
  unsigned int GetDTSPeriod() const { return m_info.m_dtsPeriod; }
  unsigned int GetEAC3BlocksDiv() const { return m_info.m_repeat; }
  enum CAEStreamInfo::DataType GetDataType() const { return m_info.m_type; }
  bool IsLittleEndian() const { return m_info.m_dataIsLE; }
  unsigned int GetBufferSize() const { return m_bufferSize; }
  CAEStreamInfo& GetStreamInfo() { return m_info; }
  void Reset();

private:
  uint8_t m_buffer[MAX_IEC61937_PACKET];
  unsigned int m_bufferSize = 0;
  unsigned int m_skipBytes = 0;

  typedef unsigned int (CAEStreamParser::*ParseFunc)(uint8_t *data, unsigned int size);

  CAEStreamInfo m_info;
  bool m_coreOnly = false;
  bool m_finalCore = false;
  bool m_repeatedCore = false;
  CAEStreamInfo::DataType m_expectedType = CAEStreamInfo::STREAM_TYPE_NULL;
  NextAC3 m_following{NextAC3::UNKNOWN};
  NextAC3 m_nextAC3{NextAC3::UNKNOWN};
  unsigned int m_needBytes = 0;
  ParseFunc m_syncFunc;
  bool m_hasSync = false;

  unsigned int m_coreSize = 0;         /* core size for dtsHD */
  bool m_dtsHDMA = false; /* stream is dtsHD MA for this parser's lifetime */
  unsigned int m_dtsBlocks = 0;
  unsigned int m_fsize = 0;
  bool m_moreDependentsTold = false; /* Hades: the log said that frames have several dependent ones */
  int m_substreams = 0;       /* used for TrueHD  */
  AVCRC m_crcTrueHD[1024];  /* TrueHD crc table */

  void GetPacket(uint8_t** buffer, unsigned int* bufferSize, const uint8_t* input = nullptr);
  unsigned int DetectType(uint8_t *data, unsigned int size);
  bool AllowsAC3() const;
  bool AllowsDTS() const;
  bool AllowsTrueHD() const;
  bool TrySyncAC3(uint8_t *data, unsigned int size, bool resyncing, bool wantEAC3dependent);
  /*!
   * \brief Hades: the E-AC-3 dependent frames after the first one that TrySyncAC3() joined to its
   *        frame (m_fsize: the frame and that one), joined to it too, as far as \p data has them
   * \param data the frame, \p size bytes of it and of what follows
   * \param mainSize the size of the frame without its dependent ones
   */
  void JoinMoreDependents(const uint8_t* data, unsigned int size, unsigned int mainSize);
  unsigned int SyncAC3(uint8_t *data, unsigned int size);
  unsigned int SyncDTS(uint8_t *data, unsigned int size);
  unsigned int SyncTrueHD(uint8_t *data, unsigned int size);

  static unsigned int GetTrueHDChannels(const uint16_t chanmap);
};

