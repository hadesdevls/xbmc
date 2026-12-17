/*
 *  Copyright (C) 2026 Hades
 *  This file is part of LibreELEC Hades. It is not in Kodi as Team Kodi publishes it.
 *
 *  SPDX-License-Identifier: GPL-2.0-or-later
 *  See LICENSES/README.md for more information.
 */

#include "DVLayerMerge.h"

#include "StreamGroupStreams.h"

#include "dvbridge_probe.h"

#include <algorithm>
#include <charconv>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <limits>

extern "C"
{
#include <libavcodec/defs.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/dict.h>
#include <libavutil/mathematics.h>
#include <libavutil/mem.h>
#include <libavutil/pixdesc.h>
}

namespace
{
constexpr uint8_t START_CODE[4] = {0, 0, 0, 1};
// The header of a unit of type 63 (unspecified), layer 0, temporal id 0: what carries a unit of
// the enhancement layer in the one-track form.
constexpr uint8_t WRAP[2] = {0x7e, 0x01};
constexpr unsigned int NAL_RPU = 62;
constexpr unsigned int NAL_WRAPPED = 63;
// the unit types of a random-access picture (IRAP: BLA, IDR, CRA, and the two reserved ones)
constexpr unsigned int NAL_IRAP_FIRST = 16;
constexpr unsigned int NAL_IRAP_LAST = 23;
// the most an hvcC record of an enhancement track is taken to be (as Kodi's demuxer takes the one
// of a one-track stream)
constexpr int RECORD_MAX = 1024 * 1024;
// Hades: the stream numbers that the Blu-ray format gives to the base layer of the primary video
// and to its Dolby Vision enhancement layer
constexpr int DISC_BASE_LAYER = 0x1011;
constexpr int DISC_ENHANCEMENT_LAYER = 0x1015;

// The position of the next 00 00 01 at or after from, or size when there is none.
size_t FindStartCode(const uint8_t* data, size_t size, size_t from)
{
  for (size_t i = from; i + 3 <= size; ++i)
  {
    if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
      return i;
  }
  return size;
}

// Calls unit(pointer, size) for each unit of a start-code stream. False when the buffer is not
// one: something other than zeros before the first start code, a unit shorter than its header, or
// a unit with the forbidden bit set.
template<typename F>
bool ForEachStartCodeUnit(const uint8_t* data, size_t size, F&& unit)
{
  size_t code = FindStartCode(data, size, 0);
  if (code == size)
    return false;

  for (size_t i = 0; i < code; ++i)
  {
    if (data[i] != 0)
      return false;
  }

  while (code < size)
  {
    const size_t begin = code + 3;
    const size_t next = FindStartCode(data, size, begin);
    // zeros before the next start code are its fourth byte or trailing zeros: a unit never ends
    // with a zero byte
    size_t end = next;
    while (end > begin && data[end - 1] == 0)
      --end;

    if (end - begin < 2 || (data[begin] & 0x80))
      return false;

    unit(data + begin, end - begin);
    code = next;
  }
  return true;
}

// Calls unit(pointer, size) for each unit of a buffer that has a length of lengthSize bytes before
// each unit (MP4, Matroska), or of a start-code stream when lengthSize is 0. A length of 0 is no
// unit, and fewer bytes at the end than a length are left, as libavcodec leaves them. False when
// the buffer is no such stream: a length beyond its end, a unit shorter than its header, a unit
// with the forbidden bit set, or no unit at all.
template<typename F>
bool ForEachUnit(const uint8_t* data, size_t size, int lengthSize, F&& unit)
{
  if (lengthSize == 0)
    return ForEachStartCodeUnit(data, size, unit);
  if (!data || lengthSize < 0 || lengthSize > 4)
    return false;

  const size_t prefix = static_cast<size_t>(lengthSize);
  bool any = false;
  size_t i = 0;
  while (size - i >= prefix)
  {
    size_t length = 0;
    for (size_t k = 0; k < prefix; ++k)
      length = length << 8 | data[i + k];
    i += prefix;
    if (length > size - i)
      return false;
    if (length == 0)
      continue;
    if (length < 2 || (data[i] & 0x80))
      return false;
    unit(data + i, length);
    any = true;
    i += length;
  }
  return any;
}

// Whether an access unit holds a picture that a decoder can start at (a unit of an IRAP type).
bool RandomAccess(const uint8_t* data, size_t size, int lengthSize)
{
  bool found = false;
  if (data && size > 0)
    ForEachUnit(data, size, lengthSize,
                [&found](const uint8_t* unit, size_t)
                {
                  const unsigned int type = (unit[0] >> 1) & 0x3f;
                  found |= type >= NAL_IRAP_FIRST && type <= NAL_IRAP_LAST;
                });
  return found;
}

bool SameTimeBase(AVRational a, AVRational b)
{
  return a.num > 0 && a.den > 0 && b.num > 0 && b.den > 0 && av_cmp_q(a, b) == 0;
}

bool KnownTimeBase(AVRational a)
{
  return a.num > 0 && a.den > 0;
}
} // unnamed namespace

int CDVLayerMerge::LengthSize(const AVCodecParameters* parameters)
{
  if (!parameters || !IsConfigurationRecord(parameters->extradata, parameters->extradata_size))
    return 0;
  return (parameters->extradata[21] & 3) + 1;
}

bool CDVLayerMerge::IsConfigurationRecord(const uint8_t* data, int size)
{
  return data && size >= 23 && size <= RECORD_MAX && data[0] == 1;
}

int CDVLayerMerge::Depth(const AVCodecParameters* parameters)
{
  if (!parameters)
    return 0;
  // (the format of its pictures, as libavformat found it in their parameter sets)
  if (const AVPixFmtDescriptor* format =
          av_pix_fmt_desc_get(static_cast<AVPixelFormat>(parameters->format)))
    return format->comp[0].depth;
  return parameters->bits_per_raw_sample > 0 ? parameters->bits_per_raw_sample : 0;
}

uint8_t CDVLayerMerge::Level(int width, int height, AVRational rate)
{
  struct Limit
  {
    uint64_t pixelsPerSecond;
    int width;
  };
  static constexpr Limit LIMITS[] = {
      {0, 0},
      {UINT64_C(1280) * 720 * 24, 1280},
      {UINT64_C(1280) * 720 * 30, 1280},
      {UINT64_C(1920) * 1080 * 24, 1920},
      {UINT64_C(1920) * 1080 * 30, 2560},
      {UINT64_C(1920) * 1080 * 60, 3840},
      {UINT64_C(3840) * 2160 * 24, 3840},
      {UINT64_C(3840) * 2160 * 30, 3840},
      {UINT64_C(3840) * 2160 * 48, 3840},
      {UINT64_C(3840) * 2160 * 60, 3840},
      {UINT64_C(3840) * 2160 * 120, 3840},
      {UINT64_C(3840) * 2160 * 120, 7680},
      {UINT64_C(7680) * 4320 * 60, 7680},
      {UINT64_C(7680) * 4320 * 120, 7680},
  };

  if (width <= 0 || height <= 0 || rate.num <= 0 || rate.den <= 0)
    return 0;

  const uint64_t pixelsPerSecond = static_cast<uint64_t>(width) * static_cast<uint64_t>(height) *
                                   static_cast<uint64_t>(rate.num) /
                                   static_cast<uint64_t>(rate.den);
  for (uint8_t level = 1; level < std::size(LIMITS); ++level)
  {
    if (pixelsPerSecond <= LIMITS[level].pixelsPerSecond && width <= LIMITS[level].width)
      return level;
  }
  return 0;
}

