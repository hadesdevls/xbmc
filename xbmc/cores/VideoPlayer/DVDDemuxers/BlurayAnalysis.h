/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file BlurayAnalysis.h
 * \brief Hades: what CDVDDemuxFFmpeg tells FFmpeg of the streams of a Blu-ray clip before
 *        avformat_find_stream_info(), so that its analysis reads less of the disc: the size of the
 *        plane of the PG streams, and the frame rate of an H.264 or HEVC video stream whose own header
 *        declares the rate that the playlist declares.
 *
 * FFmpeg takes a PG stream (hdmv_pgs_subtitle) as analysed only once it knows its width
 * (has_codec_parameters()), which its decoder sets from the first display set: where the subtitles
 * begin later in the film, the analysis reads up to its limit (probesize, 10 MB for a disc). And it
 * counts 20 pictures of a video stream to measure its rate, unless the stream's r_frame_rate and
 * avg_frame_rate are known. Measured with Hades' FFmpeg on a clip of 60.8 Mbit/s: 11.4 MB read with a
 * PG whose first display set is at 20 s, 7.5 MB with the size of its plane given, 3.8 MB with the
 * rate given too.
 *
 * The plane is that of the clip's main video, by the rule of the discs: 720x480, 720x576, 1280x720 or
 * 1920x1080 as the video, and 1920x1080 for 2160p, whose graphics planes are HD. FFmpeg's decoder
 * sets the size of each display set as it decodes it, and Kodi takes that.
 *
 * A rate given before the analysis is the rate FFmpeg keeps, so a wrong one would change the cadence
 * (given 24 for a stream whose header declares 24000/1001, av_guess_frame_rate() gives 24). It is
 * given only where the stream's header declares the playlist's rate, read by Kodi from the start of
 * the clip before the analysis: the first access unit of the stream through libavcodec's parser,
 * which reads its SPS (and VPS) as FFmpeg's analysis does. FFmpeg's analysis then gives the same
 * r_frame_rate, avg_frame_rate and av_guess_frame_rate() as without it. Only for progressive video
 * whose first picture is a frame shown for one frame period: a picture shown for three fields, or
 * doubled or tripled (film carried at a higher rate), or a field, is where the rate FFmpeg measures
 * and the rate the header declares part, and there nothing is given. With no rate in the header,
 * another one, or a start of the clip that cannot be read, nothing is given either: FFmpeg's analysis
 * is as it was. H.264 and HEVC only: the rates FFmpeg gives for codecs that code fields are another
 * matter (BlurayVc1Rate.h).
 */

extern "C"
{
#include <libavcodec/avcodec.h>
}

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <vector>

