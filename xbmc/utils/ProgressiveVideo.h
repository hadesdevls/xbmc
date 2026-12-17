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
#include <string_view>

extern "C"
{
#include <libavcodec/codec_id.h>
}

namespace PROGRESSIVE_VIDEO
{
struct Result
{
  //! FFmpeg's decoder never marks a picture of the stream as interlaced
  bool progressive{false};
  //! why, for the log
  std::string_view reason;
};

/*!
 * \brief Whether a video stream is progressive for Kodi, decided before its first picture.
 *
 * Kodi deinterlaces, and doubles the frame rate it asks of the display (25 to 50 Hz, 29.97 to
 * 59.94 Hz), once the decoder marks a picture as interlaced (AV_FRAME_FLAG_INTERLACED). That
 * happens only:
 * - H.264: for field and MBAFF pictures, impossible with frame_mbs_only_flag, or through the
 *   pic_struct of a picture timing SEI, parsed only with the VUI's pic_struct_present_flag;
 * - HEVC: through the pic_struct of a picture timing SEI (fields), parsed only with the VUI's
 *   frame_field_info_present_flag;
 * - never for AV1, VP8 and VP9, which have no interlaced coding.
 * Container flags are not used: a container can call interlaced video progressive.
 *
 * \param extradata the codec's parameter sets (avcC, hvcC or Annex B), as FFmpeg reads them
 * \return progressive only when every sequence parameter set in it rules out interlaced pictures;
 * a stream without them, an unparsable one or any other codec is not progressive
 */
Result Check(AVCodecID codec, const uint8_t* extradata, size_t size);
} // namespace PROGRESSIVE_VIDEO