bool CDVLayerMerge::EnhancementSize(int baseWidth, int baseHeight, int width, int height)
{
  if (baseWidth <= 0 || baseHeight <= 0 || width <= 0 || height <= 0)
    return true;

  const bool quarter = baseWidth == 2 * static_cast<int64_t>(width) &&
                       baseHeight == 2 * static_cast<int64_t>(height);
  const bool same = baseWidth == width && baseHeight == height && baseWidth <= 1920;
  return quarter || same;
}

CDVLayerMerge::Layers CDVLayerMerge::Find(AVFormatContext* context, unsigned int program)
{
  Layers refused;
  if (!context || !context->iformat || !context->iformat->name)
    return refused;

  // the names of the demuxers of libavformat that group the two tracks
  Container container = Container::NONE;
  if (std::strcmp(context->iformat->name, "mpegts") == 0)
    container = Container::TRANSPORT_STREAM;
  else if (std::strcmp(context->iformat->name, "mov,mp4,m4a,3gp,3g2,mj2") == 0)
    container = Container::MP4;
  else if (std::strcmp(context->iformat->name, "matroska,webm") == 0)
    container = Container::MATROSKA;
  else
    return refused;

  const auto played = [context, program](const AVStream* stream)
  {
    if (program >= context->nb_programs)
      return true;
    const unsigned int* begin = context->programs[program]->stream_index;
    const unsigned int* end = begin + context->programs[program]->nb_stream_indexes;
    return std::find(begin, end, static_cast<unsigned int>(stream->index)) != end;
  };

  // Hades: the Dolby Vision groups of libavformat, and those of them that are two Matroska tracks the wrong way round
  // (below)
  unsigned int groups = 0;
  unsigned int reversed = 0;
  for (unsigned int i = 0; i < context->nb_stream_groups; ++i)
  {
    const AVStreamGroup* group = context->stream_groups[i];
    if (!group || group->type != AV_STREAM_GROUP_PARAMS_DOLBY_VISION)
      continue;
    ++groups;
    if (KODI::STREAMGROUP::Size(group) != 2 || !group->params.layered_video ||
        group->params.layered_video->el_index > 1)
    {
      refused.reason = "a Dolby Vision group of libavformat that is not a pair of tracks";
      continue;
    }

    AVStream* enhancement =
        KODI::STREAMGROUP::Stream(group, group->params.layered_video->el_index);
    AVStream* base = KODI::STREAMGROUP::Stream(group, 1 - group->params.layered_video->el_index);
    if (!base || !enhancement || base == enhancement || !base->codecpar ||
        !enhancement->codecpar)
    {
      refused.reason = "a Dolby Vision group of libavformat that is not a pair of tracks";
      continue;
    }
    if (base->codecpar->codec_id != AV_CODEC_ID_HEVC ||
        enhancement->codecpar->codec_id != AV_CODEC_ID_HEVC)
    {
      // (a transport stream whose enhancement layer is a private stream, as the Dolby Vision
      // specification of the transport stream has it, is HEVC once libavformat has looked into
      // its packets: an input that is not analysed before playback has it as data at first)
      refused.reason =
          "a track of the Dolby Vision group of libavformat is not (yet) known as HEVC";
      continue;
    }
    if (!played(base) || !played(enhancement))
    {
      refused.reason = "a track of the Dolby Vision group is not in the program that plays";
      continue;
    }

    const AVCodecParameters* b = base->codecpar;
    const AVCodecParameters* e = enhancement->codecpar;

    Layers layers;
    layers.container = container;
    layers.base = base->index;
    layers.enhancement = enhancement->index;
    layers.rate = av_guess_frame_rate(context, base, nullptr);
    if (layers.rate.num <= 0 || layers.rate.den <= 0)
      layers.rate = AVRational{0, 1};

    const AVPacketSideData* sideData =
        av_packet_side_data_get(e->coded_side_data, e->nb_coded_side_data, AV_PKT_DATA_DOVI_CONF);
    layers.described = sideData && sideData->size >= sizeof(AVDOVIDecoderConfigurationRecord);
    if (layers.described)
    {
      // The Dolby Vision record of the enhancement track (the descriptor in a transport stream):
      // profile 7, with the enhancement layer and the RPU. It says that the track has no base
      // layer; in Matroska files that are found in use it says that it has one (libavformat's
      // matroskadec.c groups them all the same), so there the flag does not count.
      std::memcpy(&layers.record, sideData->data, sizeof(layers.record));
      if (layers.record.dv_profile != 7 || !layers.record.el_present_flag ||
          !layers.record.rpu_present_flag ||
          (container != Container::MATROSKA && layers.record.bl_present_flag))
      {
        refused.reason = "the Dolby Vision record of the enhancement track is not one of a "
                         "profile 7 enhancement layer with its RPU";
        continue;
      }
      // libavformat pairs MP4 tracks by a reference, Matroska tracks by the records only: a
      // second HEVC track of another size than an enhancement layer has is none.
      if (container != Container::TRANSPORT_STREAM &&
          !EnhancementSize(b->width, b->height, e->width, e->height))
      {
        // Hades: libavformat takes as the enhancement layer of two Matroska tracks the one with a record of an
        // enhancement layer (matroskadec.c), and some files have that record on the base track alone: the group is
        // then the wrong way round, the "enhancement" track of the size of a base layer whose enhancement layer the
        // other one would be. A one-track Dolby Vision file (its record says both layers) with a second HEVC track
        // is grouped alike. Neither is taken as the group: the two tracks are left to the rule for the Matroska
        // files that libavformat does not group (below), which finds them unverified, with the larger track as the
        // base, and makes them a pair only once their packets show it (the RPUs in the smaller track, none in the
        // larger one): so the first file is joined, and the second plays as it did.
        if (container == Container::MATROSKA &&
            EnhancementSize(e->width, e->height, b->width, b->height))
        {
          ++reversed;
          continue;
        }
        layers.result = Layers::Result::WRONG_SIZE;
        refused = layers;
        continue;
      }
    }
    else if (container != Container::TRANSPORT_STREAM)
    {
      // an MP4 or Matroska pair is only known by the record (none: libavformat made no group)
      refused.reason = "a Dolby Vision group of libavformat without the record of the enhancement "
                       "track";
      continue;
    }
    else
    {
      // The discs themselves have no Dolby Vision descriptor: libavformat knows the pair by the
      // stream numbers that the Blu-ray format gives to the two layers. A second HEVC track of
      // another size than an enhancement layer has is none.
      if (!EnhancementSize(b->width, b->height, e->width, e->height))
      {
        layers.result = Layers::Result::WRONG_SIZE;
        refused = layers;
        continue;
      }
      layers.record.dv_version_major = 1;
      layers.record.dv_version_minor = 0;
      layers.record.dv_profile = 7;
      layers.record.dv_level = Level(b->width, b->height, layers.rate);
      layers.record.rpu_present_flag = 1;
      layers.record.el_present_flag = 1;
      layers.record.dv_bl_signal_compatibility_id = 6; // the base layer of a Blu-ray is HDR10
    }

    // A transport stream has start codes; MP4 and Matroska a length before each unit, with an
    // hvcC record. Both tracks are framed as their container frames them.
    layers.baseLengthSize = LengthSize(b);
    layers.enhancementLengthSize = LengthSize(e);
    const bool startCodes = container == Container::TRANSPORT_STREAM;
    if ((layers.baseLengthSize == 0) != startCodes ||
        (layers.enhancementLengthSize == 0) != startCodes)
    {
      layers.result = Layers::Result::FRAMING;
      refused = layers;
      continue;
    }
    layers.decodingTimes = container != Container::MATROSKA;

    // The record of the one-track form: both layers in one stream. The descriptor of the
    // enhancement track has ones in the bits that newer streams use for the compression of the
    // metadata, which profile 7 does not have.
    layers.record.bl_present_flag = 1;
    layers.record.dv_md_compression = AV_DOVI_COMPRESSION_NONE;
    layers.result = Layers::Result::JOINED;
    return layers;
  }

  // Matroska files that libavformat does not group (see the comment of Find() in the header):
  // only where it made no Dolby Vision group at all (Hades: or only ones of two Matroska tracks
  // the wrong way round). Hades: and transport streams with two tracks at the stream numbers of
  // a disc, which libavformat groups only in a Blu-ray program.
  if (refused.result != Layers::Result::NONE)
    return refused;
  if (groups > reversed)
    return refused;
  if (container == Container::MP4)
  {
    refused.reason = "no Dolby Vision group of libavformat (in MP4: the 'vdep' reference of an "
                     "enhancement track with its record, in a Dolby Vision sample entry, or in an "
                     "HEVC one with a reference to one track only)";
    return refused;
  }
  const bool transport = container == Container::TRANSPORT_STREAM;
  const char* const notInTransport =
      "no Dolby Vision group of libavformat (in a transport stream: the Dolby Vision descriptor "
      "of the enhancement track, the stream numbers of a Blu-ray program, or two HEVC tracks at "
      "the stream numbers of a disc whose first packets show the pair)";
  AVStream* tracks[2] = {};
  unsigned int hevc = 0;
  for (unsigned int i = 0; i < context->nb_streams; ++i)
  {
    AVStream* stream = context->streams[i];
    if (!stream || !stream->codecpar || stream->codecpar->codec_type != AVMEDIA_TYPE_VIDEO ||
        stream->codecpar->codec_id != AV_CODEC_ID_HEVC ||
        (stream->disposition & AV_DISPOSITION_ATTACHED_PIC) || !played(stream))
      continue;
    if (hevc < 2)
      tracks[hevc] = stream;
    ++hevc;
  }
  if (hevc != 2)
  {
    refused.reason = transport  ? notInTransport
                     : hevc > 2 ? "no Dolby Vision group of libavformat, and more than two HEVC "
                                  "video tracks"
                                : "no Dolby Vision group of libavformat";
    return refused;
  }
  AVStream* base = nullptr;
  AVStream* enhancement = nullptr;
  if (transport)
  {
    // a remux of a disc that kept the stream numbers of its two layers but not its program (no
    // HDMV registration), without a Dolby Vision descriptor: the numbers say which is which
    for (AVStream* track : tracks)
    {
      if (track->id == DISC_BASE_LAYER)
        base = track;
      else if (track->id == DISC_ENHANCEMENT_LAYER)
        enhancement = track;
    }
    if (!base || !enhancement)
    {
      refused.reason = notInTransport;
      return refused;
    }
  }
  else
  {
    const auto area = [](const AVStream* s)
    { return static_cast<int64_t>(s->codecpar->width) * s->codecpar->height; };
    base = area(tracks[0]) >= area(tracks[1]) ? tracks[0] : tracks[1];
    enhancement = base == tracks[0] ? tracks[1] : tracks[0];
  }
  const AVCodecParameters* b = base->codecpar;
  const AVCodecParameters* e = enhancement->codecpar;
  // sizes that are known, and that are the ones of a pair; units framed as the container frames
  // them (a length before each unit; start codes in a transport stream)
  if (b->width <= 0 || b->height <= 0 || e->width <= 0 || e->height <= 0 ||
      !EnhancementSize(b->width, b->height, e->width, e->height))
  {
    refused.reason = "no Dolby Vision group of libavformat, and the two HEVC tracks do not have "
                     "the sizes of a base layer and its enhancement layer";
    return refused;
  }
  if (transport ? LengthSize(b) != 0 || LengthSize(e) != 0 : !LengthSize(b) || !LengthSize(e))
  {
    refused.reason = transport ? "no Dolby Vision group of libavformat, and a track of the "
                                 "transport stream without start codes"
                               : "no Dolby Vision group of libavformat, and a track without an "
                                 "hvcC record";
    return refused;
  }
  // what records the tracks have must not speak against it: the first one says it has a base
  // layer, the second one an RPU, of profile 7 or 8 (a MEL)
  const auto recordOf = [](const AVCodecParameters* par) -> const AVDOVIDecoderConfigurationRecord*
  {
    const AVPacketSideData* sd = av_packet_side_data_get(par->coded_side_data,
                                                         par->nb_coded_side_data,
                                                         AV_PKT_DATA_DOVI_CONF);
    return sd && sd->size >= sizeof(AVDOVIDecoderConfigurationRecord)
               ? reinterpret_cast<const AVDOVIDecoderConfigurationRecord*>(sd->data)
               : nullptr;
  };
  const AVDOVIDecoderConfigurationRecord* baseRecord = recordOf(b);
  const AVDOVIDecoderConfigurationRecord* layerRecord = recordOf(e);
  if ((baseRecord && !baseRecord->bl_present_flag) ||
      (layerRecord && (!layerRecord->rpu_present_flag ||
                       (layerRecord->dv_profile != 7 && layerRecord->dv_profile != 8))))
  {
    refused.reason = "no Dolby Vision group of libavformat, and Dolby Vision records that are not "
                     "the ones of a base layer and of an enhancement layer with RPUs";
    return refused;
  }

  Layers layers;
  layers.container = container;
  layers.base = base->index;
  layers.enhancement = enhancement->index;
  layers.described = layerRecord != nullptr;
  layers.rate = av_guess_frame_rate(context, base, nullptr);
  if (layers.rate.num <= 0 || layers.rate.den <= 0)
    layers.rate = AVRational{0, 1};
  layers.baseLengthSize = LengthSize(b);
  layers.enhancementLengthSize = LengthSize(e);
  // (a transport stream gives the packets their decoding times; Matroska does not)
  layers.decodingTimes = transport;
  layers.verified = false;
  // the record of the one-track form of the two tracks of a disc
  layers.record.dv_version_major = 1;
  layers.record.dv_version_minor = 0;
  layers.record.dv_profile = 7;
  layers.record.dv_level = Level(b->width, b->height, layers.rate);
  layers.record.rpu_present_flag = 1;
  layers.record.el_present_flag = 1;
  layers.record.bl_present_flag = 1;
  layers.record.dv_bl_signal_compatibility_id = 6;
  layers.record.dv_md_compression = AV_DOVI_COMPRESSION_NONE;
  // Hades: what the RPUs of the second track are held to (Verification)
  layers.baseDepth = Depth(b);
  // ... and the record of the first track with the RPUs alone: profile 8.1, the one of an HDR10
  // base (where the first track says another colour, HLG or SDR, the pair is joined with its
  // layer, as the record above has it: that is what it was before, and how it was drawn)
  const bool hdr10 = b->color_primaries == AVCOL_PRI_BT2020 && b->color_trc == AVCOL_TRC_SMPTE2084;
  const bool unsaid =
      b->color_primaries == AVCOL_PRI_UNSPECIFIED && b->color_trc == AVCOL_TRC_UNSPECIFIED;
  layers.rpuJoin = hdr10 || unsaid;
  layers.rpuRecord = layers.record;
  layers.rpuRecord.dv_profile = 8;
  layers.rpuRecord.el_present_flag = 0;
  layers.rpuRecord.dv_bl_signal_compatibility_id = 1;
  layers.result = Layers::Result::JOINED;
  return layers;
}

