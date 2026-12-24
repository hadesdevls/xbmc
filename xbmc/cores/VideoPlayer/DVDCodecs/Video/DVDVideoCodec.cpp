/*
 *  Copyright (C) 2010-2018 Team Kodi
 *  This file is part of Kodi - https://kodi.tv
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVDVideoCodec.h"

#include "HdrStaticMetadata.h"
#include "cores/VideoPlayer/DVDCodecs/DVDFactoryCodec.h"

#include <string>
#include <vector>

extern "C"
{
#include <libavutil/pixdesc.h>
}

//******************************************************************************
// VideoPicture
//******************************************************************************
VideoPicture::~VideoPicture()
{
  if (videoBuffer)
  {
    videoBuffer->Release();
  }
}

void VideoPicture::Reset()
{
  if (videoBuffer)
    videoBuffer->Release();
  videoBuffer = nullptr;
  pts = DVD_NOPTS_VALUE;
  dts = DVD_NOPTS_VALUE;
  iFlags = 0;
  iRepeatPicture = 0;
  iDuration = 0;
  iFrameType = 0;
  color_space = AVCOL_SPC_UNSPECIFIED;
  color_range = 0;
  chroma_position = AVCHROMA_LOC_UNSPECIFIED;
  color_primaries = AVColorPrimaries::AVCOL_PRI_UNSPECIFIED;
  color_transfer = AVCOL_TRC_UNSPECIFIED;
  colorBits = 8;
  stereoMode.clear();

  qp_table = nullptr;
  qstride = 0;
  qscale_type = 0;
  pict_type = 0;

  hdrType = StreamHdrType::HDR_TYPE_NONE;
  // Hades: and the other HDR type of the picture and the layer of its Dolby Vision, which a codec
  // sets only where the picture has them (they were left from an earlier picture, or not set)
  hdrTypeAlt = StreamHdrType::HDR_TYPE_NONE;
  strDVELType.clear();
  doviRpuNal.reset();
  doviMetadata.Reset();
  doviSourcePts = AV_NOPTS_VALUE;
#ifdef HAVE_DVBRIDGE
  doviPairingTime = AV_NOPTS_VALUE;
  doviSourceEpoch = 0;
  doviVideo = 0;
  doviConvert = false;
  doviBaseIsPicture = false;
  doviBaseNever = false;
  doviBaseTransfer = 0;
  doviBaseRefused = false;
  doviConvertSdr = false;
  doviNoNative = false;
  hdrAsSdrChosen = false;
  doviEnhancement.reset();
  doviLayerNotDecoded = false;
  doviRpuRepeated = false;
  doviMeasured = false;
  doviHdr10Plus = 0;
  doviFromCpu = false;
  doviRpu.Reset();
  hdr10PlusDynamic.reset();
  doviFromHdr10Plus = false;
#endif

  decodeOnly = false;
  hasDisplayMetadata = false;
  hasLightMetadata = false;
  hdr10PlusVsif.reset();
  sideData.reset();

  iWidth = 0;
  iHeight = 0;
  iDisplayWidth = 0;
  iDisplayHeight = 0;
  crop = {};
}

VideoPicture& VideoPicture::CopyRef(const VideoPicture &pic)
{
  if (videoBuffer)
    videoBuffer->Release();
  *this = pic;
  if (videoBuffer)
    videoBuffer->Acquire();
  return *this;
}

VideoPicture& VideoPicture::SetParams(const VideoPicture &pic)
{
  if (videoBuffer)
    videoBuffer->Release();
  *this = pic;
  videoBuffer = nullptr;
  return *this;
}

bool VideoPicture::IsFullRange(AVColorRange range, AVPixelFormat format)
{
  if (range != AVCOL_RANGE_UNSPECIFIED)
    return range == AVCOL_RANGE_JPEG;

  const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(format);
  return desc && (desc->flags & AV_PIX_FMT_FLAG_RGB);
}

bool VideoPicture::CompareDisplayMetadata(const VideoPicture& pic) const
{
  // Hades: the same mastering display in another form (the SEI's fractions, the container's) is
  // the same: compared by value as the bitstream codes it, the luminance where both pictures have
  // one, the primaries and white point where both have them (HdrStaticMetadata.h). The numerators
  // and denominators were compared, which made the renderer again between pictures of one stream.
  return VIDEOPLAYER::HDR_STATIC::SameMasteringDisplay(hasDisplayMetadata, displayMetadata,
                                                       pic.hasDisplayMetadata, pic.displayMetadata);
}

bool VideoPicture::IsSameParams(const VideoPicture& pic, bool liveHDRMetadata) const
{
  return this->iWidth == pic.iWidth && this->iHeight == pic.iHeight &&
         this->iDisplayWidth == pic.iDisplayWidth && this->iDisplayHeight == pic.iDisplayHeight &&
         this->crop == pic.crop && this->stereoMode == pic.stereoMode &&
         this->color_primaries == pic.color_primaries &&
         this->color_transfer == pic.color_transfer && this->hdrType == pic.hdrType &&
#ifdef HAVE_DVBRIDGE
         // A new choice for the same stream can change HDR signaling even
         // when neither picture needs a mapping pass in the renderer.
         this->hdrAsSdrChosen == pic.hdrAsSdrChosen &&
#endif
         (liveHDRMetadata || CompareDisplayMetadata(pic));
}
