/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVHdr10Plus.h"

#include "DVLayerMerge.h"
#include "cores/VideoPlayer/DVDCodecs/Video/DVPlaybackPolicy.h"
#include "utils/Av1Obu.h"
#include "utils/HevcSei.h"

#include <memory>
#include <utility>

extern "C"
{
#include "dvbridge_hdr10plus.h"
#include "dvbridge_probe.h"

#include <libavutil/hdr_dynamic_metadata.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
}

namespace
{
bool TakeUnit(const uint8_t* unit, size_t size, void* context)
{
  auto* au = static_cast<CDVHdr10Plus::AccessUnit*>(context);
  if (size < 2 || (unit[0] & 0x80))
    return true;
  const unsigned int type = unit[0] >> 1 & 0x3f;
  const unsigned int layer = (unit[0] & 1) << 5 | unit[1] >> 3;
  if (type == 62 || type == 63)
    au->dolbyVision = true;
  else if (type < 32 && layer == 0)
    au->picture = true;
  else if (type == 39 && layer == 0 && size > 2)
  {
    // a prefix SEI: Kodi's parser (the NAL unit from its header, the emulation prevention taken out)
    std::vector<uint8_t> buf;
    const std::vector<CHevcSei> messages = CHevcSei::ParseSeiRbspUnclearedEmulation(unit, size, buf);
    for (const CHevcSei& sei : messages)
      if (sei.m_payloadType == 137)
        au->mastering = true;
      // Hades: the alternative transfer characteristics SEI (payload 147:
      // preferred_transfer_characteristics,
      // one byte), which FFmpeg's decoder takes for the transfer of the stream
      // (DVBRIDGE::HlgTransferOf())
      else if (sei.m_payloadType == 147 && sei.m_payloadSize >= 1 &&
               sei.m_payloadOffset < buf.size())
        au->alternativeTransfer = buf[sei.m_payloadOffset];
    if (au->t35.empty())
      if (const auto hdr10plus = CHevcSei::FindHdr10PlusSeiMessage(buf, messages))
      {
        const CHevcSei* sei = *hdr10plus;
        if (sei->m_payloadOffset + sei->m_payloadSize <= buf.size())
          au->t35.assign(buf.begin() + sei->m_payloadOffset,
                         buf.begin() + sei->m_payloadOffset + sei->m_payloadSize);
      }
  }
  return true;
}

bool Pq(const AVCodecParameters* parameters)
{
  return parameters && parameters->color_trc == AVCOL_TRC_SMPTE2084 &&
         parameters->color_primaries == AVCOL_PRI_BT2020;
}
} // namespace

CDVHdr10Plus::AccessUnit CDVHdr10Plus::Read(const uint8_t* data, size_t size, int lengthSize)
{
  AccessUnit au;
  dvbridge_hdr10plus_units(data, size, lengthSize, TakeUnit, &au);
  return au;
}

CDVHdr10Plus::AccessUnit CDVHdr10Plus::Read(AVCodecID codec,
                                            const uint8_t* data,
                                            size_t size,
                                            int lengthSize)
{
  if (codec == AV_CODEC_ID_HEVC)
    return Read(data, size, lengthSize);
  AccessUnit au;
  if (codec != AV_CODEC_ID_AV1)
    return au;
  KODI::UTILS::AV1::TemporalUnit unit = KODI::UTILS::AV1::ReadTemporalUnit(data, size);
  au.picture = unit.picture;
  au.dolbyVision = unit.dolbyVision;
  au.mastering = unit.mastering;
  au.t35 = std::move(unit.hdr10Plus);
  return au;
}

bool CDVHdr10Plus::MakesLevel1(const std::vector<uint8_t>& t35)
{
  // (FFmpeg's parser takes the payload after its header: the country code 0xB5, the provider code and the
  // provider oriented code of two bytes each, and the application identifier, which CHevcSei checked)
  constexpr size_t HEADER = 6;
  if (t35.size() <= HEADER)
    return false;
  size_t size = 0;
  std::unique_ptr<AVDynamicHDRPlus, decltype(&av_free)> metadata(av_dynamic_hdr_plus_alloc(&size), &av_free);
  if (!metadata ||
      av_dynamic_hdr_plus_from_t35(metadata.get(), t35.data() + HEADER, t35.size() - HEADER) < 0)
    return false;
  struct dvbridge_hdr10plus_l1 l1;
  return dvbridge_hdr10plus_level1(metadata.get(), &l1);
}

CDVHdr10Plus::Verdict CDVHdr10Plus::Judge(const AccessUnit& unit,
                                          const AVCodecParameters* parameters,
                                          bool containerMastering)
{
  if (unit.dolbyVision)
    return Verdict::DOLBY_VISION;
  if (!Pq(parameters))
    return Verdict::NOT_PQ;
  if (!unit.picture || unit.t35.empty() || !(containerMastering || unit.mastering) ||
      !MakesLevel1(unit.t35))
    return Verdict::NOT_YET;
  return Verdict::HDR10PLUS;
}