bool CDVLayerMerge::RecordFromRpu(const dvbridge_rpu_probe& probe,
                                  const AVCodecParameters* parameters,
                                  AVRational rate,
                                  AVDOVIDecoderConfigurationRecord& record)
{
  if (!probe.rpu || !parameters)
    return false;

  record = AVDOVIDecoderConfigurationRecord{};
  record.dv_version_major = 1;
  record.dv_version_minor = 0;
  record.rpu_present_flag = 1;
  record.bl_present_flag = 1;
  record.dv_md_compression = AV_DOVI_COMPRESSION_NONE;
  if (probe.layer)
  {
    // both layers in the stream: the RPU of profile 7, FEL or MEL alike (a 12-bit picture made
    // with the resampled enhancement layer and its residual); profile 4, whose base layer is SDR,
    // has another one
    if (probe.rpu_profile != 1 || probe.profile != 7)
      return false;
    record.dv_profile = 7;
    record.el_present_flag = 1;
    record.dv_bl_signal_compatibility_id = 6;
  }
  else if (probe.profile == 5)
  {
    record.dv_profile = 5;
    record.dv_bl_signal_compatibility_id = 0;
  }
  else if (probe.profile == 8)
  {
    // the base layer is a picture of its own: what it is, its colour says
    const bool bt2020 = parameters->color_primaries == AVCOL_PRI_BT2020;
    if (bt2020 && parameters->color_trc == AVCOL_TRC_SMPTE2084)
      record.dv_bl_signal_compatibility_id = 1;
    else if (parameters->color_trc == AVCOL_TRC_ARIB_STD_B67)
      record.dv_bl_signal_compatibility_id = 4;
    else if (parameters->color_primaries == AVCOL_PRI_BT709 &&
             parameters->color_trc == AVCOL_TRC_BT709)
      record.dv_bl_signal_compatibility_id = 2;
    else
      return false;
    record.dv_profile = 8;
  }
  else
    return false;
  record.dv_level = Level(parameters->width, parameters->height, rate);
  return true;
}

