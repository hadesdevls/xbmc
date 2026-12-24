/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "ICodec.h"
#include "PcmFrameConverter.h"
#include "cores/VideoPlayer/DVDCodecs/Audio/DVDAudioCodec.h"
#include "cores/VideoPlayer/DVDDemuxers/DVDDemux.h"
#include "cores/VideoPlayer/DVDInputStreams/DVDInputStream.h"
#include "utils/AudioCueCut.h"

#include <optional>
#include <utility>

namespace ActiveAE
{
  class IAEResample;
};

class VideoPlayerCodec : public ICodec
{
public:
  VideoPlayerCodec();
  ~VideoPlayerCodec() override;

  bool Init(const CFileItem &file, unsigned int filecache) override;
  //! Hades: given to the file stream Init() opens (CDVDInputStreamFile::SetReadAbort())
  void SetReadAbort(const std::atomic<bool>* abort) override { m_readAbort = abort; }
  bool Seek(int64_t iSeekTime) override;
  void PrepareCue(KODI::UTILS::AUDIO_TIME::CueCut& cut,
                  KODI::UTILS::AUDIO_TIME::CueIndices indices,
                  int64_t position,
                  unsigned int capacity);
  int ReadPCM(uint8_t* pBuffer, size_t size, size_t* actualsize) override;
  int ReadRaw(uint8_t **pBuffer, int *bufferSize) override;
  bool CanInit() override;
  bool CanSeek() override;

  void DeInit();
  AEAudioFormat GetFormat();
  void SetContentType(const std::string &strContent);

  bool NeedConvert(AEDataFormat fmt);
  void SetPassthroughStreamType(CAEStreamInfo::DataType streamType);

  int GetStreamCount() const override;
  bool SetStream(int index) override;
  //! Identify a stream across probes, which can replace or reorder the demuxer's stream objects.
  std::optional<std::pair<int64_t, int>> GetStreamId(int index, bool requireSelected) const;
  void GetStreamInfo(int index, AudioStreamInfo& info) const override;
  bool GetDownmixLevels(double& centre, double& surround) const override;

private:
  CAEStreamInfo::DataType GetPassthroughStreamType(AVCodecID codecId, int samplerate, int profile);

  std::vector<CDemuxStreamAudio*> GetAudioStreams() const;
  CDemuxStreamAudio* GetAudioStream(int uniqueId) const;
  /*!
   * \brief Probe the currently selected stream and derive the output format from it.
   *
   * \param allowFormatFallback if the probe yields nothing, assume 44.1kHz stereo rather than
   *                            failing. Only safe when opening the file - guessing on a stream
   *                            change means decoding through an invented format.
   */
  bool InitFormatFromStream(CDemuxStreamAudio* stream, bool allowFormatFallback);

  /*!
   * \brief Commit to decoding \p newStream, disabling \p oldStream if given.
   *
   * On failure the codec state is undefined and the caller must either switch to another
   * stream or treat the codec as unusable.
   */
  enum class SwitchResult
  {
    OK,
    NOT_STARTED, /* nothing was changed, so the stream being decoded still plays */
    FAILED,
  };

  SwitchResult SwitchToStream(CDemuxStreamAudio* newStream, CDemuxStreamAudio* oldStream);

  //! \brief Decide whether \p packet lies entirely before the time the last Seek() asked for.
  bool PacketIsBeforeSeek(const DemuxPacket& packet);

  CDVDDemux* m_pDemuxer{nullptr};
  std::shared_ptr<CDVDInputStream> m_pInputStream;
  //! Hades: SetReadAbort()
  const std::atomic<bool>* m_readAbort{nullptr};
  std::unique_ptr<CDVDAudioCodec> m_pAudioCodec;

  std::string m_strContentType;
  std::string m_strFileName;
  int m_nAudioStream{-1};
  size_t m_nDecodedLen{0};
  AVCodecID m_seekCodec{AV_CODEC_ID_NONE};
  // The owning audio decoder outlives this codec. Only used until the
  // first converted packet covering the requested sample, or a mismatch.
  KODI::UTILS::AUDIO_TIME::CueCut* m_seekCue{nullptr};

  //! \brief Time the last Seek() was asked for, until a packet covering it has been read
  double m_skipToPts{DVD_NOPTS_VALUE};

  //! \brief Whether what the codec is decoding now belongs before that time
  bool m_skipDecodedOutput{false};

  bool m_bInited{false};
  bool m_bCanSeek{false};
  bool m_checkCueOrigin{false};

  //! An end of input was passed to the codec. Read any remaining bursts once.
  bool m_rawEnded{false};

  //! \brief Hades: the frames of the stream as samples of m_format, each by its own format
  CPcmFrameConverter m_converter;
  DVDAudioFrame m_audioFrame{};
  //! \brief Hades: the levels of a downmix of the track (GetDownmixLevels()), and whether they are
  //! not the engine's own; the levels last said in kodi.log
  bool m_hasDownmixLevels{false};
  double m_downmixCentre{M_SQRT1_2};
  double m_downmixSurround{M_SQRT1_2};
  double m_downmixCentreSaid{-1.0};
  double m_downmixSurroundSaid{-1.0};
  const uint8_t* m_decoded{nullptr}; //!< what is left to read of the frame: m_nDecodedLen bytes
  AEAudioFormat m_srcFormat{};
  int m_channels{0};

  std::unique_ptr<CProcessInfo> m_processInfo;
};
