/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

extern "C"
{
#include <libavcodec/codec_par.h>
#include <libavutil/dovi_meta.h>
#include <libavutil/rational.h>
}

/*!
 * \brief Hades: HDR10+ sent as Dolby Vision (videoscreen.hadesdvfromhdr10plusmode): what an access unit of a HEVC
 *        or AV1 stream says of its HDR10+ metadata before it is decoded, whether such a stream can be sent so, and
 *        its Dolby Vision record then
 *
 * A stream that no Dolby Vision record declares, whose packets bring no RPU, and whose access units carry HDR10+
 * metadata (the SEI of ITU-T T.35 for SMPTE ST 2094-40, read with CHevcSei) becomes Dolby Vision of profile 8.1
 * when an access unit with a picture has HDR10+ metadata from which a level 1 block can be made
 * (dvbridge_hdr10plus_level1()), its colour is BT.2020 PQ, and the luminance of its mastering display is known (in
 * the container, or in an SEI of the access unit): the decoder then makes the metadata of each picture from its own
 * HDR10+ metadata (dvbridge_hdr10plus_metadata()). A stream with a unit of an RPU or of an enhancement layer is
 * left to the probe of Dolby Vision (CDVDDemuxFFmpeg::ProbeDolbyVision()): its own metadata always win.
 *
 * Hades: an AV1 stream the same, from the OBUs of its temporal units (KODI::UTILS::AV1::ReadTemporalUnit()):
 * its HDR10+ metadata are those of ITU-T T.35 in a metadata OBU, the mastering display that of a metadata OBU
 * of its own, and its Dolby Vision the ITU-T T.35 metadata of Dolby (its RPU).
 */
class CDVHdr10Plus
{
public:
  struct AccessUnit
  {
    //! a unit of a coded picture (VCL, nuh_layer_id 0); AV1: a frame header or a frame OBU of
    //! spatial layer 0, in a temporal unit that is not malformed
    bool picture = false;
    //! a unit of type 62 or 63 (an RPU, or the enhancement layer); AV1: ITU-T T.35 metadata of Dolby
    bool dolbyVision = false;
    //! an SEI of the mastering display colour volume (payload type 137); AV1: a metadata OBU of it
    bool mastering = false;
    //! Hades: the preferred transfer characteristics of an alternative transfer characteristics SEI
    //! (payload type 147) of the access unit; -1 where it has none (AV1 has no such message)
    int alternativeTransfer = -1;
    //! the payload of the first HDR10+ SEI, from its country code on (CHevcSei::FindHdr10PlusSeiMessage());
    //! AV1: of the first HDR10+ ITU-T T.35 metadata OBU, the same bytes (KODI::UTILS::AV1::TemporalUnit)
    std::vector<uint8_t> t35;
  };
  //! \param lengthSize the bytes of the length before each unit (CDVLayerMerge::LengthSize()), 0 for start codes
  static AccessUnit Read(const uint8_t* data, size_t size, int lengthSize);
  //! Hades: the codecs whose access units Read() takes: HEVC and AV1
  static constexpr bool Reads(AVCodecID codec)
  {
    return codec == AV_CODEC_ID_HEVC || codec == AV_CODEC_ID_AV1;
  }
  //! Hades: an access unit of a stream of that codec: of HEVC as Read() above, of AV1 a temporal unit
  //! (KODI::UTILS::AV1::ReadTemporalUnit()); of any other codec nothing
  //! \param lengthSize for HEVC only, as Read() above
  static AccessUnit Read(AVCodecID codec, const uint8_t* data, size_t size, int lengthSize);

  enum class Verdict
  {
    HDR10PLUS, //!< it can be sent as Dolby Vision from its HDR10+ metadata
    NOT_YET, //!< nothing in this access unit says (no picture, no HDR10+, no level 1, no mastering display yet)
    DOLBY_VISION, //!< it has units of Dolby Vision: not here
    NOT_PQ, //!< its colour is not BT.2020 PQ
  };
  //! \param containerMastering the container gives the luminance of the mastering display
  static Verdict Judge(const AccessUnit& unit, const AVCodecParameters* parameters, bool containerMastering);
  //! What NOT_YET, DOLBY_VISION and NOT_PQ were about, for the log
  static const char* Why(const AccessUnit& unit,
                         const AVCodecParameters* parameters,
                         bool containerMastering);

  //! The record of such a stream: profile 8.1, the level from its size and rate (CDVLayerMerge::Level())
  static bool Record(const AVCodecParameters* parameters,
                     AVRational rate,
                     AVDOVIDecoderConfigurationRecord& record);

  //! A level 1 block can be made of the HDR10+ metadata of a payload of AccessUnit::t35
  static bool MakesLevel1(const std::vector<uint8_t>& t35);

  //! Hades: an access unit that Judge() would take but for its statistics: a picture, nothing of
  //! Dolby Vision, HDR10+ metadata from which no level 1 block can be made, BT.2020 PQ, the
  //! luminance of its mastering display known. A stream whose HDR10+ metadata are of this kind in
  //! all of the access units looked at is sent as Dolby Vision all the same, measured from the
  //! picture where its HDR10+ metadata give no level 1 block (CDVHdr10PlusFill), as HDR10 measured
  //! as Dolby Vision is: until now it was not sent as Dolby Vision at all.
  static bool WithoutStatistics(const AccessUnit& unit,
                                const AVCodecParameters* parameters,
                                bool containerMastering);

  //! Hades: HDR10 measured as Dolby Vision (videoscreen.hadesdvfromhdr10): an access unit with a
  //! picture and nothing of Dolby Vision or HDR10+, of BT.2020 PQ, with the luminance of the mastering
  //! display known (the source range of the metadata). The probe goes on over the next packets: one
  //! that has HDR10+ metadata or Dolby Vision gives the stream back as it was.
  static bool Measurable(const AccessUnit& unit,
                         const AVCodecParameters* parameters,
                         bool containerMastering);

  //! Hades: the stream is coded as an HLG video: the ARIB STD-B67 transfer in BT.2020 (whether or
  //! not
  //! it is one that can be sent as Dolby Vision, HlgMeasurable())
  static bool Hlg(const AVCodecParameters* parameters, int alternativeTransfer);

  //! Hades: HLG sent as Dolby Vision (videoscreen.hadeshlgasdv): an access unit with a picture and
  //! nothing of Dolby Vision or HDR10+, of a stream that DVBRIDGE::HlgDolbyVisionEligible() takes
  //! (HLG as BT.2100 says, BT.2020 NCL, 10 or 8 bits 4:2:0, limited range, progressive). The probe goes
  //! on
  //! over the next packets: one that has Dolby Vision gives the stream back as it was.
  static bool HlgMeasurable(const AccessUnit& unit, const AVCodecParameters* parameters);

  //! Hades: why an HLG stream (Hlg()) is not one that HlgMeasurable() can take, by its coding
  //! (DVBRIDGE::HlgDolbyVisionIneligibility()): nullptr when it is one, or while its pixel format is
  //! not known
  static const char* HlgIneligibility(const AVCodecParameters* parameters);

  //! The record of such a stream: profile 8.1 (its picture goes out in ST 2084), the level from its
  //! size and rate (CDVLayerMerge::Level())
  static bool HlgRecord(const AVCodecParameters* parameters,
                        AVRational rate,
                        AVDOVIDecoderConfigurationRecord& record);
};