bool CDVLayerMerge::RecordFromAv1Rpu(const dvbridge_rpu_probe& probe,
                                     const AVCodecParameters* parameters,
                                     AVRational rate,
                                     AVDOVIDecoderConfigurationRecord& record)
{
  // (an RPU of both layers would make profile 7: AV1 has no enhancement layer)
  if (probe.layer || !RecordFromRpu(probe, parameters, rate, record))
    return false;
  record.dv_profile = 10;
  return true;
}

CDVLayerMerge::~CDVLayerMerge()
{
  Forget(m_base);
  Forget(m_enhancement);
}

void CDVLayerMerge::Forget(Track& track)
{
  for (Waiting& waiting : track.waiting)
    av_packet_free(&waiting.packet);
  track.waiting.clear();
  track.known = false;
  track.started = false;
  track.unstarted = 0;
  track.presented.clear();
}

void CDVLayerMerge::Configure(const Layers& layers)
{
  SetRate(layers.rate);
  m_base.lengthSize = layers.baseLengthSize;
  m_enhancement.lengthSize = layers.enhancementLengthSize;
  m_fromPresentation = !layers.decodingTimes;
  // Hades: what the RPUs of the second track are held to, and the records of the pair
  m_baseDepth = layers.baseDepth;
  m_record = layers.record;
  m_rpuRecord = layers.rpuRecord;
  m_rpuJoin = layers.rpuJoin;
  // (decided once for the pair: the same pair found again keeps what its packets said)
  if (layers.verified)
    m_verification = Verification::VERIFIED;
  else if (!m_verifyDone)
    m_verification = Verification::PENDING;
}

void CDVLayerMerge::Restart()
{
  Clear();
  // (Hades: another pair of tracks, another offset)
  m_offset = 0;
  m_counts.offset = 0;
  m_verification = Verification::VERIFIED;
  m_verifyDone = false;
  m_verifyLayer = 0;
  m_verifyBase = 0;
  m_layerRpu = false;
  m_layerResidual = false;
  m_rpuOnly = false;
  m_refusal = "";
}

// For an unverified pair (Layers::verified): the first packets of the first track must have no
// RPU and no units of an enhancement layer (it would be a Dolby Vision stream of its own), and one
// of the first VERIFY_PACKETS of the second track must have the RPU of a dual-layer stream, and
// no units of type 63. Hades: an RPU for a base of another bit depth refuses the pair, and one
// that uses no enhancement layer can make it a pair of the RPUs alone (Verification).
void CDVLayerMerge::Verify(const AVPacket* packet, bool enhancement)
{
  if (m_verification != Verification::PENDING)
    return;
  dvbridge_rpu_probe probe;
  dvbridge_rpu_probe_packet(packet->data, static_cast<size_t>(std::max(packet->size, 0)),
                            enhancement ? m_enhancement.lengthSize : m_base.lengthSize, &probe);
  if (!enhancement)
  {
    if (probe.rpu || probe.layer)
    {
      m_verification = Verification::REFUSED;
      m_refusal = "the first packets of the first track have an RPU or units of an enhancement "
                  "layer of their own";
    }
    else if (m_verifyBase < VERIFY_PACKETS)
      ++m_verifyBase;
  }
  else if (probe.rpu && !probe.layer && probe.rpu_profile == 1)
  {
    if (m_baseDepth > 0 && probe.bl_bit_depth != static_cast<unsigned int>(m_baseDepth))
    {
      m_verification = Verification::REFUSED;
      m_refusal = "the RPUs of the second track are made for a base layer of another bit depth "
                  "than the first track has, and no picture would be drawn from them";
    }
    else
    {
      m_layerRpu = true;
      m_layerResidual |= !probe.residual_disabled;
    }
  }
  else if (++m_verifyLayer >= VERIFY_PACKETS && !m_layerRpu)
  {
    m_verification = Verification::REFUSED;
    m_refusal = "no RPU in the first packets of the second track";
  }

  if (m_verification == Verification::PENDING && m_layerRpu && m_verifyBase > 0)
  {
    // (RPUs that use no enhancement layer, over a base in the colour of HDR10 or in none: their
    // pictures are no enhancement layer of the first track, the RPUs are joined alone)
    m_verification = Verification::VERIFIED;
    m_rpuOnly = !m_layerResidual && m_rpuJoin;
  }
  m_verifyDone = m_verification != Verification::PENDING;
}

// The early packets of the enhancement track (Waiting::early): when the first one after them has
// its time, they are the access units just before it, in order, and so are the base packets just
// before the base packet of that time. Those that the base track does not have (it starts later,
// or they went out) stay without a time, and are dropped. True while that has to be waited for:
// the track may still start, or the time of its first packet or the base packet of it is still
// to come.
bool CDVLayerMerge::Backfill()
{
  std::deque<Waiting>& layer = m_enhancement.waiting;
  if (!m_fromPresentation || layer.empty() || !layer.front().early)
    return false;

  size_t first = 0;
  while (first < layer.size() && layer[first].early)
    ++first;
  const auto resolve = [&layer, first]()
  {
    for (size_t k = 0; k < first; ++k)
      layer[k].early = false;
    return false;
  };
  if (first == layer.size() || layer[first].pending || layer[first].time == AV_NOPTS_VALUE)
  {
    // the track has not started, or its first time is still to come
    if (!m_enhancement.started && m_enhancement.unstarted >= m_silentAfter)
      return resolve();
    return true;
  }

  std::deque<Waiting>& base = m_base.waiting;
  const Waiting& start = layer[first];
  const auto it = std::find_if(base.begin(), base.end(), [&start](const Waiting& b)
                               { return SameUnit(b, start); });
  if (it == base.end())
  {
    // a base packet with a time after it: the base packet of it is gone, or never came
    const bool past = std::any_of(base.begin(), base.end(), [&start](const Waiting& b)
                                  { return After(b, start); });
    return past ? resolve() : true;
  }
  size_t k = first;
  for (auto b = it; k > 0 && b != base.begin();)
  {
    --b;
    if (b->pending || b->time == AV_NOPTS_VALUE)
      break;
    --k;
    layer[k].time = b->time;
    layer[k].slack = b->slack;
  }
  return resolve();
}