const char* CDVHdr10Plus::Why(const AccessUnit& unit,
                              const AVCodecParameters* parameters,
                              bool containerMastering)
{
  if (unit.dolbyVision)
    return "it has units of Dolby Vision";
  if (!Pq(parameters))
    return "its colour is not BT.2020 PQ";
  if (!unit.picture)
    return "no picture in the access unit";
  if (unit.t35.empty())
    return "no HDR10+ metadata in the access unit";
  if (!(containerMastering || unit.mastering))
    return "the luminance of its mastering display is not known";
  if (!MakesLevel1(unit.t35))
    return "its HDR10+ metadata describe no distribution of the picture";
  return "";
}

bool CDVHdr10Plus::WithoutStatistics(const AccessUnit& unit,
                                     const AVCodecParameters* parameters,
                                     bool containerMastering)
{
  return unit.picture && !unit.dolbyVision && !unit.t35.empty() && Pq(parameters) &&
         (containerMastering || unit.mastering) && !MakesLevel1(unit.t35);
}

bool CDVHdr10Plus::Measurable(const AccessUnit& unit,
                              const AVCodecParameters* parameters,
                              bool containerMastering)
{
  return unit.picture && !unit.dolbyVision && unit.t35.empty() && Pq(parameters) &&
         (containerMastering || unit.mastering);
}

bool CDVHdr10Plus::Hlg(const AVCodecParameters* parameters, int alternativeTransfer)
{
  return parameters &&
         DVBRIDGE::HlgTransferOf(parameters->color_trc, alternativeTransfer) ==
             AVCOL_TRC_ARIB_STD_B67 &&
         parameters->color_primaries == AVCOL_PRI_BT2020;
}

bool CDVHdr10Plus::HlgMeasurable(const AccessUnit& unit, const AVCodecParameters* parameters)
{
  if (!Hlg(parameters, unit.alternativeTransfer) || !unit.picture || unit.dolbyVision ||
      !unit.t35.empty())
    return false;
  const AVPixFmtDescriptor* desc =
      av_pix_fmt_desc_get(static_cast<AVPixelFormat>(parameters->format));
  // (Hades: 10 or 8 bits, 4:2:0: an 8-bit picture goes to the bridge as the same picture in 10 bits)
  const bool yuv = desc && !(desc->flags & AV_PIX_FMT_FLAG_RGB) && desc->nb_components == 3;
  const bool chroma420 = yuv && desc->log2_chroma_w == 1 && desc->log2_chroma_h == 1;
  return DVBRIDGE::HlgDolbyVisionEligible(
      DVBRIDGE::HlgTransferOf(parameters->color_trc, unit.alternativeTransfer) ==
          AVCOL_TRC_ARIB_STD_B67,
      parameters->color_primaries == AVCOL_PRI_BT2020,
      parameters->color_space == AVCOL_SPC_BT2020_NCL, yuv ? desc->comp[0].depth : 0, chroma420,
      parameters->color_range == AVCOL_RANGE_JPEG,
      parameters->field_order == AV_FIELD_PROGRESSIVE ||
          parameters->field_order == AV_FIELD_UNKNOWN);
}

const char* CDVHdr10Plus::HlgIneligibility(const AVCodecParameters* parameters)
{
  const AVPixFmtDescriptor* desc =
      parameters ? av_pix_fmt_desc_get(static_cast<AVPixelFormat>(parameters->format)) : nullptr;
  if (!desc)
    return nullptr;
  if ((desc->flags & AV_PIX_FMT_FLAG_RGB) || desc->nb_components != 3)
    return "its pictures are not YCbCr";
  return DVBRIDGE::HlgDolbyVisionIneligibility(
      parameters->color_space == AVCOL_SPC_BT2020_NCL, desc->comp[0].depth, desc->log2_chroma_w,
      desc->log2_chroma_h, parameters->color_range == AVCOL_RANGE_JPEG,
      parameters->field_order == AV_FIELD_PROGRESSIVE ||
          parameters->field_order == AV_FIELD_UNKNOWN);
}

bool CDVHdr10Plus::HlgRecord(const AVCodecParameters* parameters,
                             AVRational rate,
                             AVDOVIDecoderConfigurationRecord& record)
{
  if (!parameters)
    return false;
  // (what is sent is a picture in ST 2084: the record that Record() makes for such a stream)
  AVCodecParameters pq = *parameters;
  pq.color_trc = AVCOL_TRC_SMPTE2084;
  return Record(&pq, rate, record);
}

bool CDVHdr10Plus::Record(const AVCodecParameters* parameters,
                          AVRational rate,
                          AVDOVIDecoderConfigurationRecord& record)
{
  if (!Pq(parameters))
    return false;
  // what CDVLayerMerge::RecordFromRpu() makes of the RPU of a profile 8 stream whose base layer is BT.2020 PQ:
  // the RPU that the decoder makes of the HDR10+ metadata (vdr_rpu_profile 1, no enhancement layer)
  dvbridge_rpu_probe probe{};
  probe.rpu = true;
  probe.rpu_profile = 1;
  probe.vdr_bit_depth = 12;
  probe.residual_disabled = true;
  probe.profile = 8;
  return CDVLayerMerge::RecordFromRpu(probe, parameters, rate, record) && record.dv_profile == 8 &&
         record.dv_bl_signal_compatibility_id == 1;
}