namespace KODI::BLURAYANALYSIS
{
struct Size
{
  int width{0};
  int height{0};
};

/*!
 * \brief The graphics plane of a clip whose main video has this format
 * \param videoFormat libbluray's BLURAY_STREAM_INFO::format of the video (bd_video_format_e: 1 480i,
 *        2 576i, 3 480p, 4 1080i, 5 720p, 6 1080p, 7 576p, 8 2160p)
 * \return Its size; none for a format it does not know
 */
inline Size PgPlane(int videoFormat)
{
  switch (videoFormat)
  {
    case 1: // 480i
    case 3: // 480p
      return {720, 480};
    case 2: // 576i
    case 7: // 576p
      return {720, 576};
    case 5: // 720p
      return {1280, 720};
    case 4: // 1080i
    case 6: // 1080p
    case 8: // 2160p: the graphics planes of an Ultra HD Blu-ray are HD
      return {1920, 1080};
    default:
      return {};
  }
}

//! The bytes of a clip read for StartOfStream(): its first 512 packets
constexpr size_t CLIP_START_BYTES = 512 * 192;
//! At most this much of the stream for ReadHeader(): its header and its first slice are at the start
constexpr size_t STREAM_START_BYTES = 64 * 1024;

/*!
 * \brief The first bytes of a stream at the start of a clip
 * \param data The start of the clip: a BDAV MPEG-2 transport stream, packets of 192 bytes (a header of
 *        4 bytes before each transport packet of 188)
 * \param pid The packet identifier of the stream
 * \param want At most this many bytes
 * \return The payload of its PES packets without their headers, from the first packet that starts
 *         one; nothing where the data is not such a stream
 */
inline std::vector<uint8_t> StartOfStream(const uint8_t* data, size_t size, int pid, size_t want)
{
  std::vector<uint8_t> out;
  bool started = false;
  for (size_t at = 0; at + 192 <= size && out.size() < want; at += 192)
  {
    const uint8_t* packet = data + at + 4;
    if (packet[0] != 0x47)
      return {};
    if ((((packet[1] & 0x1F) << 8) | packet[2]) != pid)
      continue;
    const int adaptation = (packet[3] >> 4) & 3;
    size_t offset = 4;
    if (adaptation & 2)
      offset += 1 + packet[4];
    if (!(adaptation & 1) || offset >= 188)
      continue;
    if (packet[1] & 0x40)
    {
      const uint8_t* pes = packet + offset;
      const size_t left = 188 - offset;
      if (left < 9 || pes[0] != 0 || pes[1] != 0 || pes[2] != 1 || 9u + pes[8] > left)
        continue;
      offset += 9u + pes[8];
      started = true;
    }
    if (started)
      out.insert(out.end(), packet + offset, packet + 188);
  }
  if (out.size() > want)
    out.resize(want);
  return out;
}

struct Rate
{
  int num{0};
  int den{0};
  bool Known() const { return num > 0 && den > 0; }
};

inline bool SameRate(Rate a, Rate b)
{
  return a.Known() && b.Known() &&
         static_cast<int64_t>(a.num) * b.den == static_cast<int64_t>(b.num) * a.den;
}

//! libbluray's formats of progressive video (bd_video_format_e)
inline bool Progressive(int videoFormat)
{
  return videoFormat == 3 || videoFormat == 5 || videoFormat == 6 || videoFormat == 7 ||
         videoFormat == 8;
}

struct Header
{
  Rate rate; //!< the frame rate it declares (AVCodecContext::framerate)
  bool plainFrame{false}; //!< its first picture is a progressive frame shown for one frame period
};

/*!
 * \brief What the header of an H.264 or HEVC stream declares, as FFmpeg's analysis reads it:
 *        libavcodec's parser of the codec over the first bytes of the stream, taken as one access
 *        unit (the access unit, its parameter sets and the header of its first slice)
 * \param codec The codec of the stream
 * \param start The first bytes of the stream (StartOfStream())
 * \return Its rate, none for another codec or where the header declares none; and whether its first
 *         picture is a plain frame. For H.264 a progressive frame shown for two fields' time: the
 *         parser's repeat_pict 1 (a field is 0, three fields 2, doubled 3, tripled 5) and
 *         AV_FIELD_PROGRESSIVE (not a frame shown top field first or bottom field first, nor a pair of
 *         fields). For HEVC, a picture whose picture timing, if it has one, is a frame: the parser gives
 *         the picture structure of a field, of a doubled or of a tripled picture, and none for a frame
 *         (hevc/sei.c)
 */
inline Header ReadHeader(AVCodecID codec, const std::vector<uint8_t>& start)
{
  if ((codec != AV_CODEC_ID_H264 && codec != AV_CODEC_ID_HEVC) || start.empty())
    return {};
  Header header;
  AVCodecParserContext* parser = av_parser_init(codec);
  AVCodecContext* context = avcodec_alloc_context3(nullptr);
  if (parser && context)
  {
    context->codec_type = AVMEDIA_TYPE_VIDEO;
    context->codec_id = codec;
    parser->flags |= PARSER_FLAG_COMPLETE_FRAMES;
    uint8_t* unit = nullptr;
    int unitSize = 0;
    av_parser_parse2(parser, context, &unit, &unitSize, start.data(), static_cast<int>(start.size()),
                     AV_NOPTS_VALUE, AV_NOPTS_VALUE, 0);
    header.rate = {context->framerate.num, context->framerate.den};
    if (codec == AV_CODEC_ID_H264)
      header.plainFrame = parser->repeat_pict == 1 && parser->field_order == AV_FIELD_PROGRESSIVE;
    else
    {
      // (HEVC's parser keeps there the structure of the picture timing, which may be a number that is
      // no AVPictureStructure, 7 for a doubled picture: it is read as the number it is)
      int structure = 0;
      static_assert(sizeof(structure) == sizeof(parser->picture_structure));
      std::memcpy(&structure, &parser->picture_structure, sizeof(structure));
      header.plainFrame = structure == AV_PICTURE_STRUCTURE_UNKNOWN;
    }
  }
  if (parser)
    av_parser_close(parser);
  avcodec_free_context(&context);
  if (!header.rate.Known())
    return {};
  return header;
}

/*!
 * \brief Whether FFmpeg is given the playlist's rate of a video stream before its analysis
 * \param videoFormat Its format, as the play item's stream number table declares it
 * \param playlist Its rate, as the play item's stream number table declares it
 * \param header What its header declares (ReadHeader())
 */
inline bool GiveRate(int videoFormat, Rate playlist, const Header& header)
{
  return Progressive(videoFormat) && header.plainFrame && SameRate(playlist, header.rate);
}
} // namespace KODI::BLURAYANALYSIS