// After a refusal: what waits goes out as it was read, the first track before the second.
bool CDVLayerMerge::PopRefused(AVPacket* packet)
{
  Track& track = !m_base.waiting.empty() ? m_base : m_enhancement;
  if (track.waiting.empty())
    return false;
  Waiting waiting = track.waiting.front();
  track.waiting.pop_front();
  if (&track == &m_base)
    m_counts.alone++;
  av_packet_move_ref(packet, waiting.packet);
  av_packet_free(&waiting.packet);
  return true;
}

void CDVLayerMerge::Clear()
{
  Forget(m_base);
  Forget(m_enhancement);
  // a stream that never had a packet of the layer is not waited for again after every seek
  m_silent = m_absent ? m_silentAfter : 0;
  m_end = false;
  // (Hades: the offset of the decoding times stays, and is checked again: CONFIRM)
  m_joinedSinceClear = false;
  m_seen.clear();
}

void CDVLayerMerge::SetSilent(unsigned int packets)
{
  m_silentAfter = std::clamp(packets, SILENT, static_cast<unsigned int>(MAX_WAITING - 1));
}

void CDVLayerMerge::SetRate(AVRational rate)
{
  if (rate.num <= 0 || rate.den <= 0)
  {
    SetSilent(SILENT);
    return;
  }
  const int64_t packets = av_rescale(5, rate.num, 2 * static_cast<int64_t>(rate.den));
  SetSilent(static_cast<unsigned int>(
      std::clamp<int64_t>(packets, 0, static_cast<int64_t>(MAX_WAITING))));
}

// A time of the enhancement track in the time base of the base track (as it is when the two are
// the same or not known; AV_NOPTS_VALUE when it does not fit).
int64_t CDVLayerMerge::ToBase(int64_t time) const
{
  if (time == AV_NOPTS_VALUE || !KnownTimeBase(m_timeBase) ||
      !KnownTimeBase(m_enhancementTimeBase) || SameTimeBase(m_timeBase, m_enhancementTimeBase))
    return time;
  return av_rescale_q(time, m_enhancementTimeBase, m_timeBase);
}

// The decoding time of an access unit is its own, or, when its PES packet gave it none (it was
// not the first one in it), the one that follows from the unit before it in the track: that time
// plus that duration. The duration is a rounded number, so a time that follows is only known to
// half a duration.
//
// In Matroska the packets have no decoding times. There the time is made from the presentation
// times (see REORDER): from a random-access packet of the track on, the times of its packets go
// into a heap, and each time the heap holds more than REORDER of them, the least one is the time
// of the oldest packet that waits for one. Packets of the track before such a packet have none.
//
// The times of the enhancement track are taken to the time base of the base track, with a slack
// of one more for the rounding of that.
bool CDVLayerMerge::Queue(Track& track, AVPacket* packet, bool enhancement)
{
  Waiting waiting;
  waiting.packet = av_packet_alloc();
  if (!waiting.packet)
  {
    av_packet_unref(packet);
    return false;
  }

  const bool converted = enhancement && KnownTimeBase(m_timeBase) &&
                         KnownTimeBase(m_enhancementTimeBase) &&
                         !SameTimeBase(m_timeBase, m_enhancementTimeBase);
  if (m_fromPresentation)
  {
    waiting.time = AV_NOPTS_VALUE;
    if (!track.started)
      track.started = RandomAccess(packet->data, static_cast<size_t>(std::max(packet->size, 0)),
                                   track.lengthSize);
    if (!track.started && track.unstarted < std::numeric_limits<unsigned int>::max())
      ++track.unstarted;
    waiting.early = enhancement && !track.started;
    const int64_t pts = enhancement ? ToBase(packet->pts) : packet->pts;
    if (track.started && pts != AV_NOPTS_VALUE)
    {
      track.presented.push_back(pts);
      std::push_heap(track.presented.begin(), track.presented.end(), std::greater<int64_t>());
      waiting.pending = true;
      // the two times of an access unit are the same but for the rounding of a time base: a
      // quarter of a duration takes that, and is far from the time of the next picture
      const int64_t duration = enhancement ? ToBase(packet->duration) : packet->duration;
      waiting.slack = (duration > 0 ? duration / 4 : 0) + (converted ? 1 : 0);
    }
  }
  else
  {
    waiting.time = packet->dts;
    if (packet->dts == AV_NOPTS_VALUE && track.known && track.time != AV_NOPTS_VALUE &&
        track.duration > 0 && track.time <= std::numeric_limits<int64_t>::max() - track.duration)
    {
      waiting.time = track.time + track.duration;
      waiting.slack = track.duration / 2;
    }
    track.time = waiting.time;
    track.duration = packet->duration;
    track.known = true;
    if (converted)
    {
      waiting.time = ToBase(waiting.time);
      waiting.slack = waiting.time == AV_NOPTS_VALUE
                          ? 0
                          : std::max<int64_t>(ToBase(waiting.slack), 0) + 1;
    }
  }

  // (Hades: for the offset of the decoding times, CONFIRM)
  waiting.pts = enhancement ? ToBase(packet->pts) : packet->pts;
  av_packet_move_ref(waiting.packet, packet);
  track.waiting.push_back(waiting);
  if (m_fromPresentation)
    GiveTimes(track, REORDER);
  return true;
}

// The least times of the heap go to the oldest packets that wait for theirs, until it holds keep
// of them. Each packet that waits for a time put one in the heap, so there is always one.
void CDVLayerMerge::GiveTimes(Track& track, size_t keep)
{
  while (track.presented.size() > keep)
  {
    std::pop_heap(track.presented.begin(), track.presented.end(), std::greater<int64_t>());
    const int64_t time = track.presented.back();
    track.presented.pop_back();
    const auto it = std::find_if(track.waiting.begin(), track.waiting.end(),
                                 [](const Waiting& waiting) { return waiting.pending; });
    if (it == track.waiting.end())
      continue;
    it->time = time;
    it->pending = false;
  }
}

bool CDVLayerMerge::PushBase(AVPacket* packet)
{
  if (m_silent < m_silentAfter && ++m_silent == m_silentAfter && !m_any)
    m_absent = true;
  Verify(packet, false);
  return Queue(m_base, packet, false);
}

bool CDVLayerMerge::PushEnhancement(AVPacket* packet)
{
  m_silent = 0;
  m_any = true;
  m_absent = false;
  // (the oldest packet has its time: fewer than MAX_QUEUED wait for theirs, see GiveTimes())
  if (m_enhancement.waiting.size() >= MAX_QUEUED)
  {
    Remember(m_enhancement.waiting.front());
    av_packet_free(&m_enhancement.waiting.front().packet);
    m_enhancement.waiting.pop_front();
    m_counts.dropped++;
  }
  Verify(packet, true);
  return Queue(m_enhancement, packet, true);
}

