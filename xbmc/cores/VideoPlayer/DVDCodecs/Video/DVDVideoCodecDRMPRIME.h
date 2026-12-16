/*
 *  Copyright (C) 2017-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "cores/VideoPlayer/Buffers/VideoBuffer.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DRMPRIMEHandBack.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVDVideoCodec.h"
#include "cores/VideoPlayer/DVDCodecs/Video/HdrStaticMetadata.h"
#include "cores/VideoPlayer/DVDStreamInfo.h"
#include "utils/HDR10PlusVsif.h"

#include <memory>

class CVideoBufferPoolDMA;
class CVideoBufferPoolDRMPRIMEFFmpeg;

class CDVDVideoCodecDRMPRIME : public CDVDVideoCodec
{
public:
  explicit CDVDVideoCodecDRMPRIME(CProcessInfo& processInfo);
  ~CDVDVideoCodecDRMPRIME() override;

  static std::unique_ptr<CDVDVideoCodec> Create(CProcessInfo& processInfo);
  static void Register();

  bool Open(CDVDStreamInfo& hints, CDVDCodecOptions& options) override;
  bool AddData(const DemuxPacket& packet) override;
  void Reset() override;
  CDVDVideoCodec::VCReturn GetPicture(VideoPicture* pVideoPicture) override;
  const char* GetName() override { return m_name.c_str(); }
  unsigned GetAllowedReferences() override { return 5; }
  unsigned GetConvergeCount() override { return m_handBack.Kept(); }
  void SetCodecControl(int flags) override;

protected:
  void Drain();
  void SetPictureParams(VideoPicture* pVideoPicture);
  void UpdateProcessInfo(struct AVCodecContext* avctx, const enum AVPixelFormat fmt);
  static enum AVPixelFormat GetFormat(struct AVCodecContext* avctx, const enum AVPixelFormat* fmt);
  static int GetBuffer(struct AVCodecContext* avctx, AVFrame* frame, int flags);
  CDVDVideoCodec::VCReturn HandBack();

  std::string m_name;
  int m_codecControlFlags = 0;
  CDVDStreamInfo m_hints;
  double m_DAR = 1.0;
  AVCodecContext* m_pCodecContext = nullptr;
  AVFrame* m_pFrame = nullptr;
  AVPixelFormat m_reportedPixelFormat = AV_PIX_FMT_NONE;
  std::shared_ptr<CVideoBufferPoolDRMPRIMEFFmpeg> m_hwVideoBufferPool;
  std::shared_ptr<CVideoBufferPoolDMA> m_swVideoBufferPool;
  CDRMPRIMEHandBack m_handBack;
  bool m_handBackTold = false;
  //! Hades: HDR10+ across pictures without metadata of their own
  KODI::UTILS::HDR10PLUS::CGap m_hdr10PlusGap;
  //! Hades: the HDR10 static metadata that the stream carried in band, for its pictures that come
  //! without it (HdrStaticMetadata.h)
  VIDEOPLAYER::HDR_STATIC::CInBandHdrMetadata m_inBandHdr;
};
