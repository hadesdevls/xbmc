/*
 *  Copyright (C) 2005-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include "DVDOverlayCodec.h"
#include "PgsRange.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/avutil.h>
}

#include <memory>
#include <optional>

class CDVDOverlaySpu;
class CDVDOverlayText;

class CDVDOverlayCodecFFmpeg : public CDVDOverlayCodec
{
public:
  CDVDOverlayCodecFFmpeg();
  ~CDVDOverlayCodecFFmpeg() override;
  bool Open(CDVDStreamInfo &hints, CDVDCodecOptions &options) override;
  OverlayMessage Decode(DemuxPacket* pPacket) override;
  void Reset() override;
  void Flush() override;
  std::shared_ptr<CDVDOverlay> GetOverlay() override;

private:
  AVCodecContext* m_pCodecContext;
  AVSubtitle      m_Subtitle;
  int             m_SubtitleIndex;
  double          m_StartTime;
  double          m_StopTime;

  int             m_width;
  int             m_height;
  std::shared_ptr<CDVDOverlay> m_pendingOverlay;
  //! Hades: what a PGS stream is made for, HDR or SDR (PgsRange.h); none for other codecs
  std::optional<KODI::SUBTITLES::CPgsRange> m_pgsRange;
  //! Hades: the matrix of its palettes where a PGS stream is made for SDR
  AVColorSpace m_pgsSdrColorspace{AVCOL_SPC_UNSPECIFIED};
  bool m_loggedStereoSplit{false};
};