bool CDVLayerMerge::Append(AVPacket* base,
                           const uint8_t* enhancement,
                           size_t size,
                           int baseLengthSize,
                           int enhancementLengthSize,
                           bool rpuOnly)
{
  if (!base || base->size < 0 || !enhancement || size == 0 || baseLengthSize < 0 ||
      baseLengthSize > 4 || enhancementLengthSize < 0 || enhancementLengthSize > 4)
    return false;

  // what comes before each unit in the framing of the base packet, and the most a length says
  const size_t prefix = baseLengthSize ? static_cast<size_t>(baseLengthSize) : sizeof(START_CODE);
  const uint64_t most = baseLengthSize ? (UINT64_C(1) << (8 * baseLengthSize)) - 1 : UINT64_MAX;
  size_t extra = 0;
  bool wrapped = false;
  bool fits = true;
  if (!ForEachUnit(enhancement, size, enhancementLengthSize,
                   [&](const uint8_t* unit, size_t length)
                   {
                     const unsigned int type = (unit[0] >> 1) & 0x3f;
                     wrapped |= type == NAL_WRAPPED;
                     if (rpuOnly && type != NAL_RPU)
                       return;
                     const size_t body = (type == NAL_RPU ? 0 : sizeof(WRAP)) + length;
                     fits &= body <= most;
                     extra += prefix + body;
                   }) ||
      wrapped || !fits)
    return false;

  // (Hades: RPUs alone, an access unit without one: the base packet goes as it is)
  if (rpuOnly && extra == 0)
    return true;
  if (extra == 0 ||
      extra > static_cast<size_t>(std::numeric_limits<int>::max() - AV_INPUT_BUFFER_PADDING_SIZE) -
                  static_cast<size_t>(base->size))
    return false;

  const int before = base->size;
  if (av_grow_packet(base, static_cast<int>(extra)) < 0)
    return false;

  uint8_t* out = base->data + before;
  ForEachUnit(enhancement, size, enhancementLengthSize,
              [&out, baseLengthSize, rpuOnly](const uint8_t* unit, size_t length)
              {
                const unsigned int type = (unit[0] >> 1) & 0x3f;
                if (rpuOnly && type != NAL_RPU)
                  return;
                const size_t body = (type == NAL_RPU ? 0 : sizeof(WRAP)) + length;
                if (baseLengthSize)
                {
                  for (int k = baseLengthSize - 1; k >= 0; --k)
                    *out++ = static_cast<uint8_t>(body >> (8 * k));
                }
                else
                {
                  std::memcpy(out, START_CODE, sizeof(START_CODE));
                  out += sizeof(START_CODE);
                }
                if (type != NAL_RPU)
                {
                  std::memcpy(out, WRAP, sizeof(WRAP));
                  out += sizeof(WRAP);
                }
                std::memcpy(out, unit, length);
                out += length;
              });
  return true;
}

void CDVLayerMerge::SetTimeBases(AVRational base, AVRational enhancement)
{
  m_timeBase = base;
  m_enhancementTimeBase = enhancement;
}

// What the packet already has in its strings metadata stays. False when it could not be set:
// the packet then has what it had, or no strings metadata at all.
bool CDVLayerMerge::SetLayerTime(AVPacket* packet, const char* value)
{
  AVDictionary* dictionary = nullptr;
  size_t size = 0;
  bool set = false;
  const uint8_t* old = av_packet_get_side_data(packet, AV_PKT_DATA_STRINGS_METADATA, &size);
  if ((!old || av_packet_unpack_dictionary(old, size, &dictionary) >= 0) &&
      av_dict_set(&dictionary, LAYER_TIME, value, 0) >= 0)
  {
    uint8_t* data = av_packet_pack_dictionary(dictionary, &size);
    if (data)
    {
      av_packet_side_data_remove(packet->side_data, &packet->side_data_elems,
                                 AV_PKT_DATA_STRINGS_METADATA);
      set = av_packet_add_side_data(packet, AV_PKT_DATA_STRINGS_METADATA, data, size) >= 0;
      if (!set)
        av_free(data);
    }
  }
  av_dict_free(&dictionary);
  return set;
}

// See LAYER_TIME.
void CDVLayerMerge::AttachLayerTime(AVPacket* base, int64_t enhancementPts) const
{
  if (m_timeBase.num <= 0 || m_timeBase.den <= 0 || m_enhancementTimeBase.num <= 0 ||
      m_enhancementTimeBase.den <= 0 || base->pts == AV_NOPTS_VALUE ||
      enhancementPts == AV_NOPTS_VALUE)
    return;

  // av_rescale_q() gives AV_NOPTS_VALUE for what does not fit
  const int64_t pts = av_cmp_q(m_enhancementTimeBase, m_timeBase) == 0
                          ? enhancementPts
                          : av_rescale_q(enhancementPts, m_enhancementTimeBase, m_timeBase);
  const int64_t limit = av_rescale(MAX_LAYER_APART, m_timeBase.den, m_timeBase.num);
  if (pts == AV_NOPTS_VALUE || limit <= 0)
    return;

  const bool later = pts > base->pts;
  const uint64_t apart = later ? static_cast<uint64_t>(pts) - static_cast<uint64_t>(base->pts)
                               : static_cast<uint64_t>(base->pts) - static_cast<uint64_t>(pts);
  if (apart > static_cast<uint64_t>(limit))
    return;

  char value[80];
  std::snprintf(value, sizeof(value), "%s%" PRIu64 " %d %d", later || apart == 0 ? "" : "-", apart,
                m_timeBase.num, m_timeBase.den);
  SetLayerTime(base, value);
}

namespace
{
// "<difference> <numerator> <denominator>": decimal, one space between them, nothing else, as
// the module that takes the entry reads it (parse_layer_time() in dvbridge_fel.c).
bool ParseLayerTime(const char* text, int64_t& apart, int& num, int& den)
{
  const char* const end = text + std::strlen(text);
  auto read = std::from_chars(text, end, apart);
  // (the module reads the sign and then the number: the least value is none to it)
  if (read.ec != std::errc() || read.ptr == end || *read.ptr != ' ' ||
      apart == std::numeric_limits<int64_t>::min())
    return false;
  read = std::from_chars(read.ptr + 1, end, num);
  if (read.ec != std::errc() || read.ptr == end || *read.ptr != ' ')
    return false;
  read = std::from_chars(read.ptr + 1, end, den);
  return read.ec == std::errc() && read.ptr == end && num > 0 && den > 0;
}
} // namespace

