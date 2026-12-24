/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#pragma once

/*!
 * \file BlurayVc1Rate.h
 * \brief Hades: the frame rate of a VC-1 stream of a Blu-ray, or of a file of MPEG-TS, where FFmpeg gives
 *        its field rate; and of an interlaced H.264 or MPEG-2 stream of a file of MPEG-TS.
 *
 * FFmpeg sets r_frame_rate of a stream whose codec can code fields (AV_CODEC_PROP_FIELDS, VC-1 among
 * them) to twice the rate its sequence header declares (libavformat/demux.c, avformat_find_stream_info()).
 * av_guess_frame_rate(), which Kodi takes, gives the declared rate back only where the average rate is
 * known and FFmpeg's own codec context of the stream has read the header, and avformat_find_stream_info()
 * knows the average only once it has read three pictures of the stream: it stops as soon as every stream
 * of the file has its parameters, which on a Blu-ray clip (its audio, its PG streams) can be before that.
 * The stream then opens at 47.952 instead of 23.976 (or 50 for 25, 59.94 for 29.97, 48 for 24, 100 for
 * 50), and the rate measured while it plays switches the display again a few seconds into it. Measured
 * with Hades' FFmpeg 9.0.2 on synthetic VC-1 clips: the field rate stays whenever the analysis stops
 * before the third picture, with or without pulldown.
 *
 * A file of MPEG-TS played on its own (a .m2ts of a disc, a .ts) without HD audio is analysed for half a
 * second and opened again (CDVDDemuxFFmpeg::Open()): the streams of the second opening are built from
 * what the first one found, before FFmpeg has read anything of them, so its codec context has no rate
 * and FFmpeg gives the field rate even where the first opening had found the average.
 *
 * The declared rate is taken where FFmpeg's is exactly twice it, the average is either not known or the
 * declared rate itself, and the stream number table of the disc's playlist declares the same rate: then
 * it is the rate FFmpeg itself gives once its analysis has read three pictures and its codec context the
 * header. A file of MPEG-TS played on its own has no playlist: there the stream's own header is what
 * declares it. Any other container (Matroska gives the duration of each picture, so FFmpeg knows its
 * average) is left as it is.
 *
 * H.264 and MPEG-2 video can code fields too, and a file of MPEG-TS opened again gives the field rate of
 * such a stream the same way wherever its r_frame_rate is that rate. VideoPlayer doubles the rate of an
 * interlaced stream for the mode it chooses as the file opens, and the renderer keeps a mode at twice
 * the rate it is then configured with (CRenderManager::UpdateResolution()): the display stays at four
 * times the frame rate for the whole file. Measured with Hades' FFmpeg 9.1, each file opened as
 * CDVDDemuxFFmpeg::Open() opens it: an H.264 1080i25 stream of a transport stream opened at 50 and the
 * display stayed at 100 Hz; an MPEG-2 480i stream at 29.97 opened at 59.94 in a transport stream and
 * the display stayed at 119.88 Hz, and at 29.97 in its program stream and in Matroska; two transport
 * streams of interlaced MPEG-2 whose r_frame_rate is their frame rate, and one of progressive H.264,
 * opened at their frame rate. For these two codecs the declared rate is taken the same way, only for
 * an interlaced stream of a file of MPEG-TS that is not a disc's: a Blu-ray is not opened again, and no
 * progressive stream was found at its field rate.
 */

#include <cstdint>
#include <cstring>

namespace KODI::BLURAYVC1
{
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

//! Whether a file is read by FFmpeg's MPEG-TS demuxer (its name, AVInputFormat::name)
inline bool IsTransportStream(const char* format)
{
  return format && std::strcmp(format, "mpegts") == 0;
}

/*!
 * \param guessed What av_guess_frame_rate() gives for the stream
 * \param average Its avg_frame_rate
 * \param declared The rate its sequence header declares (codecpar->framerate)
 * \param playlist The rate the stream number table of the play item declares for it (for a file of
 *        MPEG-TS played on its own, the declared rate itself)
 * \return Whether the rate guessed is the field rate of the declared one, which is the stream's
 */
//! The codecs whose declared rate is looked at (Looked())
enum class Codec
{
  OTHER,
  VC1,
  H264,
  MPEG2,
};

/*!
 * \brief Whether IsFieldRate() is asked for a stream
 * \param disc The stream is read from a Blu-ray
 * \param transportStream The file is read by FFmpeg's MPEG-TS demuxer (IsTransportStream())
 * \param interlaced The stream's field order says it is interlaced
 */
inline bool Looked(Codec codec, bool disc, bool transportStream, bool interlaced)
{
  if (codec == Codec::VC1)
    return disc || transportStream;
  if (codec == Codec::H264 || codec == Codec::MPEG2)
    return !disc && transportStream && interlaced;
  return false;
}

//! Whether the rate that a stream's header declares, which only FFmpeg's analysis fills in, is put
//! back where a file of MPEG-TS is opened again (CDVDDemuxFFmpeg::RestoreProbedStreamParameters())
inline bool DeclaredRateKept(Codec codec)
{
  return codec != Codec::OTHER;
}

inline bool IsFieldRate(Rate guessed, Rate average, Rate declared, Rate playlist)
{
  // (a rate the header does not declare is the playlist's rate of no stream: SameRate() is false)
  if (!SameRate(declared, playlist))
    return false;
  // an average that FFmpeg measured and that is not the declared rate is the stream's: left as it is
  if (average.Known() && !SameRate(average, declared))
    return false;
  return SameRate(guessed, Rate{declared.num * 2, declared.den});
}
} // namespace KODI::BLURAYVC1