bool CDVLayerMerge::CheckLayerTime(AVPacket* packet,
                                   const std::function<double(int64_t)>& microseconds)
{
  if (packet->pts == AV_NOPTS_VALUE)
    return true;

  // The difference as AttachLayerTime() wrote it, in the time base of the packet. An entry in
  // another time base is one that was set right here before (a reader may keep a packet and
  // look at it again): its difference is not one to add to the time of the packet.
  size_t size = 0;
  AVDictionary* dictionary = nullptr;
  int64_t apart = 0;
  int num = 0;
  int den = 0;
  bool written = false;
  const uint8_t* data = av_packet_get_side_data(packet, AV_PKT_DATA_STRINGS_METADATA, &size);
  if (data && av_packet_unpack_dictionary(data, size, &dictionary) >= 0)
  {
    const AVDictionaryEntry* entry = av_dict_get(dictionary, LAYER_TIME, nullptr, 0);
    written = entry && ParseLayerTime(entry->value, apart, num, den) &&
              av_cmp_q(AVRational{num, den}, m_timeBase) == 0;
  }
  av_dict_free(&dictionary);
  if (!written)
    return true;

  // Both times as the reader has them, to a microsecond for the arithmetic: pictures are
  // thousands of them apart.
  const int64_t most = std::numeric_limits<int64_t>::max() - 1;
  const int64_t least = std::numeric_limits<int64_t>::min() + 1;
  const bool fits = apart >= 0 ? packet->pts <= most - apart : packet->pts >= least - apart;
  bool usable = false;
  if (fits)
  {
    // The base picture that is presented with the access unit has the time that the reader
    // makes of the time of the access unit. A time that the reader also gives to the time
    // after it is one that it makes of many (Kodi's: 0, of every time in the half second
    // before the start), and names no picture.
    const int64_t unit = packet->pts + apart;
    const double layer = microseconds(unit);
    if (microseconds(unit + 1) != layer)
    {
      const double wanted = static_cast<double>(apart) * num / den * 1e6;
      const double found = layer - microseconds(packet->pts);
      if (std::abs(found - wanted) < 1.0)
        return true;

      // The reader moved the two apart: the difference between its two times is the one that
      // holds.
      if (std::abs(found) <= MAX_LAYER_APART * 1e6)
      {
        char value[80];
        std::snprintf(value, sizeof(value), "%lld 1 1000000", std::llround(found));
        usable = SetLayerTime(packet, value);
      }
    }
  }
  if (usable)
    return true;

  // never a difference that names another picture: when the entry cannot be changed, it goes
  if (!SetLayerTime(packet, LAYER_TIME_UNUSABLE))
    av_packet_side_data_remove(packet->side_data, &packet->side_data_elems,
                               AV_PKT_DATA_STRINGS_METADATA);
  m_counts.unusable++;
  return false;
}

// Two packets are of the same access unit when their decoding times are the same: exactly for
// two times of their own, within the slack when one of them follows from the unit before it.
bool CDVLayerMerge::SameUnit(const Waiting& a, const Waiting& b)
{
  if (a.time == AV_NOPTS_VALUE || b.time == AV_NOPTS_VALUE)
    return false;

  const uint64_t apart = a.time > b.time
                             ? static_cast<uint64_t>(a.time) - static_cast<uint64_t>(b.time)
                             : static_cast<uint64_t>(b.time) - static_cast<uint64_t>(a.time);
  return apart <= static_cast<uint64_t>(std::max(a.slack, b.slack));
}

bool CDVLayerMerge::After(const Waiting& enhancement, const Waiting& base)
{
  return enhancement.time != AV_NOPTS_VALUE && base.time != AV_NOPTS_VALUE &&
         enhancement.time > base.time && !SameUnit(enhancement, base);
}

// Whether the enhancement layer is past the first base packet: it has a packet of a later time,
// or the packet of a base packet that came later. The tracks have their access units in the same
// order, so the packet of the first one would have come before those.
bool CDVLayerMerge::Passed() const
{
  const Waiting& base = m_base.waiting.front();
  return std::any_of(m_enhancement.waiting.begin(), m_enhancement.waiting.end(),
                     [this, &base](const Waiting& packet)
                     {
                       const Waiting enhancement = Shifted(packet);
                       return After(enhancement, base) ||
                              std::any_of(m_base.waiting.begin() + 1, m_base.waiting.end(),
                                          [&enhancement](const Waiting& later)
                                          { return SameUnit(later, enhancement); });
                     });
}

// Hades: a packet of the enhancement track with its decoding time less the offset (CONFIRM), the
// time by which it pairs; a time that does not fit is not known.
CDVLayerMerge::Waiting CDVLayerMerge::ShiftedBy(const Waiting& enhancement, int64_t offset)
{
  Waiting shifted = enhancement;
  if (offset && shifted.time != AV_NOPTS_VALUE)
  {
    const bool fits = offset > 0 ? shifted.time >= std::numeric_limits<int64_t>::min() + 1 + offset
                                 : shifted.time <= std::numeric_limits<int64_t>::max() + offset;
    shifted.time = fits ? shifted.time - offset : AV_NOPTS_VALUE;
  }
  return shifted;
}

// Hades: two presentation times of the two tracks are the same picture time: exactly, or within the
// rounding of the time base of the enhancement track taken to the one of the base track.
bool CDVLayerMerge::SamePresentation(int64_t base, int64_t enhancement) const
{
  if (base == AV_NOPTS_VALUE || enhancement == AV_NOPTS_VALUE)
    return false;
  const bool converted = KnownTimeBase(m_timeBase) && KnownTimeBase(m_enhancementTimeBase) &&
                         !SameTimeBase(m_timeBase, m_enhancementTimeBase);
  const uint64_t apart = base > enhancement
                             ? static_cast<uint64_t>(base) - static_cast<uint64_t>(enhancement)
                             : static_cast<uint64_t>(enhancement) - static_cast<uint64_t>(base);
  return apart <= (converted ? 1u : 0u);
}

// Hades: whether a packet holds a random-access picture. Only one that its container marks as a
// key packet is looked into (once), so that the units of every packet are not walked through.
bool CDVLayerMerge::IsRandomAccess(Waiting& waiting, int lengthSize)
{
  if (waiting.random < 0)
    waiting.random = (waiting.packet->flags & AV_PKT_FLAG_KEY) &&
                             RandomAccess(waiting.packet->data,
                                          static_cast<size_t>(std::max(waiting.packet->size, 0)),
                                          lengthSize)
                         ? 1
                         : 0;
  return waiting.random == 1;
}

// Hades: see CONFIRM. True while the base packet at the front waits for the access units that tell
// whether the offset of its random-access picture holds.
bool CDVLayerMerge::LearnOffset(bool end)
{
  Waiting& base = m_base.waiting.front();
  if (m_fromPresentation || base.checked || base.pts == AV_NOPTS_VALUE ||
      base.time == AV_NOPTS_VALUE)
    return false;
  if (!IsRandomAccess(base, m_base.lengthSize))
  {
    base.checked = true;
    return false;
  }
  const int64_t most =
      KnownTimeBase(m_timeBase) ? av_rescale(MAX_OFFSET, m_timeBase.den, m_timeBase.num) : 0;
  // The enhancement packets in decoding order: those that left the queue last (m_seen), then the
  // queue. The one of a random-access picture presented with the base packet: in the queue (it may
  // still come: then this is looked at again while the base packet waits), or, with the
  // enhancement layer ahead, taken already by a base packet before this one.
  std::deque<Waiting>& layer = m_enhancement.waiting;
  const size_t seen = m_seen.size();
  const size_t total = seen + layer.size();
  const auto entry = [this, &layer, seen](size_t n)
  {
    if (n >= seen)
      return layer[n - seen];
    Waiting w;
    w.time = m_seen[n].time;
    w.slack = m_seen[n].slack;
    w.pts = m_seen[n].pts;
    return w;
  };
  size_t first = total;
  for (size_t i = 0; i < layer.size() && first == total; ++i)
  {
    if (layer[i].time != AV_NOPTS_VALUE && SamePresentation(base.pts, layer[i].pts) &&
        IsRandomAccess(layer[i], m_enhancement.lengthSize))
      first = seen + i;
  }
  for (size_t i = seen; i-- > 0 && first == total;)
  {
    if (m_seen[i].random && m_seen[i].time != AV_NOPTS_VALUE &&
        SamePresentation(base.pts, m_seen[i].pts))
      first = i;
  }
  if (first == total)
  {
    // None yet. The enhancement packet that it pairs with now: where that is of a random-access
    // picture too, both layers start a group of pictures at this offset, and there is nothing to
    // look for. Where it is not, an enhancement layer that is behind in decoding time brings the
    // packet of the same picture later, after the one it pairs with now: the base packet waits
    // for the enhancement packets of up to MAX_OFFSET seconds after its decoding time. (Where it
    // pairs with none yet, it waits as it always does, and this is looked at again.)
    const auto now = std::find_if(layer.begin(), layer.end(), [this, &base](const Waiting& e)
                                  { return SameUnit(base, Shifted(e)); });
    if (now == layer.end())
      return false;
    const Waiting last = Shifted(layer.back());
    const bool reached = most <= 0 || last.time == AV_NOPTS_VALUE ||
                         base.time > std::numeric_limits<int64_t>::max() - most ||
                         last.time >= base.time + most;
    if (!IsRandomAccess(*now, m_enhancement.lengthSize) && !reached && !end &&
        m_silent < m_silentAfter && m_base.waiting.size() < MAX_WAITING &&
        layer.size() < MAX_QUEUED)
      return true;
    base.checked = true;
    return false;
  }

  const int64_t taken = entry(first).time;
  const bool fits = base.time >= 0 ? taken >= std::numeric_limits<int64_t>::min() + base.time
                                   : taken <= std::numeric_limits<int64_t>::max() + base.time;
  const int64_t offset = fits ? taken - base.time : 0;
  if (!fits || offset == m_offset || most <= 0 || offset > most || offset < -most)
  {
    base.checked = true;
    return false;
  }

  // the CONFIRM access units after the two, pairwise presented at the same time and of the same
  // access unit by that offset
  const size_t have = std::min(m_base.waiting.size() - 1, total - 1 - first);
  if (have < CONFIRM && !end && m_silent < m_silentAfter && m_base.waiting.size() < MAX_WAITING &&
      layer.size() < MAX_QUEUED)
    return true;
  bool same = have >= CONFIRM;
  for (size_t k = 1; same && k <= CONFIRM; ++k)
    same = SamePresentation(m_base.waiting[k].pts, entry(first + k).pts) &&
           SameUnit(m_base.waiting[k], ShiftedBy(entry(first + k), offset));
  base.checked = true;
  if (!same)
  {
    m_counts.unconfirmed++;
    return false;
  }
  m_offset = offset;
  m_counts.offset = offset;
  m_counts.offsets++;
  return false;
}

// Hades: an enhancement packet leaves the queue (joined, or dropped): what LearnOffset() looks at
// of it is kept (CONFIRM).
void CDVLayerMerge::Remember(Waiting& enhancement)
{
  if (m_fromPresentation)
    return;
  m_seen.push_back({enhancement.time, enhancement.slack, enhancement.pts,
                    IsRandomAccess(enhancement, m_enhancement.lengthSize)});
  if (m_seen.size() > SEEN)
    m_seen.pop_front();
}

bool CDVLayerMerge::Pop(AVPacket* packet, bool end)
{
  if (m_verification == Verification::PENDING &&
      (end || m_silent >= m_silentAfter || m_base.waiting.size() >= MAX_WAITING))
  {
    // what the first packets would say did not come: no pair
    m_verification = Verification::REFUSED;
    m_verifyDone = true;
    m_refusal = "what the first packets of the two tracks would say did not come";
  }
  if (m_verification == Verification::REFUSED)
    return PopRefused(packet);
  // base packets wait while it is not known whether the tracks are a pair
  if (m_verification == Verification::PENDING)
    return false;

  if (end)
  {
    // no more packets come to make the times of the last ones
    GiveTimes(m_base, 0);
    GiveTimes(m_enhancement, 0);
  }
  if (m_base.waiting.empty())
    return false;

  Waiting base = m_base.waiting.front();
  // its time comes with the packets of its track that follow it
  if (base.pending)
    return false;
  // the enhancement track starts: its first packets get their times from the base track
  const bool starting = Backfill();
  if (starting && !end && m_base.waiting.size() < MAX_WAITING)
    return false;
  // Hades: the offset of the decoding times of the two tracks (CONFIRM)
  if (LearnOffset(end))
    return false;

  const auto match = std::find_if(m_enhancement.waiting.begin(), m_enhancement.waiting.end(),
                                  [this, &base](const Waiting& enhancement)
                                  { return SameUnit(base, Shifted(enhancement)); });

  if (match == m_enhancement.waiting.end())
  {
    // Its enhancement packet may still come; but a packet whose time is not known has none, and
    // an enhancement layer that brought SetSilent() packets without a picture to start at gives
    // none a time (REORDER).
    const bool unstarted = m_fromPresentation && !m_enhancement.started &&
                           m_enhancement.unstarted >= m_silentAfter;
    if (base.time != AV_NOPTS_VALUE && !end && m_silent < m_silentAfter && !unstarted &&
        m_base.waiting.size() < MAX_WAITING && !Passed())
      return false;

    m_counts.alone++;
  }
  else
  {
    m_counts.waited = std::max(m_counts.waited, m_base.waiting.size());
    m_counts.queued = std::max(m_counts.queued, m_enhancement.waiting.size());

    // what the enhancement layer has before it belongs to base packets that are gone
    for (auto it = m_enhancement.waiting.begin(); it != match; ++it)
    {
      Remember(*it);
      av_packet_free(&it->packet);
      m_counts.dropped++;
      if (!m_joinedSinceClear)
        m_counts.droppedFirst++;
    }
    m_joinedSinceClear = true;
    Remember(*match);
    AVPacket* enhancement = match->packet;
    m_enhancement.waiting.erase(m_enhancement.waiting.begin(), match + 1);

    if (Append(base.packet, enhancement->data, static_cast<size_t>(std::max(enhancement->size, 0)),
               m_base.lengthSize, m_enhancement.lengthSize, m_rpuOnly))
    {
      m_counts.joined++;
      // (Hades: RPUs alone have no enhancement picture to be paired with)
      if (!m_rpuOnly)
        AttachLayerTime(base.packet, enhancement->pts);
    }
    else
    {
      m_counts.malformed++;
      m_counts.alone++;
    }
    av_packet_free(&enhancement);
  }

  m_base.waiting.pop_front();
  av_packet_move_ref(packet, base.packet);
  av_packet_free(&base.packet);
  return true;
}

int CDVLayerMerge::Read(AVFormatContext* context, int base, int enhancement, AVPacket* packet)
{
  if (base >= 0 && enhancement >= 0 && static_cast<unsigned int>(base) < context->nb_streams &&
      static_cast<unsigned int>(enhancement) < context->nb_streams)
    SetTimeBases(context->streams[base]->time_base, context->streams[enhancement]->time_base);

  while (true)
  {
    if (Pop(packet, m_end))
      return 0;

    const int result = av_read_frame(context, packet);
    if (result == AVERROR_EOF && !m_end)
    {
      // what waits goes out first; the next read reports the end again
      m_end = true;
      continue;
    }
    m_end = false;
    if (result < 0)
      return result;

    // no pair (an unverified one that its packets refused): every packet as it is read
    if (m_verification == Verification::REFUSED && Empty())
      return 0;
    if (packet->stream_index == base)
      PushBase(packet);
    else if (packet->stream_index == enhancement)
      PushEnhancement(packet);
    else
      return 0;
  }
}
